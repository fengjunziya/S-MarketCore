# MarketCore · 行情接入与标准化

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
5. **持续接收。** Beast 的 `async_read` 重组 WebSocket 分片，一次返回一条完整消息。接入层读取消息类型和品种。启用标准化时，模块 2 复用已经解析好的 JSON 对象，逐档转换价格与数量，一次交付整条消息。本地接收时间仍取自网络读取完成的时刻。一个 Asio 事件循环按顺序执行网络操作和回调，等待读取期间也能处理超时和停止信号。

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
| `on_message(const MarketMessage&)` | 快照或更新、连接编号、本地接收序号、接收时间、完整原始 JSON，以及配置步长时生成的 `depth` | 按顺序消费。若需在回调返回后持有消息，应复制所需数据 |
| `on_session_end(session, reason)` | 结束的连接编号和原因 | 将该连接上的旧盘口标为失效，等待新连接的快照 |

`src/main.cpp` 是这个接口的一个消费者。默认打印摘要，已配置步长时还显示本条消息包含的档位数 `levels`。`--raw` 输出模块 1 收到的原始行情，`--normalized` 输出完整的标准化事件。

## 模块 2 · 解析与标准化

运行下面的命令，查看第一批更新里的前五个价位。每行输出的 JSON 对应一整条行情消息。

```powershell
$batch = .\build\Release\marketcore-feed.exe --normalized --updates 1 | Select-Object -Last 1 | ConvertFrom-Json
$batch.levels | Select-Object -First 5 | Format-Table
```

### 怎样读一档数据

Coinbase 的快照用 `bids`、`asks` 两个数组表示买卖盘，元素都是 `[price, size]`。更新用 `changes` 表示，元素是 `[side, price, size]`。模块 2 将两种输入都转成 `DepthLevel`。买方记为 `bid`，卖方记为 `ask`。`MarketMessage.type` 让消费者区分整本快照和局部更新。

| BTC-USD 输入示例 | 标准化档位 | 含义 |
|---|---|---|
| `["buy","10101.80000000","0.162567"]` | `bid, price_ticks=1010180, quantity_units=16256700` | 将 10,101.80 美元买价上的总挂量设为 0.162567 BTC |
| `["sell","10102.55","0"]` | `ask, price_ticks=1010255, quantity_units=0` | 清空 10,102.55 美元的卖档 |

`price_ticks` 等于十进制价格除以价格步长，`quantity_units` 等于十进制挂量除以数量步长。`DecimalIncrement` 去掉小数末尾多余的零，使用带溢出检查的 128 位整数完成对齐和整除，再检查结果能否存入有符号 64 位整数。例如价格步长为 `0.05` 时，`1.10` 对应 22 个单位，`1.11` 会触发错误。支持正步长，步长系数须能存入有符号 64 位整数，有效小数位最多 18 位。

预置的 BTC-USD、ETH-USD 价格步长均为 `0.01` 美元，数量步长均为 `0.00000001` 个基础币。预置值来自交易所产品接口，随代码保存。其他交易对仍可直接查看原始行情或摘要。如需标准化其他品种或更新已有规格，按该产品公布的 `quote_increment` 和 `base_increment` 传入 `--increments PRICE_STEP QUANTITY_STEP`。标准化输出也携带这两个步长。[BTC-USD 产品规格](https://api.exchange.coinbase.com/products/BTC-USD) · [ETH-USD 产品规格](https://api.exchange.coinbase.com/products/ETH-USD)

### 消息顺序、时间与数据错误

- **一条消息一次交付。** 快照按买盘、卖盘分别保留数组顺序。更新按 `changes` 的原顺序保留全部价位，包括同一价位在一批内出现多次的情况。程序在本地完成整批验证后才执行回调。遇到非法方向、错误字段类型、零价格、负数量、步长不符或溢出时会结束该会话并重新同步，档位错误会指出如 `changes[1]` 这样的具体位置。
- **两个时钟。** `received_us` 是本机收到整条消息的 Unix 微秒时间，`exchange_time_ns` 是交易所 `time` 解析后的 UTC Unix 纳秒时间。解析器检查日历日期、时分秒、时区偏移和纳秒精度。缺少交易所时间时输出 `null`。`session` 和 `receive_index` 沿用接入层的连接编号和本地接收顺序。
- **交易所序号。** 有有效源字段 `sequence` 时保留在 `exchange_sequence`，缺失时为 `null`。本地回调可以用 `message.depth->levels` 读取整数档位。其他 C++ 调用方在 `FeedConfig.increments` 中提供产品步长即可启用相同转换。

## 构建与复验

构建需要 C++20 编译器、CMake 3.20 及以上、Boost 1.81 及以上头文件和 OpenSSL 3 开发包。Boost.JSON 的实现编译进一个源文件。非标准依赖位置可分别通过 `-DBoost_ROOT=...` 和 `-DOPENSSL_ROOT_DIR=...` 告知 CMake。使用动态 OpenSSL 时，运行环境须能找到其 SSL 和 Crypto 动态库。本机已将这两个 DLL 放在可执行文件旁。

```sh
cmake -S . -B build
cmake --build build --config Release
```

本机已经配置好 Visual Studio 2022 的构建目录。可以直接用项目内的 CMake 重新编译。

```powershell
& '.\build\tools\cmake\data\bin\cmake.exe' --build build --config Release
& '.\build\tools\cmake\data\bin\ctest.exe' --test-dir build -C Release --output-on-failure
```

CTest 离线验证数值边界、非十进制幂的步长、买卖方向、批内重复价位、可选元数据和 UTC 时间边界。集成测试使用 Python 的 `websockets`（14 及以上）和 `cryptography`，在回环地址启动 TLS WebSocket 服务。测试证书和私钥位于忽略版本控制的 `build/test-tls`。除连接和心跳用例外，测试还会发来一批前一档合法、后一档价格步长错误的更新，核对回调输出和新会话恢复结果。

```powershell
python tests/test_feed.py .\build\Release\marketcore-feed.exe -v
```

