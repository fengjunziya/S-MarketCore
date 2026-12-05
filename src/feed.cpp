#include "coinbase.hpp"
#include "monitor.hpp"
#include "recording.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <openssl/err.h>
#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#endif

#include <algorithm>
#include <chrono>
#include <csignal>
#include <exception>
#include <iostream>
#include <memory>

namespace marketcore {
namespace {
namespace net = boost::asio;
namespace ssl = net::ssl;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ws = beast::websocket;
using tcp = net::ip::tcp;
using boost::system::error_code;
using namespace std::chrono_literals;

void configure_tls(ssl::context& tls, const std::string& ca_file) {
    tls.set_verify_mode(ssl::verify_peer);
    if (!SSL_CTX_set_min_proto_version(tls.native_handle(), TLS1_2_VERSION)) {
        throw std::runtime_error("could not configure TLS 1.2 minimum");
    }
    if (!ca_file.empty()) {
        tls.load_verify_file(ca_file);
        return;
    }
    tls.set_default_verify_paths();
#ifdef _WIN32
    // A standalone OpenSSL distribution may have no default CA bundle on Windows.
    HCERTSTORE roots = CertOpenSystemStoreW(0, L"ROOT");
    if (!roots) throw std::runtime_error("could not open Windows ROOT certificate store");
    auto* store = SSL_CTX_get_cert_store(tls.native_handle());
    PCCERT_CONTEXT cert = nullptr;
    while ((cert = CertEnumCertificatesInStore(roots, cert)) != nullptr) {
        const unsigned char* data = cert->pbCertEncoded;
        X509* x509 = d2i_X509(nullptr, &data, static_cast<long>(cert->cbCertEncoded));
        if (x509) {
            X509_STORE_add_cert(store, x509);
            X509_free(x509);
        }
        ERR_clear_error(); // A root can already be present in OpenSSL's store.
    }
    CertCloseStore(roots, 0);
#endif
}

class Connection : public std::enable_shared_from_this<Connection> {
public:
    Connection(net::io_context& io, ssl::context& tls)
        : resolver_(io), ws_(io, tls), deadline_(io) {}

    void cancel() {
        deadline_.cancel();
        resolver_.cancel();
        error_code ignored;
        beast::get_lowest_layer(ws_).close(ignored);
    }

    const std::string& timeout_reason() const { return timeout_reason_; }
    std::string_view setup_stage() const { return setup_stage_; }
    bool synchronized() const { return synchronized_; }
    bool input_error() const { return input_error_; }
    long certificate_status() { return SSL_get_verify_result(ws_.next_layer().native_handle()); }

