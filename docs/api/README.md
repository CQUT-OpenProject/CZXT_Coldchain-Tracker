# 冷链数据接口 v1

本文定义设备记录、公开查询和运输批次操作。部署地址示例为 `https://<your-domain>`，仅用于不含敏感信息的课程数据。[schema.json](schema.json) 使用 JSON Schema Draft 7，按 `#/definitions/<名称>` 引用各类型。[examples.json](examples.json) 按下表的名称存放完整请求参数和响应体，仅供开发与测试，禁止作为线上回退数据。

## 查询

统一使用 GET，路径前缀为 `/api/v1/devices/{deviceId}`，响应为 `application/json`。下表列出必填参数。Schema 中的查询对象合并了路径参数和解码后的查询参数，URL 中不重复传 deviceId。

| 路径后缀    | 查询参数              | 参数示例        | 200 响应示例                               |
| ----------- | --------------------- | --------------- | ------------------------------------------ |
| `/latest`   | batchId               | `latestQuery`   | `latest`，设备最新时隙及同批次最近有效测温 |
| `/batches`  | 无                    | `batchesQuery`  | `batches`，运输批次列表                    |
| `/analysis` | batchId、fromMs、toMs | `analysisQuery` | `analysis`，窗口统计、温度曲线和近期样本   |
| `/samples`  | batchId、fromMs、toMs | `rangeQuery`    | `samples`，周期采样                        |
| `/alerts`   | batchId、fromMs、toMs | `rangeQuery`    | `alerts`，温度和存储事件，含恢复           |

例如，以下请求查询示例批次开始后的前 10 秒。返回对象见 examples.json 的 `samples`，其中每个 `items[].record` 也是一条设备采样示例。

```http
GET /api/v1/devices/demo-01/samples?batchId=trip-01&fromMs=1797465600000&toMs=1797465610000
```

- 时间窗口为 `[fromMs, toMs)`，必须满足 fromMs < toMs。按采样或事件发生时间筛选，跨边界的数据包先展开、去重再裁剪。未校时记录保留在存储中，不进入时间范围查询。不得用接收时间补齐缺口。
- `/analysis` 一次返回精确统计、绘图序列及最近 8 条样本。统计只计实际有效读数，`failed` 单列，`not_due` 不计失败；序列仅含有效读数和缺测或重启处的空值断点，不使用旧值、插值或平均值填充。看板使用该接口避免为长窗口逐页取回全部原始样本；核对单条证据时仍查询 `/samples`。
- 批次按 startedAtMs 降序、batchId 升序，未知开始时间排末尾。status 为 active 或 closed，活动批次的 endedAtMs 为 null。采样与事件按 atMs、bootId、seq 或 eventSeq 升序，同一时间按标识区分。字符串按 ASCII 排序。
- 三种列表可传 `limit`（默认 50，范围 1–200）和 `cursor`。首请求省略游标。续页沿用设备、路径和筛选条件，原样传回 nextCursor，从上一页末项的完整排序键之后读取。末页 nextCursor 为 null。迟到补传可能落在已读区间，刷新时从首页重新查询。
- 已知设备暂无样本返回 `200 null`。有样本但本批次无有效温度时仅 lastValid 为 null。列表无匹配项返回 `200 {"items":[],"nextCursor":null}`。未知设备或不属于该设备的批次返回 404。
- latest 仅在指定批次内取设备时间最新的时隙，不能因旧包重传而回退。同一启动内按 seq 判断先后，跨启动使用已校时的时间。无法比较的未校时记录不覆盖已校时状态，若全部未校时则选首次入库最晚的启动，再取最大 seq。lastValid 独立返回读数及其原始时间和来源。

### 错误

统一返回 `{"error":{"code":"INVALID_QUERY","message":"fromMs 必须小于 toMs"}}`。客户端按 code 分支，message 用于说明原因，不含内部异常或凭据。

| HTTP | code           | 处理                                                           |
| ---- | -------------- | -------------------------------------------------------------- |
| 400  | INVALID_QUERY  | 修正缺失、未知、重复或格式错误的参数。数字只接受十进制非负整数 |
| 400  | INVALID_CURSOR | 游标无效、过期或与筛选条件不匹配，清除后重新查询               |
| 404  | NOT_FOUND      | 核实设备与批次                                                 |
| 500  | INTERNAL_ERROR | 显示查询失败，保留原有数据                                     |
| 503  | UNAVAILABLE    | 服务暂不可用，退避重试                                         |

## 在线管理

以下路由也使用上述设备前缀，无需登录。所有操作均立即尝试发送一次。访客只能管理已有设备的批次。

| 方法与路径                      | JSON 示例          | 行为                                                            |
| ------------------------------- | ------------------ | --------------------------------------------------------------- |
| GET `/state`                    | `state`            | 查询当前批次、版本、在线剩余毫秒数、存储可写状态及最近操作      |
| POST `/operations`              | `operationRequest` | 提交新操作，返回 202 和 `operation`。sent 只表示 IoTDA 请求结果 |
| GET `/operations/{operationId}` | `operation`        | 查询操作结果                                                    |

请求使用 application/json，最大 512 字节。operationId 是 32 位小写十六进制随机串，expectedVersion 取自最近状态。batchId 为 1–24 位 ASCII 字母、数字、下划线或连字符，已有编号不可复用，保留 board-diagnostics 与 host-diagnostics。传新编号表示开始或切换，传 null 表示结束。重复同一请求返回 200 和已有结果。重复编号异文、离线、存储不可写、版本不符、已有未完成操作或批次冲突返回 409。每台设备两次受理至少间隔 5 秒，过快返回 429。

