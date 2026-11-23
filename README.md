# MarketCore · 行情接入、订单簿、特征计算、录制回放与健康监控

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

## 模块 3 · 本地订单簿

`--book` 将模块 2 的标准化事件送入内存中的 `OrderBook`。每处理完一条快照或一批更新，就输出一条 JSON。`bids` 从最高买价向下排，`asks` 从最低卖价向上排，每边最多显示十档。数组的第一个元素就是该侧最优报价。`bid_count`、`ask_count` 是本地保存的全部非零价位数。

从仓库目录运行以下 PowerShell 命令，查看第三批更新处理完时的买盘和卖盘。连接结束也会输出一条 `stale` 记录，因此示例选取最后一条 `live` 盘口。

```powershell
$book = .\build\Release\marketcore-feed.exe --book --updates 3 |
    ForEach-Object { $_ | ConvertFrom-Json } |
    Where-Object { $_.state -eq 'live' } |
    Select-Object -Last 1
$book.bids | Format-Table price, quantity
$book.asks | Format-Table price, quantity
```

### 快照和更新如何改变盘口

`src/order_book.cpp` 用两张 `std::map` 保存买卖盘，键是整数价格 `price_ticks`，值是该档总挂量 `quantity_units`。下面用三条可手算的消息说明更新规则。

| 消息 | 买一 | 卖一 |
|---|---|---|
| 快照含买盘 99.99 × 120、99.98 × 200，卖盘 100.01 × 80 | 99.99 × 120 | 100.01 × 80 |
| 同一批先把 99.99 的买量设为 60，再设为 30 | 99.99 × 30 | 100.01 × 80 |
| 把 99.99 的买量设为 0 | 99.98 × 200 | 100.01 × 80 |

- **快照替换整本。** 程序先在临时买卖表里构建新状态。整条消息通过校验后，用 `swap` 替换两张旧表。快照中省略的旧价位随之移出盘口。
- **更新只处理涉及的价位。** 程序按到达顺序暂存本批中每个方向、每个价格的最后一次赋值。正数表示新增或覆盖，零表示删除。暂存完成后，将新节点移入主表，修改已有节点的挂量，最后推进事件位置。每个有效批次只发布一次。单写者事件循环保证读者收到完整的结果。
- **内存保留频道可见的全部深度。** 买一撤掉后，原来的买二升为买一，第十一档也能进入展示范围。`best(BookSide::bid)` 和 `best(BookSide::ask)` 直接取树的端点。`top(n)` 各取前 `n` 档，返回持有自身数据的 `BookView`。单边为空时，该侧返回空数组，C++ 最优报价查询返回 `std::nullopt`。
- **连接决定盘口有效期。** 首份快照前是 `waiting_for_snapshot`，成功应用快照后是 `live`。`on_session_end` 会清空该会话的盘口并发布 `stale` 和结束原因。更高编号的会话需要自己的快照。过期会话的消息和关闭通知，以及同一会话内已经应用或更早的接收位置，都不会覆盖较新的盘口。

输出同时保留整数 `price_ticks`、`quantity_units` 和便于阅读的十进制 `price`、`quantity`。十进制字符串按本品种步长精确还原。其他品种可以通过 `--increments PRICE_STEP QUANTITY_STEP` 指定与标准化模块一致的步长。

## 模块 4 · 特征计算

`--features` 在订单簿完成每条快照或整批更新后，输出一行 JSON。从仓库目录运行下面的 PowerShell 命令，可以看到三个指标如何随行情变化。

```powershell
.\build\Release\marketcore-feed.exe --features --updates 3 |
    ForEach-Object { $_ | ConvertFrom-Json } |
    Format-Table type, state, receive_index, spread, mid_price, imbalance, unavailable_reason
```

`calculate_features(book)` 取当前盘口的 `top(1)`。返回的 `FeatureSnapshot` 保存这一事件的买一、卖一和事件位置，以及三个数值或一个不可用原因。每批只读两个价位，读取量与订单簿总档数无关。即使一批更新只改动较深的档位，仍会用新的接收位置输出本批结果。