    net::awaitable<void> run(const FeedConfig& config, std::uint64_t session,
                             const FeedSink& sink, DeliveryProgress& progress, RecordingWriter* recorder) {
        arm_timeout(15s, "connection setup timed out");
        const auto& peer_host = config.proxy ? config.proxy->host : config.host;
        const auto& peer_port = config.proxy ? config.proxy->port : config.port;
        auto& socket = beast::get_lowest_layer(ws_);
        setup_stage_ = "DNS resolution";
        const auto endpoints = co_await resolver_.async_resolve(peer_host, peer_port, net::use_awaitable);
        setup_stage_ = "TCP connect";
        co_await net::async_connect(socket, endpoints, net::use_awaitable);
        const std::string hostname = config.host.find(':') == std::string::npos
            ? config.host : "[" + config.host + "]";
        const std::string destination = hostname + ":" + config.port;
        if (config.proxy) {
            setup_stage_ = "HTTP proxy CONNECT";
            http::request<http::empty_body> request{http::verb::connect, destination, 11};
            request.set(http::field::host, destination);
            co_await http::async_write(socket, request, net::use_awaitable);
            beast::flat_buffer buffer;
            http::response_parser<http::empty_body> reply;
            co_await http::async_read_header(socket, buffer, reply, net::use_awaitable);
            const auto status = reply.get().result_int();
            if (status < 200 || status >= 300) {
                throw std::runtime_error("proxy returned HTTP " + std::to_string(status));
            }
        }
        setup_stage_ = "TLS handshake";
        auto& tls = ws_.next_layer();
        tls.set_verify_callback(ssl::host_name_verification(config.host));
        if (!SSL_set_tlsext_host_name(tls.native_handle(), config.host.c_str())) {
            throw std::runtime_error("could not set TLS server name");
        }
        co_await tls.async_handshake(ssl::stream_base::client, net::use_awaitable);
        setup_stage_ = "WebSocket handshake";
        const auto& authority = config.port == "443" ? hostname : destination;
        ws_.read_message_max(max_frame_bytes);
        co_await ws_.async_handshake(authority, "/", net::use_awaitable);
        ws_.text(true);
        const auto request = subscribe_request(config.product);
        setup_stage_ = "subscription write";
        co_await ws_.async_write(net::buffer(request), net::use_awaitable);
        setup_stage_ = {};
        if (progress.monitor) progress.monitor->subscribed();
        std::cerr << "session=" << session << " subscribe-sent product=" << config.product << '\n';

        arm_timeout(20s, "subscription confirmation or snapshot timed out");
        Subscription subscription(config.product, session, sink, config.increments);
        beast::flat_buffer buffer;
        std::uint64_t index = 0;
        while (!progress.finished()) {
            error_code read_error;
            co_await ws_.async_read(buffer, net::redirect_error(net::use_awaitable, read_error));
            if (read_error) {
                const auto& close = ws_.reason();
                // TLS teardown can report EOF after Beast has decoded a valid close frame.
                if (read_error == ws::error::closed || close.code != ws::close_code::none) {
                    auto reason = "WebSocket closed code=" + std::to_string(close.code)
                                  + " reason=" + std::string(close.reason);
                    if (read_error != ws::error::closed) reason += " | " + read_error.message();
                    throw std::runtime_error(reason);
                }
                throw boost::system::system_error(read_error);
            }
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
            if (!ws_.got_text()) throw std::runtime_error("unexpected binary WebSocket message");
            auto raw = beast::buffers_to_string(buffer.data());
            buffer.consume(buffer.size());
            ++index;
            if (progress.monitor) progress.monitor->received(index, us);
            if (recorder) {
                try {
                    recorder->frame(session, index, us, raw);
                } catch (...) {
                    progress.output_failure = std::current_exception();
                    throw;
                }
            }
            const bool was_ready = subscription.ready();
            Subscription::Control control;
            try {
                control = progress.receive(subscription, std::move(raw), index, us);
            } catch (...) {
                input_error_ = true;
                throw;
            }
            if (control == Subscription::Control::confirmed) {
                std::cerr << "session=" << session << " subscriptions-confirmed\n";
            }
            if (subscription.ready() && !was_ready) {
                synchronized_ = true;
                std::cerr << "session=" << session << " ready\n";
            }
            if (subscription.ready() && (!was_ready || control == Subscription::Control::heartbeat)) {
                arm_timeout(10s, "heartbeat timed out");
            }
        }
        arm_timeout(3s, "WebSocket close timed out");
        error_code close_error;
        co_await ws_.async_close(ws::close_code::normal, net::redirect_error(net::use_awaitable, close_error));
    }

private:
    void arm_timeout(std::chrono::seconds duration, const char* reason) {
        deadline_.expires_after(duration);
        const auto expiry = deadline_.expiry();
        deadline_.async_wait([self = shared_from_this(), expiry, reason](error_code ec) {
            if (!ec && self->deadline_.expiry() == expiry) {
                self->timeout_reason_ = reason;
                self->cancel();
            }
        });
    }