设备订阅后及每 10 秒上报 `{"state": <deviceReport>}`，切换时立即报告。仅签名回调可更新状态。25 秒未收到新状态则离线，历史卷无法刷新。控制消息格式为 `B1:<session>:<expectedVersion>:<operationId>:<expiresAtMs>:<batchId>:`，结束时批次段为空。IoTDA 下发设置 ttl 为 0，指令有效期 40 秒。设备拒绝错误会话、版本和过期指令。下一窗口前封存旧卷，核验在线状态和可用槽位后写入新状态。若条件不满足，保留原批次。

pending 表示等待设备。超时仍未获证实时显示 uncertain 并禁止继续提交。收到匹配操作和新版本后，在同一事务内结束旧批次、登记新批次并标为 applied。若到期后设备仍报告原版本，则标为 expired。重连只核对持久化结果，不重新下发。已关闭批次仍接受同批次的迟到卷。

## 设备记录

设备发送 `sample` 或 `event`。服务端将原记录放在 record 中，另加首次接收时间 receivedAtMs 和来源 source（iotda），分别形成 receivedSample 与 receivedEvent。重复投递保留原始标识、内容和首次接收时间。

- deviceId、batchId、bootId、volumeId 分别标识设备、运输批次、启动和日志卷。标识使用 1–128 个 ASCII 字母、数字、下划线或连字符。每次启动产生新 bootId，卷标识不得复用。
- atMs 为采样或事件发生时刻。所有绝对时间均为 UTC Unix 毫秒，null 表示无可信时刻。设备未校时时 atMs 必须为 null，仍记录启动以来的单调毫秒 uptimeMs。时间和序号均为非负安全整数。
- 采样键为 (deviceId, batchId, bootId, seq)。seq 是启动后的秒数，保留缺失时隙的序号间隔；当前固件每秒生成一条样本，正常相邻序号相差 1。door 为 open、closed 或 error。
- temperature.status 为 valid 时 valueC 是实测摄氏度。未到测温时间为 not_due，读取失败为 failed，两者的 valueC 均为 null。当前固件每秒记录时隙，DHT11 按规范每 3 秒尝试测温；读取失败不改变上次判定，温度事件仍立即上报。接口继续接受历史逐秒样本和缺样序号。
- 每条采样记录当时的 lowC 和 highC，要求 lowC < highC。alarm 初始为 unknown，仅由新有效读数更新。低于下限为 low，高于上限为 high，含两端点的区间内为 normal。开门和测温失败均不改变上次判定。storage 为 ok、full 或 error。
- 事件键为 (deviceId, bootId, eventSeq)，eventSeq 在一次启动内独立递增。状态变化立即上报，持续同一状态不重复触发。断线补传和周期包中的同一事件沿用原键与发生时间。
- detail.kind 为 temperature_low、temperature_high 或 temperature_recovered 时，sampleSeq 指向同一次启动、同批次的有效样本，附带原读数与上下限。触发和恢复分别记录，用各自的 atMs 表达时间。storage_full 和 storage_recovered 指明受影响的卷，无需关联成功落盘的样本。

## 本地验证

在仓库根目录运行以下命令。

```sh
vp test
vp exec wrangler d1 migrations apply DB --local
vp run dev
```

测试使用独立的临时 D1，加载迁移并将协议示例逆序写入，验证查询、重复投递、事务回滚和异常数据处理。测试结束后销毁临时库。开发服务器使用单独的本地库，首次迁移后没有设备，查询返回 404。

接入前只需在 devices 登记设备。运输批次起止时间来自设备持久化的 effectiveAtMs。Worker 内部的 storeRecords 接收已认证的设备标识、原始记录数组和首次到达服务端的时间。样本按启动、卷和不超过 30 秒的时间跨度压成 packet 行，保留每条原始样本与首次接收时间；事件仍各自成行。一个正常 30 秒投递只写一条样本包以及少量启动状态、事件记录，从而避免为 86,400 条逐秒样本写 86,400 行；异常时钟跳变导致跨度超限时会拆包。同键异文会导致整次投递回滚，禁止据此确认日志卷。[IoTDA 回调](../../iotda/README.md)使用独立的签名入口。整卷确认采用下述独立消息。

最新读数以每次启动内最大的可信采样时间对启动排序，时间相同时以首次入库顺序区分，同一启动内取最大序号。游标携带排序键和查询条件校验值，可改变页长，不能换设备、查询路径或时间范围。游标不承担访问控制。

## 整卷确认

- 持久化模式使用单个 QoS 1 PUBLISH 发送 `{"sealed":["<记录 JSON 原文>", "..."]}`。同卷 1–40 条，每条最长 768 个字符，不含换行。设备、批次、启动和卷号必须一致，样本序号和事件序号分别去重。禁止同时携带 records。正常卷包含同一 30 秒窗口中的 30 条逐秒样本及其温度事件，按样本在前、事件在后排列。即时温度事件沿用相同的卷号和事件序号。
- Worker 校验设备与主题，解析并校验每条记录。在一次 D1 事务中写入所有记录。同键同文允许重试，同键异文使整卷回滚。按数组顺序用单个 LF 拼接解码后的记录原文，末尾不加 LF，保留小数尾零。确认值为 `CC1-` 加该 UTF-8 字节串 SHA-256 的 64 位小写十六进制摘要。单包方案没有缺片列表，遗漏、截断或重排会导致报文解析失败或确认摘要不匹配，设备重发整卷。
- 设备每次连接订阅 `$oc/devices/{deviceId}/sys/messages/down`，只接受本设备主题中与待确认卷完全一致的确认值。超时 45 秒重发。确认后重新读盘比对整卷，以 LittleFS 原子重命名到 confirmed 持久化回收决定，随后删除。重启时清理 confirmed，其他待确认文件保留并重新投递。HTTP 成功、MQTT PUBACK 和其他卷的确认均不触发删除。
