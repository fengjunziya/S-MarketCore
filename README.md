# MarketCore 模块 1 · 行情接入

运行 **marketcore-feed** 会建立一条加密 WebSocket 连接，订阅 Coinbase Exchange 的一个现货品种。默认品种是 `BTC-USD`。每次连接先向下游交付一份快照，再按接收顺序交付盘口更新。命令行和其他 C++ 模块共用同一个回调接口。

## 在本机看三条行情更新

从本仓库目录打开 PowerShell，运行下面的命令。程序收到一份快照和三批更新后自动退出。

```powershell
.\build\Release\marketcore-feed.exe --updates 3
```

每条行情摘要都会显示 `session`、`rx`、`type`、`product`、`bytes` 和 `received_us`。`session` 是本次运行中的连接编号。`rx` 是这条连接上完整收到的消息序号，订阅回执和心跳也计入，所以行情摘要中的序号可以跳号。`received_us` 是本机收到完整消息时的 UTC Unix 时间戳，单位是微秒。

用下面的命令可以只看第一批更新的原始 JSON。程序同样接收完整快照，PowerShell 选取最后一条输出。连接状态和错误写到标准错误。

```powershell
.\build\Release\marketcore-feed.exe --updates 1 --raw | Select-Object -Last 1
```

省略 `--updates` 会持续运行，按 `Ctrl+C` 结束。`--product ETH-USD` 可以改为订阅另一个品种，每个进程订阅一个品种。

## 一次连接怎样进入可用状态

1. **建立连接。** `src/feed.cpp` 中的 `Connection::run` 解析主机地址，依次完成 TCP 连接、TLS 握手和 WebSocket 升级。TLS 最低版本为 1.2，客户端校验证书链和主机名。Windows 使用 OpenSSL 默认路径并补充 Windows 受信任根证书，`--ca-file` 可以为一次运行指定信任的 PEM 文件。
2. **发送订阅。** 升级完成后立即发送下面这条消息。`level2_batch` 推送买卖盘快照和后续批量更新。`heartbeat` 大约每秒发送一次，使程序在盘口安静时也能判断连接是否存活。
3. **核对回执。** `src/coinbase.cpp` 中的 `verify_confirmation` 检查交易所返回的 `subscriptions.channels`。深度和心跳两个频道都要包含所请求的品种。官方列出了深度频道的两个别名，实连时使用 `level2_batch` 发起请求，回执中收到的是 `level2_50`。
4. **交付第一份快照。** 客户端等到订阅确认和同一条连接的 `snapshot` 都到齐才交付行情。如果快照先到，程序暂存原文和接收时间。回执通过后，暂存的快照和后续更新依次交付。单条消息上限为 32 MiB，等回执时最多暂存 64 条、合计 32 MiB。
5. **持续接收。** Beast 的 `async_read` 重组 WebSocket 分片，一次返回一条完整消息。接入层读取消息类型、品种和必要的数组字段。`bids`、`asks` 和 `changes` 中的价格与数量原样保留，供后续模块处理。一个 Asio 事件循环按顺序执行网络操作和回调，等待读取期间也能处理超时和停止信号。

```json
{"type":"subscribe","product_ids":["BTC-USD"],"channels":["level2_batch","heartbeat"]}
```

交易所按约 50 毫秒对深度更新做批处理。一条 `l2update` 可以包含多个 `changes`。程序收到消息的时间、交易所的批次时间和本地处理耗时各有独立含义。[Coinbase 行情频道](https://docs.cdp.coinbase.com/exchange/websocket-feed/channels) · [WebSocket 协议](https://docs.cdp.coinbase.com/exchange/websocket-feed/overview)

## 断线后怎样恢复

| 事件 | 客户端的处理 |
|---|---|
| DNS、连接、TLS 或 WebSocket 的初始连接阶段合计超过 15 秒 | 取消本次连接，按退避间隔重试 |
| 发出订阅后 20 秒仍缺回执或快照 | 结束会话，重新订阅。即使这时还有心跳，也需要新快照 |
| 已就绪，10 秒未收到该品种的心跳 | 结束会话，重新订阅。盘口安静且心跳正常时继续等待 |
| 对端关闭、连接中断、行情 JSON 损坏、快照之前收到目标品种的更新 | 通知下游本次会话结束，下一条连接重新等待快照 |
| 服务器明确拒绝初始订阅、回执未包含请求的频道和品种、证书校验失败 | 输出原因，以非零状态退出 |
| 达到 `--updates` 指定批数 | 发起正常 WebSocket 关闭，输出结束原因并退出 |

连续失败时的重试间隔是 1、2、4、8、16、30 秒，之后最多等待 30 秒。一次会话实际交付了更新后，下次重试从 1 秒开始。以上超时和重试值是本程序的设置。心跳提供连接活性信息，`rx` 用于还原本机观察到的接收顺序。这个频道没有给每批深度更新提供可逐条核对的连续序号。

## 下游怎样使用接入层

`src/feed.hpp` 暴露 `run_feed(config, sink)`。它占用调用线程运行事件循环，直到用户中断、收到指定批数或发生终止性错误。

| 回调 | 收到的内容 | 下游用途 |
|---|---|---|
| `on_message(const MarketMessage&)` | 快照或更新、连接编号、本地接收序号、接收时间、完整原始 JSON | 按顺序消费。若需在回调返回后持有消息，应复制所需数据 |
| `on_session_end(session, reason)` | 结束的连接编号和原因 | 将该连接上的旧盘口标为失效，等待新连接的快照 |

`src/main.cpp` 就是这个接口的一个消费者。默认打印摘要，`--raw` 打印完整行情消息。两种输出走同一条网络和协议处理路径。

## 构建与复验

构建需要 C++20 编译器、CMake 3.20 及以上、Boost 1.81 及以上头文件和 OpenSSL 3 开发包。Boost.JSON 的实现编译进一个源文件。非标准依赖位置可分别通过 `-DBoost_ROOT=...` 和 `-DOPENSSL_ROOT_DIR=...` 告知 CMake。使用动态 OpenSSL 时，运行环境须能找到其 SSL 和 Crypto 动态库。本机已将这两个 DLL 放在可执行文件旁。

```sh
cmake -S . -B build
cmake --build build --config Release
```

本机已经配置好 Visual Studio 2022 的构建目录。可以直接用项目内的 CMake 重新编译。

```powershell
& '.\build\tools\cmake\data\bin\cmake.exe' --build build --config Release
```

集成测试使用 Python 的 `websockets`（14 及以上）和 `cryptography`，在回环地址启动一个真正的 TLS WebSocket 服务。测试证书和私钥保存在忽略版本控制的 `build/test-tls` 目录，仅供本次本地测试使用。测试覆盖分片快照、非订阅品种的消息、订阅拒绝、断线后缺失快照、错误 JSON、心跳超时、盘口安静期间收到心跳，以及证书主机名不匹配。

```powershell
python tests/test_feed.py .\build\Release\marketcore-feed.exe -v
```