    tcp::resolver resolver_;
    ws::stream<ssl::stream<tcp::socket>> ws_;
    net::steady_timer deadline_;
    std::string timeout_reason_;
    std::string_view setup_stage_;
    bool synchronized_ = false;
    bool input_error_ = false;
};

} // namespace

void run_feed(const FeedConfig& config, const FeedSink& sink, RecordingWriter* recorder, HealthMonitor* monitor) {
    net::io_context io;
    ssl::context tls(ssl::context::tls_client);
    configure_tls(tls, config.ca_file);
    std::shared_ptr<Connection> connection;
    net::steady_timer retry(io);
    bool stopping = false;
    const auto stop = [&] {
        stopping = true;
        retry.cancel();
        if (connection) connection->cancel();
    };
    net::signal_set signals(io, SIGINT, SIGTERM);
#ifdef SIGBREAK
    // Windows can direct Ctrl+Break to the recorder's process group.
    signals.add(SIGBREAK);
#endif
    signals.async_wait([&](error_code ec, int) {
        if (!ec) stop();
    });

    DeliveryProgress progress{config.update_limit, monitor};
    const auto delivery = progress.wrap(sink);

    const auto supervise = [&]() -> net::awaitable<void> {
        auto delay = 1s;
        std::uint64_t failed_attempts = 0;
        std::optional<std::string> fatal_reason;
        for (std::uint64_t id = 1; !stopping && !progress.finished(); ++id) {
            if (monitor) monitor->begin_session(id, true);
            std::cerr << "session=" << id << " connecting host=" << config.host << '\n';
            connection = std::make_shared<Connection>(io, tls);
            const auto before = progress.updates;
            std::string reason = "requested updates received";
            bool fatal = false;
            try {
                co_await connection->run(config, id, delivery, progress, recorder);
            } catch (const SubscriptionRejected& ex) {
                reason = ex.what();
                fatal = true;
            } catch (const std::ios_base::failure& ex) {
                reason = ex.what();
                progress.output_failure = std::current_exception();
            } catch (const std::exception& ex) {
                reason = ex.what();
            }
            if (!connection->timeout_reason().empty()) reason = connection->timeout_reason();
            if (!connection->setup_stage().empty()) {
                reason = std::string(connection->setup_stage()) + ": " + reason;
            }
            const long tls_status = connection->certificate_status();
            if (tls_status != X509_V_OK) {
                reason = std::string("TLS certificate verification failed: ") + X509_verify_cert_error_string(tls_status);
                fatal = true;
            }
            if (stopping) reason = "interrupted";
            if (connection->synchronized()) {
                failed_attempts = 0;
            } else if (!stopping && !fatal && config.max_connect_attempts &&
                       ++failed_attempts >= config.max_connect_attempts) {
                reason = "connection attempts exhausted (" + std::to_string(failed_attempts) + "): " + reason;
                fatal = true;
            }
            connection->cancel();
            if (recorder && !progress.output_failure) {
                try {
                    recorder->end_session(id, reason, connection->input_error());
                } catch (...) {
                    progress.output_failure = std::current_exception();
                }
            }
            connection.reset();
            delivery.on_session_end(id, reason);
            if (progress.output_failure) std::rethrow_exception(progress.output_failure);
            if (stopping) break;
            if (fatal) {
                fatal_reason = reason;
                break;
            }
            if (progress.finished()) break;
            if (progress.updates > before) delay = 1s;
            std::cerr << "retry-in=" << delay.count() << "s\n";
            retry.expires_after(delay);
            error_code ignored;
            co_await retry.async_wait(net::redirect_error(net::use_awaitable, ignored));
            delay = std::min(delay * 2, 30s);
        }
        if (recorder) {
            recorder->finish();
            if (monitor) monitor->recording_finished();
        }
        if (fatal_reason) throw std::runtime_error(*fatal_reason);
    };

    std::exception_ptr failure;
    net::steady_timer refresh(io);
    bool done = false;
    const auto sample = [&]() -> net::awaitable<void> {
        while (!done) {
            refresh.expires_after(monitor->interval());
            const auto due = refresh.expiry();
            error_code ec;
            co_await refresh.async_wait(net::redirect_error(net::use_awaitable, ec));
            if (ec || done) co_return;
            const auto lag = std::chrono::steady_clock::now() - due;
            monitor->timer_sample(std::chrono::duration_cast<std::chrono::milliseconds>(lag).count());
        }
    };
    if (monitor) {
        net::co_spawn(io, sample(), [&](std::exception_ptr ex) {
            if (ex) {
                failure = ex;
                stop();
            }
        });
    }
    net::co_spawn(io, supervise(), [&](std::exception_ptr ex) {
        if (!failure) failure = ex;
        done = true;
        refresh.cancel();
        signals.cancel();
    });
    io.run();
    if (failure) std::rethrow_exception(failure);
}

} // namespace marketcore
