# Coldchain Tracker

Coldchain Tracker 是医药冷链运输温控追溯系统。BearPi-Pico H3863 固件位于 `firmware/`，华为云 IoTDA 接入配置位于 `iotda/`。`worker/` 使用 TypeScript、Hono 和 Cloudflare D1，在 Cloudflare Workers 上同域提供 API 和 `web/` 静态页面。浏览器与 `android/` 下的 Kotlin WebView 共用页面。

## 架构与数据安全

- 将引脚、电平和驱动适配集中在板级代码中。每秒记录采集时隙，DHT11 按规范每 3 秒尝试读取；未到测温时间明确标记，不得用旧值或插值冒充有效读数。每 10 秒落盘、每 30 秒封包上报，避免网络重连和补传阻塞采样。
- 启用 LittleFS 前核实目标分区和烧录范围，保留升级区 `0x21`。掉电恢复时挂载失败不得自动格式化。
- Worker 校验 IoTDA 回调并幂等写入 D1。设备仅在核对并持久化整卷入库确认后回收日志。MQTT PUBACK 和 HTTP 成功响应均不足以触发回收。
- 云端管理密钥使用 Worker Secrets。禁止将凭据写入仓库、网页、APK 或日志。WebView 仅加载受信任的 HTTPS 页面。

## 开发与测试

- Worker 使用严格 TypeScript。在外部输入和存储边界校验数据，保留错误原因。不要用空结果掩盖读取失败，也不要手改 Wrangler 生成的类型。
- 优先复用现有模块，避免无实际用途的包装和抽象。修改协议时同步更新 `docs/api/` 和相关测试。重点覆盖重复投递、断电恢复、日志回收和实际回归。
- 统一使用 Vite+（`vp`）管理 Node.js、pnpm 和项目任务。首次安装或依赖变化后运行 `vp install`，修改 Wrangler 绑定后运行 `vp run types`。按改动范围执行以下检查，说明未验证项。仅修改文档时可跳过构建和测试。

| 范围    | 验证方式                                                                       |
| ------- | ------------------------------------------------------------------------------ |
| Worker  | 在根目录运行 `vp check`、`vp test`、`vp run build`，使用本地 D1 验证数据库变更 |
| Web     | 运行 `vp run dev`，检查桌面和窄屏布局                                          |
| Android | 在 `android/` 运行 `./gradlew :app:assembleDebug`                              |
| 固件    | 运行 `vp run test:firmware` 和 `vp run build:firmware`，硬件行为需在真机上验证 |

## Git

- 仅在用户明确要求时提交或推送。每次提交聚焦一项变更，标题使用 Gitmoji 表情加简短中文摘要。