| 输出字段 | 计算方法 | 表示方式 |
|---|---|---|
| `spread` | 卖一价格 − 买一价格 | 报价币种的精确十进制字符串 |
| `mid_price` | （买一价格 + 卖一价格）÷ 2 | 报价币种的精确十进制字符串，允许半个报价步长 |
| `imbalance` | （买一挂量 − 卖一挂量）÷（买一挂量 + 卖一挂量） | 无量纲浮点数，范围 [−1, 1]。正数表示买一挂量较多 |

以下例子取价格步长 0.01 美元。不平衡度在表中保留六位小数。

| 连续事件 | 买一（美元 × 数量） | 卖一（美元 × 数量） | 价差 | 中间价 | 不平衡度 |
|---|---|---|---:|---:|---:|
| 初始快照 | 99.99 × 120 | 100.01 × 80 | 0.02 | 100.00 | +0.200000 |
| 将买一数量设为 60 | 99.99 × 60 | 100.01 × 80 | 0.02 | 100.00 | −0.142857 |
| 删除买一，原买二升为买一 | 99.98 × 200 | 100.01 × 80 | 0.03 | 99.995 | +0.428571 |

### 精度和可用性

- `FeatureValues` 用 `spread_ticks` 存价差的整步数，用 `mid_half_ticks` 存中间价的半步数。两个非负 64 位有符号价格之和能放进 64 位无符号整数。输出时复用产品价格步长做整数换算，所以价格步长为 0.05 时也能精确显示 100.05 和 100.10 的中间价 `100.075`。
- 买卖挂量先用整数求差，再除以无符号整数总量得到 `double`。即使两个大挂量只差一个最小数量单位，求差时也能保留这一单位。订单簿会删除挂量为零的档位。
- 每条数据带有 `product`、`session`、`receive_index`、本地接收时间、可选的交易所时间与序号。`best_bid` 和 `best_ask` 给出本次计算使用的报价和数量，便于用同一条输入复核结果。
- 不能计算时，`available` 为 `false`，三个数值均为 `null`。`unavailable_reason` 区分 `waiting_for_snapshot`（等待快照）、`empty_book`（空盘）、`missing_bid` 或 `missing_ask`（缺少一侧）以及 `stale_book`（会话结束）。会话结束记录的 `reason` 另行说明网络中断、主动结束等原因。
- 本模块将完成整批更新后买一高于卖一的盘口标为 `crossed_book`，并保留两侧报价供检查。后续批次恢复正常时自动恢复指标。买卖同价时仍是有效双边报价，价差为零。

## 模块 5 · 行情录制与回放

从仓库目录运行以下 PowerShell 命令。`--record` 在显示实时行情的同时创建录制文件。程序收到三批更新后结束，此时可以断网，用同一份文件查看特征或十档盘口。

```powershell
$feed = '.\build\Release\marketcore-feed.exe'
$file = ".\build\btc-usd-$(Get-Date -Format yyyyMMdd-HHmmss-fff).jsonl"
& $feed --product BTC-USD --features --updates 3 --record $file
& $feed --replay $file --features
& $feed --replay $file --pace realtime --book
```

回放默认使用 `--pace fast`，读完一条就处理下一条。`--pace realtime` 从第一条事件立即开始，按录制时的单调时钟间隔交付后续事件，包括两次连接之间的等待时间。程序用同一个起点安排各条事件，前一条的处理耗时会计入间隔。两种速度都把原来的接收时间交给订单簿，按录下的会话结束事件使盘口失效。交易对、步长和在线交付批数从文件头读取。

### 文件里保存什么

使用 UTF-8 JSON Lines，每个物理行对应一条记录。录制点位于 WebSocket 重组完整文本之后、Coinbase 解析器之前。原文作为 JSON 字符串写入 `raw`，其中的引号和换行可以原样还原。

