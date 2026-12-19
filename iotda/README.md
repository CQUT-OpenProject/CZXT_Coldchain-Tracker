# IoTDA 设备消息接入

设备使用 MQTT 3.1.1 和 TLS 端口 8883，校验服务端证书和主机名。连接参数来自本机权限为 600 的 `firmware/config/.env`。产品使用 MQTT 和 JSON，自定义设备类型。设备密钥仅用于[密钥鉴权](https://support.huaweicloud.com/devg-iothub/iot_02_0203.html)，不要与转发令牌或管理密钥混用。

## 上行消息

- 使用[设备消息上报](https://support.huaweicloud.com/api-iothub/iot_06_v5_3016.html)主题 `$oc/devices/{deviceId}/sys/messages/up`，QoS 1。即时事件和非持久化诊断上报使用 records 数组，持久化卷使用 [sealed 数组](../docs/api/README.md#整卷确认)。数组中放 1–40 条 [v1 记录](../docs/api/README.md)，包括逐秒样本和即时事件；DHT11 未到测温时间时温度状态为 `not_due`。
- 在设备所在资源空间创建数据转发规则，触发事件选择设备消息上报。使用[过滤条件](https://support.huaweicloud.com/usermanual-Iothub/iot_01_0025.html) `notify_data.header.device_id='实际设备ID'`，保留全部字段。
- 目标设置为第三方应用 HTTPS 推送，地址为 Worker 同域的 `/iotda/messages`，启用 Token 鉴权。使用 32 位随机字母数字串，Worker 使用 `IOTDA_PUSH_TOKEN` Secret。本地使用根目录的 `.dev.vars`，不要上传此文件。根据控制台要求配置对应域名的 CA 证书。
- 先初始化空库并登记设备，再启用规则。设备消息必须与已登记的 deviceId、batchId 匹配。本机连通性诊断和实际运输使用独立批次，禁止把诊断读数当成业务测温结果。

## 回调

Worker 按[平台推送鉴权](https://support.huaweicloud.com/intl/en-us/usermanual-iothub/iot_01_0001.html)校验 timestamp、nonce、signature，允许 5 分钟时钟偏差。平台签名不覆盖正文，必须使用 HTTPS，避免记录请求头。按[设备消息上报通知](https://support.huaweicloud.com/api-iothub/iot_06_v5_01205.html)检查 resource、event、设备 ID、主题和 content。content 允许对象或序列化后的 JSON。限制整个通知不超过 64 KiB。

仅在 D1 事务成功后返回 200。配置缺失返回 503，签名失效返回 401，通知格式错误返回 400，超出大小限制返回 413，非 JSON 请求返回 415。入库异常返回 500。重复投递保留首次接收时间。此响应与 MQTT PUBACK 都不能确认整卷或触发设备擦除。

## 下行管理

实时状态与采样共用设备上报主题，转发时保留完整 state 对象。详见[在线管理](../docs/api/README.md#在线管理)。[CreateMessage](https://support.huaweicloud.com/api-iothub/iot_06_v5_0059.html) 对 B1 控制消息显式设置 `ttl: 0`，禁止离线缓存。CC1 仅确认数据库已接收整卷，独立于操作状态。公开接口无法直接提供消息正文或下行主题。

本机开发在忽略的 `.dev.vars` 设置 `IOTDA_API_ENDPOINT`（实例的 HTTPS 应用侧地址，不含路径）、`IOTDA_PROJECT_ID`（32 位项目 ID）、`IOTDA_ACCESS_KEY` 和 `IOTDA_SECRET_KEY`（仅允许目标设备消息下发的 IAM 身份）。线上用同名 Worker Secrets。已有的 IOTDA_PUSH_TOKEN 继续用于上行验签。不要复用设备密钥。

Worker 在 D1 提交后签名调用[消息下发](https://support.huaweicloud.com/usermanual-Iothub/iot_01_0331.html)。北京四标准版实例使用 `V11-HMAC-SHA256` 衍生签名（按域名自动切换），`fetch` 使用 `redirect: 'manual'` 避免 Workers 运行时拒绝 `redirect: 'error'`。配置缺失或下发返回非成功状态时封卷请求返回 503，网络异常返回 500，已入库记录保留。重复投递重新下发同一确认。线上已验证整卷确认下发与设备回执回收闭环。

管理凭据只放 Worker Secrets，禁止放入设备、网页、APK 或版本库。

## 本机链路诊断

只在目标设备没有连接 MQTT 时运行，避免同一身份的连接相互挤占。需事先在目标 D1 登记设备，系统自动创建独立的 `host-diagnostics` 批次。通过环境变量 `COLDCHAIN_API_BASE`（或 `--api-base`）指定 `https://<your-domain>/api/v1/devices/`。默认只验证 MQTT 登录。加上 `--send` 会向线上发送一条无传感器诊断记录，使用随机启动和卷标识及失败测温。该记录只出现在指定诊断批次的查询中。

```sh
python3 -m venv build/iotda-check
build/iotda-check/bin/python -m pip install paho-mqtt==2.1.0
build/iotda-check/bin/python scripts/check-iotda.py
build/iotda-check/bin/python scripts/check-iotda.py --send --timeout 600
```

脚本收到 PUBACK 后用原始时间窗口轮询 HTTPS 查询，只有整条记录和来源匹配才输出 D1 verified。超时保留查询地址，用于排查延迟。IoTDA 消息跟踪可按设备检查规则触发与 HTTP 推送结果。若域名使用 Cloudflare 代理，检查转发目标的 CA 信任链，并启用 SNI，证书域名填写 `<your-domain>:443`。边缘证书链可能变化，需要重新核实。不要关闭 TLS 校验。
