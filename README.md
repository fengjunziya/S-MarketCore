# MarketCore

MarketCore 用 C++20 接收 Coinbase Exchange 的现货行情，在内存里维护买卖盘。默认订阅 `BTC-USD`。每处理完一批更新，就可以查看买卖盘前十档，也可以用买一和卖一计算价差、中间价和挂量不平衡度。

实时订阅和文件回放走同一套盘口代码。仓库里有一段不到一秒的重连样本，离线就能看到两次连接各自的盘口，以及断线时的最后一条记录。

## 构建与复验

需要 C++20 编译器、CMake 3.20+、Boost 1.81+ 头文件和 OpenSSL 3 开发包。从仓库根目录配置、构建并运行测试。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

若依赖装在自定义目录，配置时可用 `-DBoost_ROOT=...` 和 `-DOPENSSL_ROOT_DIR=...` 指定。Windows 使用动态 OpenSSL 时，SSL 和 Crypto 的 DLL 需在 `PATH` 中或可执行文件旁。

下面是 Windows PowerShell 示例。Linux 的单配置构建可直接运行 `./build/marketcore-feed --replay tests/data/monitor-reconnect.jsonl --features`。

```powershell
$feed = '.\build\Release\marketcore-feed.exe'
$sample = '.\tests\data\monitor-reconnect.jsonl'
& $feed --replay $sample --features |
    ForEach-Object { $_ | ConvertFrom-Json } |
    Format-Table session, type, state, spread, mid_price, imbalance
```

样本里有两次连接。第一次故意放进了一条损坏的消息，所以会看到 `invalid exchange JSON`。第二次连接用新快照重建盘口。最后一批更新后，买一是 105.00，卖一是 105.01，两边各挂 4 BTC，因而价差为 0.01，中间价为 105.005，不平衡度为 0。再往下一行就是连接结束，状态变成 `stale`，三个指标都变成 `null`。[查看样本](tests/data/monitor-reconnect.jsonl)

## 网页工作台