| `kind` | 保存的内容 | 回放时的用途 |
|---|---|---|
| `header` | 格式版本、交易对、价格和数量步长、是否启用深度校验、更新批数上限 | 恢复当时的解析设置 |
| `frame` | 连接编号、从 1 开始的接收序号、接收时的 Unix 微秒时间、单调时钟偏移和完整原文 | 按原顺序重新处理订阅回执、心跳、快照、更新及异常文本 |
| `session_end` | 连接编号、结束原因、单调时钟偏移，以及最后一条输入是否触发解析错误 | 清空旧盘口，下一次连接重新等待回执和快照 |
| `end` | 整份录制的文本消息数与已结束的会话数 | 发现缺失的文件尾，并核对消息和会话总数 |

回放逐行调用在线接入使用的 `Subscription::receive`。一条订阅回执即使晚于快照到达，也会按原有规则释放暂存的行情。遇到损坏的交易所消息，原文和紧随其后的会话结束原因可以一起检查。选择 `--book` 或 `--features` 时，模块 3 和 4 会根据这些输入重新生成结果。录制未知品种时，传入 `--increments PRICE_STEP QUANTITY_STEP` 可将该品种的步长保存在文件头，供离线计算使用。

录制文件采用独占创建，已有的同名文件会保留。每条记录同步写出并刷新到操作系统缓冲区。回放检查每次连接的接收序号和会话顺序，遇到缺行、截断或统计不符会报告文件行号，并以非零状态退出。由于回放按行处理，发现错误前可能已经输出了有效的前缀，可用 PowerShell 的 `$LASTEXITCODE` 判断整份录制是否通过校验。

## 模块 6 · 健康状态、输出和监控

加上 `--monitor` 后，程序仍逐条处理行情，默认每秒向标准输出写一行 JSON。连接开始、发出订阅、盘口首次就绪、达到更新上限和会话结束也会触发报告。在仓库目录运行下面的 PowerShell 命令，可以一边查看摘要，一边把包含十档买卖盘及全部指标的报告保存到文件。省略 `--updates` 会持续监控。

```powershell
$feed = '.\build\Release\marketcore-feed.exe'
$log = ".\build\health-$(Get-Date -Format yyyyMMdd-HHmmss-fff).jsonl"
& $feed --product BTC-USD --monitor --interval-ms 1000 --updates 30 |
    Tee-Object -FilePath $log |
    ForEach-Object { $_ | ConvertFrom-Json } |
    Format-Table connection_state, book_state, frames_received, updates_applied, reconnects, parse_errors, spread, mid_price
```

### 怎样读一条报告

| 观察对象 | 字段 | 含义 |
|---|---|---|
| 连接与盘口 | `connection_state`、`book_state`、`reason` | 连接经历 `connecting`、`syncing`、`ready`。输入出错时开始关闭，结束后为 `disconnected`。订单簿独立显示等待首张已确认快照、有效或过期 |
| 行情与指标 | `bids`、`asks`、`bid_count`、`ask_count`、`spread`、`mid_price`、`imbalance` | 数组各取前十档，总档数统计整本。三个指标共用模块 4 的计算规则，`available` 与 `unavailable_reason` 给出可用性和原因 |
| 最近活动 | `last_received_us`、`last_heartbeat_us`、`receive_age_ms`、`heartbeat_age_ms` | 前两项是本会话最后收到的完整文本和目标品种心跳的 Unix 微秒时间，后两项用单调时钟计算距报告时刻的毫秒数。新会话从空值开始 |
| 消息和错误 | `frames_received`、`heartbeats`、`snapshots_applied`、`updates_applied`、`reconnects`、`parse_errors`、`protocol_errors` | 均从本次运行开始累计。文本消息数包含回执、心跳和损坏文本。快照、更新仅计入已应用的整批。首连之后每启动一次连接尝试计一次重连。JSON、字段和步长错误计入解析错误，订阅拒绝、快照前收到更新等计入协议错误 |
| 积压和调度 | `pending_messages`、`pending_bytes`、`peak_pending_messages`、`peak_pending_bytes`、`timer_lag_ms` | 前四项直接读取订阅回执到达前暂存的行情及原文大小，峰值跨会话累计。就绪后在同一事件循环同步处理。`timer_lag_ms` 是最近一次在线采样定时器比计划晚执行的毫秒数 |
| 录制完整性 | `source`、`recording_state`、`recording_error` | 在线可见 `off`、`writing`、`complete` 或 `incomplete`。回放读到合法文件尾并核对总数后为 `verified`，文件损坏为 `invalid`，输出视图处理失败时为 `unverified` |

