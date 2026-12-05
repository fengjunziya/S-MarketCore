# MarketCore

MarketCore 是一个用 C++20 写的 Coinbase 现货行情引擎。它从交易所快照建立本地买卖盘，再按每一批挂单变化更新价位。工作台把中间价走势和当时的盘口放在一起，既能看实时行情，也能回看断线前的最后一份报价。

## 快速开始

首次使用时，用 CMake 在仓库根目录的 `build/` 下构建 Release 版 `marketcore-feed`。编译好后，在仓库根目录运行这一行。

```sh
python -B web/serve.py
```

启动后会自动回放一段约五分钟的 BTC-USD 行情，包含一份快照和 5,000 批更新，离线就能看。[打开行情工作台（127.0.0.1:8871）](http://127.0.0.1:8871/)

## 在工作台看盘口

点击中间价曲线，或拖动下方时间轴，右侧盘口会切到对应的采样时刻。可以切换五档和十档，看看最优报价背后还有多少挂量。卖一价减去买一价是价差，两者的平均值是中间价。挂量不平衡度只用买一和卖一的挂量计算，两边一样多时为 0，买一挂量更大时为正。

想看断线时发生了什么，打开「录制回放」，选「断线重连样本」。最后一次有效报价的买一是 105.00 美元，卖一是 105.01 美元，两边各挂 4 BTC。把时间轴再往后拖到连接关闭，仍能查到这份报价，但盘口已标为 `stale`（过期），三个指标都显示为空。新连接收到订阅回执和快照后，指标恢复更新。[重连样本](tests/data/monitor-reconnect.jsonl)

「实时订阅」支持 BTC-USD 和 ETH-USD，也可以在这里设置 HTTP 代理。连续三次连接都没能同步盘口时，工作台会停止本次订阅，并在会话日志中显示失败阶段。完整录制会出现在回放列表里。

## 项目架构

```mermaid
flowchart TD
    coinbase["Coinbase 实时行情"] --> feed
    file["本地 JSONL 录制"] --> replay
    subgraph engine["C++20 · marketcore-feed"]
        feed["WebSocket 接入与录制"] --> decode["解析快照和增量，换算价格与数量"]
        replay["按接收顺序回放"] --> decode
        decode --> book["本地 L2 订单簿"]
        book -->|买一与卖一| factors["价差、中间价、挂量不平衡度"]
        book -->|盘口深度| monitor["行情监控"]
        factors --> monitor
    end
    monitor -->|JSONL 事件| service["Python 本地服务"]
    service -->|HTTP| browser["浏览器工作台"]
```

点击「重新回放」或「开始订阅」时，浏览器把配置交给本机的 Python 服务。服务启动已编译的 `marketcore-feed`，逐行读取它输出的 JSON，再把结果送回页面。这样，网页和命令行都能复用同一个 C++ 引擎。

## 源码结构

| 位置 | 负责什么 |
| --- | --- |
| [src/feed.cpp](src/feed.cpp) · [src/coinbase.cpp](src/coinbase.cpp) | 用 Boost.Asio、Beast 和 OpenSSL 连接 Coinbase，处理订阅回执、心跳和重连。 |
| [src/depth.cpp](src/depth.cpp) · [src/order_book.cpp](src/order_book.cpp) | 价格和数量按交易对的最小步长存成整数，买卖两侧各用有序映射保存全部已知价位。快照替换整本盘口，增量写入该档的新总量，量为零就移除该档。 |
| [src/features.cpp](src/features.cpp) · [src/monitor.cpp](src/monitor.cpp) | 从最优报价计算三个指标，按采样时刻输出盘口、心跳和连接状态。 |
| [src/recording.cpp](src/recording.cpp) | 按接收顺序保存原始行情和连接边界，回放时核对帧数和会话数。 |
| [web/](web/) | Python 提供本机 HTTP 接口，浏览器里的 JavaScript 把曲线上的选点与盘口对应起来。 |

## 构建与复验

编译依赖 CMake 3.20+、C++20 编译器、Boost 1.81+ 和 OpenSSL 3 开发包。工作台使用 Python 3 标准库，默认从 Windows 的 `build/Release/` 或 Linux 的 `build/` 查找可执行文件。测试覆盖盘口更新、指标计算、损坏消息和断线重连。[测试目录](tests/)

在 Ryzen 7 9800X3D、Windows 11、MSVC Release 上，单线程从内存中读取一批增量 JSON 到算出三个指标，耗时中位数为 **3.3 µs**，p99 为 **43.5 µs**。连续处理增量的吞吐中位数为 **151,852 批/秒**。报告列出了样本、计时范围和复测方法。[性能基准报告](benchmarks/BASELINE.md)
