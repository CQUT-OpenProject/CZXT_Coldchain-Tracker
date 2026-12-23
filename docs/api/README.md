# 冷链数据接口 v1

本文说明设备记录格式、公开查询 API、在线批次管理以及持久化整卷确认协议。正式 JSON Schema 见 [schema.json](schema.json)，配套测试样例见 [examples.json](examples.json)（仅供开发和测试校验，不作为运行期兜底数据）。

设备通过串口 `CCP1` 帧配置长期云端凭据。帧的使用和升级后重配步骤见[固件配网说明](../../firmware/README.md#wi-fi-与-iotda-配网)。

## 查询接口

所有查询接口均使用 `GET`，统一前缀为 `/api/v1/devices/{deviceId}`，响应类型为 `application/json`。

| 路径        | 必填查询参数                | 说明                                                                      |
| ----------- | --------------------------- | ------------------------------------------------------------------------- |
| `/latest`   | `batchId`                   | 返回指定批次的最新时隙样本，以及同批次最近一次有效温度读数（`lastValid`） |
| `/analysis` | `batchId`、`fromMs`、`toMs` | 一次汇总窗口统计值、带缺测断点的温度曲线序列，以及近期 8 条样本           |
| `/batches`  | 无                          | 分页列出该设备的运输批次（按开始时间降序，自动排除两个诊断批次）          |
| `/samples`  | `batchId`、`fromMs`、`toMs` | 分页返回时间窗口内的逐秒原始采样记录（用于核对明细证据）                  |
| `/alerts`   | `batchId`、`fromMs`、`toMs` | 分页返回时间窗口内的温度告警与存储状态事件                                |

示例：

```http
GET /api/v1/devices/demo-01/samples?batchId=trip-01&fromMs=1797465600000&toMs=1797465610000
```

### 查询与分页约定

- **时间窗口**：统一采用左闭右开 `[fromMs, toMs)` 且要求 `fromMs < toMs`，按采样或事件发生时间（`atMs`）筛选；未校时记录（`atMs: null`）保存在库中，不进入时间范围查询。
- **曲线与统计**：`/analysis` 只统计 `valid` 读数，`failed` 单独计数，`not_due` 不计为失败；相邻有效点间隔超过 4.5 s 或跨越重启（`bootId` 变化）时插入 `valueC: null` 断点，不做插值填补。
- **最新状态判定**：`/latest` 优先选择同批次内已校时时间最新的启动，再取该启动下最大 `seq`，避免历史旧包迟到补传导致页面状态回退。
- **分页游标**：`/batches`、`/samples`、`/alerts` 支持 `limit`（默认 50，范围 1–200）和 `cursor`。游标携带上一页末项排序键及当前查询条件摘要，末页返回 `nextCursor: null`。
- **空数据与 404**：已登记设备暂无采样时 `/latest` 返回 `200 null`；列表无数据时返回 `{"items":[],"nextCursor":null}`；未知设备或批次返回 `404`。

### 错误格式

错误响应统一形如 `{"error":{"code":"INVALID_QUERY","message":"fromMs 必须小于 toMs"}}`，不包含内部异常堆栈或凭据：

| HTTP  | code             | 含义                                     |
| ----- | ---------------- | ---------------------------------------- |
| `400` | `INVALID_QUERY`  | 参数缺失、重复、包含未知字段或格式非法   |
| `400` | `INVALID_CURSOR` | 游标损坏或与当前设备/路径/时间范围不匹配 |
| `404` | `NOT_FOUND`      | 设备或批次不存在                         |
| `500` | `INTERNAL_ERROR` | 服务端查询或数据库异常                   |
| `503` | `UNAVAILABLE`    | 下游服务暂不可用，可稍后重试             |

## 在线管理

在线批次管理同样挂载在 `/api/v1/devices/{deviceId}` 下，用于控制已登记设备的运输批次（不提供删记录或改设备配置能力）：

| 方法与路径                      | 说明                                                                        |
| ------------------------------- | --------------------------------------------------------------------------- |
| `GET /state`                    | 获取设备在线状态、在线剩余毫秒数、存储可写状态、当前批次/版本及最近一次操作 |
| `POST /operations`              | 提交开始、切换（传新 `batchId`）或结束运输（传 `null`）指令，返回 `202`     |
| `GET /operations/{operationId}` | 查询单次操作的执行状态（`pending` / `uncertain` / `applied` / `expired`）   |

核心规则：

- **参数与冲突控制**：请求体上限 512 字节，包含 32 位十六进制 `operationId`、乐观锁 `expectedVersion` 和目标 `batchId`（1–24 位字母/数字/`_`/`-`，不可复用历史批次名，保留 `board-diagnostics` 和 `host-diagnostics`）。同一请求幂等重放返回 `200`；离线、存储不可写、版本不符或存在未决操作返回 `409`；同一设备 5 s 内重复提交返回 `429`。
- **下发与状态对账**：设备每 10 s 上报一次 `{"state": ...}`（超过 25 s 无心跳视为离线）。控制指令格式为 `B1:<session>:<expectedVersion>:<operationId>:<expiresAtMs>:<batchId>:`（结束运输时批次段为空），IoTDA 下发设置 `ttl: 0`、有效期 40 s。
- **事务生效**：设备在封存旧卷并确认链路存活后，以 A/B 双区持久化新版本并回报状态；Worker 收到匹配版本后在同一事务内关闭旧批次、创建新批次并将操作标为 `applied`。超时未获设备证实前状态为 `uncertain`，锁定新操作直至设备回报真实结果。

## 设备记录格式

设备上报 `sample`（采样）或 `event`（事件），服务端入库后外层包装为 `{ record, receivedAtMs, source: "iotda" }`，重复投递保留首次接收时间。

- **公共标识**：`deviceId`、`batchId`、`bootId`、`volumeId` 均为 1–128 位安全 ASCII 字符；每次重启换新 `bootId`，卷号不复用。`uptimeMs` 为启动后的单调毫秒，`atMs` 为 UTC Unix 毫秒（未校时为 `null`）。
- **采样记录（`sample`）**：唯一键 `(deviceId, batchId, bootId, seq)`。`temperature.status` 为 `valid` 时带 `valueC`，为 `not_due` 或 `failed` 时 `valueC` 为 `null`。`alarm`（`unknown` / `normal` / `low` / `high`）仅由有效测温更新，开门和测温失败不改变上次判定。`storage` 为 `ok`、`full` 或 `error`。
- **事件记录（`event`）**：唯一键 `(deviceId, bootId, eventSeq)`，仅在状态跃迁时触发。温度类事件（`temperature_low` / `temperature_high` / `temperature_recovered`）附带 `sampleSeq`、`valueC`、`lowC`、`highC`；存储类事件为 `storage_full` / `storage_recovered`。

## 整卷确认

持久化模式使用单条 QoS 1 PUBLISH 发送 `{"sealed":["<原始 JSON 行>", ...]}`，与云端构成完整的确认回收闭环：

1. **打包规则**：单卷含 1–40 条同设备、同批次、同启动、同卷号的记录（通常为 30 条逐秒样本 + 伴随温度事件），样本在前、事件在后，每行最长 768 字节且不含换行。
2. **原子入库与回执计算**：Worker 逐条校验并在单次 D1 批处理事务中写入（样本按 30 s 聚合成一行 `packets`，减少写入行数；同键同文幂等重试，同键异文触发整卷回滚）。入库成功后，将原始 JSON 行按原序以 `\n` 拼接并计算 `CC1-<SHA-256>`（64 位小写十六进制），经 [IoTDA 下行接口](../../iotda/README.md#下行管理) 发回设备。
3. **设备核验与回收**：设备订阅 `$oc/devices/{deviceId}/sys/messages/down`，收到与待确认卷完全一致的回执后，重新读盘逐字节比对，通过 LittleFS 原子重命名为 `confirmed` 再删除释放槽位。超时 45 s 未收到回执则幂等重发整卷；HTTP 200 与 MQTT `PUBACK` 均不足以触发删除。