例如，心跳持续到达而价格保持不动时，`last_receive_index` 会前进，`book_receive_index` 可以保持原值。达到更新上限时先发布最后一批行情的计算结果，再进入关闭握手。停止接收后，监控保留最后一次已应用的十档、档数和接收位置供核对，将 `book_state` 标为 `stale`，三个指标同时变为 `null`。下一次连接从空盘口开始。要查看文件中最后一次有效报告的买盘，可以运行下面的命令。

```powershell
$lastLive = Get-Content -LiteralPath $log | ForEach-Object { $_ | ConvertFrom-Json } |
    Where-Object { $_.available } | Select-Object -Last 1
$lastLive.bids | Format-Table price, quantity
```

### 离线复现一次错误与重连

仓库内的教学录制使用人工报价。第一段连接先收到快照，120 毫秒后收到订阅回执，随后收到心跳和一条损坏的 JSON。第二段连接收到新快照后，最后一批更新使买一和卖一挂量相等，不平衡度变为零。

```powershell
& $feed --replay .\tests\data\monitor-reconnect.jsonl --monitor --interval-ms 50 |
    ForEach-Object { $_ | ConvertFrom-Json } |
    Format-Table event, session, connection_state, book_state, pending_messages, parse_errors, available, imbalance
```

在线使用 Asio 定时器，等待网络数据或等待重连期间仍会刷新。回放用文件里的单调时间推进，按原节奏和快速回放得到相同报告。对于两个历史事件之间的长空档，回放显示第一次到期的静默采样，合并后续重复的空闲刷新。版本 1 录制从首条文本或会话结束开始还原连接状态。回放的 `timer_lag_ms` 为 `null`，在线定时器延迟属于原采集进程。

## A1 性能基准

固定样本包含 Coinbase BTC-USD 的一份完整快照和 5,000 批真实更新。脚本先核对重复回放的十档盘口和因子，再用 Release 程序测各阶段的 p50、p99 和每秒处理批数。复测使用仓库内的压缩录制，可以离线运行。

```powershell
python .\benchmarks\run.py
```

在本机 Ryzen 7 9800X3D 上，增量从原始 JSON 到三个因子算出的 p50 为 3.3 µs，p99 为 43.5 µs。分阶段耗时、完整命令行回放、文件与终端写出测量见基准报告。[性能基线与复现方法](benchmarks/BASELINE.md)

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

订单簿的离线测试覆盖快照替换、最优档删除、第十一档补位、空盘、迟到消息和非法批次。端到端测试另用 Python 字典维护参考盘口，逐批核对 C++ 输出的总档数、排序和数量，并验证断线时清空和重连后的新快照。

特征测试覆盖半步中间价、极大整数、挂量仅相差一个单位、单边及交叉盘口。TLS 测试用 Python 的 `Decimal` 根据预期买一和卖一独立复算三个指标，并验证批内多次修改只发布一次、会话结束清空指标和重连后重新计算。

录制测试逐行比对在线特征和两种速度的回放结果，覆盖异常原文、重连、快照先于回执、缓存更新超过交付上限、原始录制转为特征、已有文件保护、时钟回拨和文件截断。

监控的离线用例验证记录时间回拨、回执前积压、异常输入后的指标失效和新会话恢复。TLS 集成测试在连接静默时检查定时报告，核对两次会话的计数及盘口，并截断一份录制以验证文件错误的报告。

```powershell
python tests/test_feed.py .\build\Release\marketcore-feed.exe -v
```