构建好 Release 程序后，在仓库根目录运行 `python -B web/serve.py`，浏览器打开 [本机行情工作台](http://127.0.0.1:8871/)。页面第一次打开会读入仓库附带的 Coinbase BTC-USD 真实录制。点击走势图或拖动时间轴，右侧订单簿会跟着切换到当时的报价。回放结束后默认选中最后一份有效切片，也可以拖到末尾查看过期状态。

在「运行配置」里可以换录制、导入自己的 MarketCore JSONL，或连接 Coinbase 订阅 BTC-USD、ETH-USD。实时会话用 `marketcore-feed --monitor --record` 驱动。完整录制会出现在录制列表，当前会话的监控输出可通过「导出日志」下载。

实时订阅默认跟随系统网络设置。「网络连接」里可以选择直连，或指定一个无需密码的 HTTP 代理。代理建立隧道后，MarketCore 仍验证 Coinbase 的证书。连续三次都没有等到订阅回执和初始快照，工作台就结束本次订阅，并显示失败阶段。收到有效快照且确认订阅后，失败次数清零。网络恢复后，点「重新订阅」即可。

直接运行命令行时，默认直连并持续重试。`--max-connect-attempts 3` 可以限制连续失败次数，`--proxy HOST PORT` 可以指定 HTTP 代理。

页面保留最近 6,000 条监控事件，导出日志包含整场记录。工作台只监听本机。可用 `--port` 更换端口，`--engine` 指定可执行文件。导入的文件与会话记录保存在 `build/workbench/`。[网页与引擎入口](web/serve.py)

## 源码结构

从 `src/main.cpp` 可以跟到两条输入路径。实时模式由 `feed.cpp` 收 WebSocket 消息，回放模式由 `recording.cpp` 读文件。两条路径都把原始消息交给 Coinbase 解析器，随后共用订单簿和指标计算。其他 C++ 程序也可以通过 `run_feed(config, sink)` 接收行情和会话结束通知。[C++ 回调接口](src/feed.hpp)

| 位置 | 负责什么 |
| --- | --- |
| [web/](web/) | 网页行情工作台。`serve.py` 启动行情进程，`app.js` 把同一时刻的曲线、指标和盘口连起来。 |
| [src/main.cpp](src/main.cpp) | 解析命令行，把输入接到盘口、指标或监控输出。 |
| [src/feed.cpp](src/feed.cpp) · [src/coinbase.cpp](src/coinbase.cpp) | 前者用 Boost.Asio、Beast 和 OpenSSL 建立连接、处理超时与重连。后者订阅 `level2_batch` 和心跳，等订阅回执和本次连接的快照都到齐，再交付行情。 |
| [src/depth.cpp](src/depth.cpp) | 按交易对的价格和数量步长，把十进制字符串转成整数。BTC-USD 的一个价格单位为 0.01 美元。 |
| [src/order_book.cpp](src/order_book.cpp) | 买卖两侧各用一张 `std::map` 保存全部已知价位。快照替换整本，增量只修改涉及的价位。 |
| [src/features.cpp](src/features.cpp) · [src/book_output.cpp](src/book_output.cpp) | 取买一、卖一计算指标，把盘口或指标写成每行一条的 JSON。 |
| [src/recording.cpp](src/recording.cpp) · [src/monitor.cpp](src/monitor.cpp) | 前者保存原始帧、接收顺序和会话边界。后者跟踪连接状态、最近心跳、解析错误和最后一份报价。 |
| [tests/](tests/) · [benchmarks/](benchmarks/) | 测试盘口规则和断线恢复。基准目录另有固定的真实行情、测量程序和结果。 |

Coinbase 发来某价位的数量 `0.4`，意思是**把该档总量设为 0.4**。数量为零就删除这一档。一批里可以多次修改同一个价格，程序按消息内的顺序处理，整批结束才发布结果。内存保存频道可见的全部深度，因此买一整档撤掉后，原来的买二会升为买一。[Coinbase 频道说明](https://docs.cdp.coinbase.com/exchange/websocket-feed/channels)

## 实时行情与录制

下面的命令录下 BTC-USD 的一份快照和 30 批更新，同时查看指标。`--record` 要求使用新文件名。第二条命令按录制时的间隔回放，改看每边最多十档的买卖盘。

```powershell
$capture = ".\build\btc-usd-$(Get-Date -Format yyyyMMdd-HHmmss-fff).jsonl"
& $feed --product BTC-USD --features --updates 30 --record $capture
& $feed --replay $capture --pace realtime --book
```

一个进程订阅一个交易对。BTC-USD 和 ETH-USD 已预置步长，其他品种可用 `--increments PRICE_STEP QUANTITY_STEP` 指定。省略 `--updates` 会持续运行。命令行提供以下输出方式，每次选择一种。

| 参数 | 可以看到什么 |
| --- | --- |
| `--raw` / `--normalized` | 交易所原始行情，或换算为整数价位和数量后的整批数据。 |
| `--book` | 买卖盘前十档，以及两侧实际保存的价位总数。 |
| `--features` | 价差 `spread`、中间价 `mid_price`、买卖一挂量不平衡度 `imbalance`。不平衡度等于两边挂量之差除以总和，正值表示买一挂量更大。 |
| `--monitor` | 盘口和指标，外加心跳、重连次数、解析错误和录制状态。`--interval-ms` 可调采样间隔。 |

接收序号 `rx` 会把心跳和订阅回执也算进去，所以两条盘口消息的编号可能不相邻。连接关闭后，订单簿清空，监控单独保留最后看到的报价，方便对照断线前的记录。此时 `book_state` 为 `stale`，指标暂停。新连接只有拿到自己的快照才恢复计算。回放时，`recording_state` 变成 `verified` 表示已读到文件尾，并核对过帧数和会话数。可以用同一份重连样本观察这两个状态。

```powershell
& $feed --replay $sample --monitor --interval-ms 50 |
    ForEach-Object { $_ | ConvertFrom-Json } |
    Format-Table event, session, book_state, parse_errors, recording_state
```

## 测试与性能

CTest 覆盖数值转换、订单簿、指标、监控回放和基准程序。另有一组 Python 集成测试，会在本机启动 TLS WebSocket 服务，送入正常行情、损坏消息和断线事件，检查客户端实际输出。[集成测试](tests/test_feed.py)

```powershell
python -m pip install "websockets>=14" cryptography
python tests/test_feed.py .\build\Release\marketcore-feed.exe -v
```

基准使用一份 Coinbase BTC-USD 录制，含一张有 36,356 个价位的快照和 5,000 批增量更新。在 Ryzen 7 9800X3D、Windows 11、MSVC 19.44 的 Release 构建上，**从内存中的一批增量 JSON 到三个指标可用**，单线程耗时的中位数（p50）为 **3.3 µs**，99% 分位数（p99）为 **43.5 µs**。连续处理增量时，七轮吞吐量的中位数为 **151,852 批/秒**。读文件、格式化和写输出的耗时在报告中单列。[基准报告](benchmarks/BASELINE.md) · [样本与校验值](benchmarks/data/manifest.json)

用 Python 复测时，脚本会先核对样本的 SHA-256 和两次回放得到的盘口、指标，再开始计时。

```sh
python benchmarks/run.py
```
