# 华为云 IoTDA 接入与消息转发

设备通过 MQTT 3.1.1 + TLS（端口 8883，校验服务端证书与主机名）接入华为云 IoTDA，再由平台规则转发到 Cloudflare Workers。设备端连接参数存放在本机 `firmware/config/.env`（权限 `600`），产品协议选择 MQTT / JSON。

## 上行转发规则

1. **设备上报主题**：使用 [设备消息上报](https://support.huaweicloud.com/api-iothub/iot_06_v5_3016.html) 主题 `$oc/devices/{deviceId}/sys/messages/up`（QoS 1）。即时告警与诊断上报使用 `records` 数组，持久化封卷使用 [sealed 数组](../docs/api/README.md#整卷确认)，每次 1–40 条 [v1 记录](../docs/api/README.md)。
2. **创建转发规则**：在 IoTDA 资源空间新建“设备消息上报”转发规则，按 [过滤条件](https://support.huaweicloud.com/usermanual-Iothub/iot_01_0025.html) 限定 `notify_data.header.device_id='<实际设备ID>'` 并保留全部字段。
3. **配置 HTTPS 推送目标**：指向 Worker 同域地址 `https://<your-domain>/iotda/messages`，开启 Token 鉴权并填入 32 位随机字母数字串，与 Worker Secret `IOTDA_PUSH_TOKEN`（本地开发写在 `.dev.vars`）保持一致。请勿与设备密钥混用。
4. **先登记设备再启用规则**：D1 初始化后需先在 `devices` 表登记对应 `deviceId`（触发器会自动建立两个诊断批次），确保转发消息能正常入库。

## Worker 回调验签与状态码

Worker 按 [平台推送鉴权](https://support.huaweicloud.com/intl/en-us/usermanual-iothub/iot_01_0001.html) 校验请求头中的 `timestamp`、`nonce`、`signature`（允许 ±5 分钟时钟偏差），并按 [设备消息上报通知](https://support.huaweicloud.com/api-iothub/iot_06_v5_01205.html) 核对 `resource`、`event`、设备 ID、主题与载荷（单次通知上限 64 KiB）。因平台签名不覆盖正文，回调必须全程走 HTTPS。

| HTTP 状态码   | 含义                                                    |
| ------------- | ------------------------------------------------------- |
| `200`         | D1 事务提交成功（若为封存卷，同时已成功触发回执下发）   |
| `400`         | 通知结构、记录字段或设备归属校验失败                    |
| `401`         | 回调签名无效或时间戳超出允许偏差                        |
| `413` / `415` | 请求体超过 64 KiB 或非 `application/json`               |
| `500`         | 数据库写入或其他服务端异常                              |
| `503`         | `IOTDA_PUSH_TOKEN` / 下行凭据未配置，或整卷回执下发失败 |

> 重复投递会保留首次接收时间；HTTP `200` 与 MQTT `PUBACK` 仅代表消息已收妥，不直接触发设备删除本地日志卷。

## 下行管理

Worker 在 D1 提交成功后，调用 IoTDA [消息下发 API](https://support.huaweicloud.com/api-iothub/iot_06_v5_0059.html) 向设备推送两类消息：

- **`CC1-<SHA-256>` 整卷确认回执**：仅在整卷记录成功入库后下发，重复投递幂等重发同一回执。
- **`B1` 在线批次控制指令**：显式设置 `ttl: 0`（禁止平台离线缓存，仅当前在线会话有效），详见 [在线管理](../docs/api/README.md#在线管理)。

### 下行凭据配置

在本地 `.dev.vars` 或线上 Worker Secrets 中配置以下变量（建议创建仅具目标设备消息下发权限的最小化 IAM 身份，严禁写入代码库、网页或 APK）：

- `IOTDA_API_ENDPOINT`：实例的 HTTPS 应用侧地址（不含路径，北京四标准版域名自动使用 `V11-HMAC-SHA256` 派生签名）
- `IOTDA_PROJECT_ID`：32 位华为云项目 ID
- `IOTDA_ACCESS_KEY` / `IOTDA_SECRET_KEY`：IAM 访问密钥

## 本机链路诊断

无需开发板，可用 `scripts/check-iotda.py` 单独验证“MQTT 登录 → IoTDA 规则转发 → Worker 入库 → HTTPS 查询”链路（运行前请先断开真机 MQTT，避免同设备互踢）：

```sh
python3 -m venv build/iotda-check
build/iotda-check/bin/python -m pip install paho-mqtt==2.1.0

# 仅验证 MQTT 鉴权与连接
COLDCHAIN_API_BASE=https://<your-domain>/api/v1/devices/ \
  build/iotda-check/bin/python scripts/check-iotda.py

# 发送一条诊断记录并轮询查询接口，直至确认写入 D1（使用独立的 host-diagnostics 批次）
COLDCHAIN_API_BASE=https://<your-domain>/api/v1/devices/ \
  build/iotda-check/bin/python scripts/check-iotda.py --send --timeout 600
```

若接口返回完整匹配记录，脚本会输出 `D1 verified`。如果超时未见数据，可前往 IoTDA 控制台“消息跟踪”排查规则触发和目标域名 HTTPS 证书链（若使用 Cloudflare 代理，需启用 SNI 并核对转发目标的 CA 证书）。
