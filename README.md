# Coldchain Tracker

医药冷链运输温控追溯系统：使用 BearPi-Pico H3863 采集温度、门磁（光耦）与模拟位置，经华为云 IoTDA 转发至 Cloudflare Workers（Hono + D1），由同域 Web 页面与 Android WebView 共同展示批次曲线、告警与存储状态。

## 架构概览

```mermaid
flowchart LR
    device["BearPi-Pico H3863 (LiteOS + LittleFS)"]
    iotda["华为云 IoTDA"]
    worker["Cloudflare Workers (Hono)"]
    d1[("Cloudflare D1")]
    client["Web (React) / Android WebView"]

    device -->|"MQTT/TLS 8883 上报"| iotda
    iotda -->|"HTTPS /iotda/messages"| worker
    worker -->|"幂等写入 / 查询"| d1
    worker -->|"签名消息下发 (CC1 摘要)"| iotda
    iotda -->|"MQTT 整卷确认"| device
    client -->|"HTTPS /api/v1/..."| worker
```

- **采样与存储**：每秒调度时隙，DHT11 每 3 秒测温，光耦去抖记录门状态；无效读数显式标记，不覆盖历史有效值。板端仅使用用户预留分区 `0x30`（32 KiB），保留升级区 `0x21`，挂载失败不自动格式化。
- **幂等入库与确认回收**：Worker 验签回调并幂等写入 D1；整卷确认经 IoTDA 下行返回 `CC1-<SHA-256>` 摘要。设备仅在核对并持久化确认后回收对应日志卷，MQTT PUBACK 与 HTTP 200 均不足以触发回收。

## 目录结构

| 目录        | 说明                                                                             |
| ----------- | -------------------------------------------------------------------------------- |
| `firmware/` | BearPi-Pico H3863 固件源码、板级输入、LittleFS 日志卷、Docker 交叉编译与烧录工具 |
| `iotda/`    | 华为云 IoTDA 上行回调鉴权、消息下发与本机链路诊断说明                            |
| `worker/`   | Cloudflare Workers（Hono）API、IoTDA 回调验签、D1 迁移与整卷确认逻辑             |
| `web/`      | 响应式监控页面源码（与 Android WebView 共用）                                    |
| `android/`  | Kotlin 原生 WebView 工程（仅加载受信任的 HTTPS 页面）                            |
| `docs/api/` | v1 接口契约、`schema.json`、`examples.json` 与整卷确认协议                       |
| `tests/`    | API 契约、Worker/D1 与固件主机端单元测试                                         |

## 本地开发与验证

项目统一使用 [Vite+](https://viteplus.dev/)（`vp`）管理 Node.js、pnpm 与脚本任务。

```sh
vp install               # 安装依赖并生成 Worker 类型
vp check                 # 格式、Lint 与类型检查
vp test                  # 运行契约、Worker/D1 与前端测试
vp run build             # 构建前端与 Worker dry-run 产物
vp run dev               # 构建前端并启动本地 Wrangler + D1
```

固件与 Android：

```sh
vp run test:firmware     # 运行固件主机端 CMake/CTest 与报文校验（无需开发板）
vp run build:firmware    # 使用 Docker 交叉编译 H3863 固件
cd android && ./gradlew :app:assembleDebug
```

## 文档

- [API 与整卷确认协议](docs/api/README.md)
- [固件构建、烧录与调试](firmware/README.md)
- [IoTDA 接入与下行管理](iotda/README.md)

## 安全说明

仓库不包含真实 Wi-Fi 密码、设备密钥、推送令牌、云端管理凭据、部署域名或设备标识：

- 线上管理密钥通过 Cloudflare Worker Secrets 配置，本地开发使用被 `.gitignore` 忽略的 `.dev.vars` 与 `firmware/config/.env`；
- 线上部署配置放在本地 `wrangler.local.jsonc`（`vp run build:web && vp exec wrangler deploy -c wrangler.local.jsonc`），前端目标设备放在 `web/.env.local`（`VITE_DEVICE_ID=...`）；
- Android 联调通过 `-PwebUrl=https://...` 或被忽略的 `android/gradle.properties` 注入地址；
- 链路诊断脚本通过环境变量 `COLDCHAIN_API_BASE` 指定 `https://<your-domain>/api/v1/devices/`。
