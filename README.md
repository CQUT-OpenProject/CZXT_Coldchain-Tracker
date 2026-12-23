# Coldchain Tracker

《操作系统课程设计》**课题二：医药冷链运输温控追溯终端**。

系统使用 BearPi-Pico H3863 开发板采集箱内温度（DHT11）与门磁状态（光耦），通过 Wi-Fi + MQTT/TLS 上报至华为云 IoTDA，再转发到 Cloudflare Workers（Hono + D1）持久化存储，最终由 Web 页面和 Android WebView 展示温度曲线、告警事件、存储状态及运输批次。

## 课题要求与实现对应

本仓库围绕任务书课题二列出的四类操作系统工程问题展开设计与优化：

| 工程问题                               | 对应操作系统知识点               | 本项目实现方式                                                                                                                                                                                                        |
| -------------------------------------- | -------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 多周期任务相位重叠、采样出现缺口       | 处理机调度、周期任务与抖动控制   | 采集任务以单调时钟 `uapi_systick_get_ms` 为统一时基，按 1 s 时隙采样、3 s 网格测温；落盘（`Journal`）、上报（`Cloud`）、联网（`ColdWifi`）拆为独立任务，通过消息队列异步解耦，不阻塞采样                              |
| 日志只追加不轮转，写满后静默丢数据     | 文件空间管理、分卷轮转与回收策略 | 仅使用用户保留区 `0x30`（32 KiB，8 个 4 KiB 块），其中 4 块用于日志卷槽位；诊断模式支持 4 批环形覆盖，正式模式需收到云端 `CC1-<SHA-256>` 整卷入库回执后才回收槽位，写满时主动上报 `storage_full` 事件并在前端告警提示 |
| 文件写入未同步落盘，掉电后损坏或不一致 | 缓冲落盘、文件一致性与原子更新   | 写入采用“临时文件 + CRC32 + `lfs_rename` 原子替换 + 回读校验”；运输批次状态采用 A/B 双区交替存储（带单调版本号与校验），重启选取校验通过且版本较新的一区；挂载失败绝不自动格式化                                      |
| 拼接固定缓冲缺少边界检查导致越界       | 内存管理、静态分配与边界检测     | 跨任务共享缓冲、报文缓冲与队列全部静态分配，禁用运行时动态申请；JSON 序列化统一经 `snprintf` 校验长度防截断越界，关键结构容量在编译期用 `_Static_assert` 核验                                                         |

### 强制故障模拟与验收指标

按照任务书要求，课题二需完成以下四类故障的复现对比，并达到对应验收参考指标：

- **强制故障模拟场景**：
  1. 写日志过程中反复断电（20 次），观察文件损坏、截断与可恢复条数；
  2. 将采样任务改为高优先级死循环，观察上报周期被拉长、云端曲线断点与时间戳抖动；
  3. 持续写入直至存储空间耗尽，观察未处理写满错误导致的静默丢数据与移动端无提示现象；
  4. 去掉温度拼接字符串的固定缓冲边界检查并连续运行，观察越界后的数据错乱或任务异常。
- **优化验收参考指标**：
  - 连续 24 h 温度曲线无断点，采样点缺失率 ≤ 0.1%；
  - 上报周期抖动不超过标称周期（30 s）的 ±10%；
  - 强制断电 20 次，文件系统均可正常挂载，且最近一条已提交完成的记录不丢失；
  - 单次日志写入耗时 ≤ 20 ms；
  - 存储写满时能正确处理轮转/暂停并在页面与手机端给出提示。

## 系统架构

```mermaid
flowchart LR
    device["BearPi-Pico H3863<br/>(LiteOS + LittleFS)"]
    iotda["华为云 IoTDA"]
    worker["Cloudflare Workers<br/>(Hono)"]
    d1[("Cloudflare D1")]
    client["Web (React) /<br/>Android WebView"]

    device -->|"MQTT/TLS 8883 上报"| iotda
    iotda -->|"HTTPS /iotda/messages"| worker
    worker -->|"幂等入库 / 窗口查询"| d1
    worker -->|"下行 B1 切批 / CC1 回执"| iotda
    iotda -->|"MQTT 下行消息"| device
    client -->|"HTTPS /api/v1/..."| worker
```

- **采样与本地落盘**：每秒生成一条时隙记录，DHT11 按传感器规格每 3 s 尝试读取一次，光耦每 20 ms 轮询并做 30 ms 软件去抖。未到测温时间（`not_due`）和读取失败（`failed`）如实标记，不用旧值或插值填充。每 10 s 写一次原子快照，每 30 s 封存一卷上报。
- **云端入库与确认回收**：Worker 验签 IoTDA 回调，按 30 s 样本包幂等写入 D1；入库事务提交后再经 IoTDA 下发 `CC1-<SHA-256>` 回执。设备核对回执并完成持久化确认后才回收本地槽位，MQTT `PUBACK` 或 HTTP 200 都不会触发删盘。
- **在线批次与监控看板**：设备每 10 s 上报在线与存储可写状态，看板与 Android 端共用同一套响应式页面，支持按批次查看曲线、告警、近期采样，以及在设备在线且存储可写时切换或结束运输批次。

## 目录结构

| 目录        | 说明                                                                       |
| ----------- | -------------------------------------------------------------------------- |
| `firmware/` | H3863 固件源码、板级 GPIO 驱动、LittleFS 存储卷、Docker 交叉编译与烧录工具 |
| `iotda/`    | 华为云 IoTDA 规则配置、上下行消息鉴权与链路诊断说明                        |
| `worker/`   | Cloudflare Workers（Hono）查询 API、IoTDA 回调验签、D1 初始化与整卷确认    |
| `web/`      | React + Ant Design 监控看板源码（与 Android WebView 共用）                 |
| `android/`  | Kotlin 原生 WebView 壳工程（仅加载受信任的 HTTPS 同源页面）                |
| `docs/api/` | v1 接口说明、`schema.json`、`examples.json` 与整卷确认协议                 |
| `tests/`    | API 契约、Worker/D1 事务、前端状态及固件主机端单元测试                     |

## 本地开发与验证

仓库统一通过 [Vite+](https://viteplus.dev/)（`vp`）管理 Node.js、依赖与脚本。

```sh
# 1. 安装依赖、代码检查与单元测试（契约 / Worker / D1 / 前端）
vp install
vp check
vp test
vp run typecheck
vp run build

# 2. 初始化本地 D1 并启动开发服务器（默认监听 127.0.0.1:5173）
vp exec wrangler d1 execute DB --local --file worker/schema.sql
vp exec wrangler d1 execute DB --local --command "INSERT INTO devices(device_id) VALUES ('demo-01')"
VITE_DEVICE_ID=demo-01 vp run dev
```

固件主机端测试、交叉编译与 Android 构建命令：

```sh
# 固件主机端单元测试（无需开发板，需本机 CMake 3.24+ 与 C11 编译器）
vp run test:firmware
python3 tests/firmware/provision_test.py

# 使用 Docker 交叉编译 H3863 持久化固件
COLDCHAIN_MQTT=1 COLDCHAIN_DURABLE=1 vp run build:firmware

# Android 端构建与单元测试（需 JDK 25 与 Android SDK 37）
cd android && ./gradlew :app:assembleDebug :app:lintDebug :app:testDebugUnitTest
```

## 详细文档

- [固件构建、烧录与板端调试](firmware/README.md)
- [接口契约与整卷确认协议](docs/api/README.md)
- [华为云 IoTDA 接入与下行管理](iotda/README.md)

## 配置与安全说明

仓库内不包含真实 Wi-Fi 密码、设备密钥、云端凭据或线上域名：

- 本地调试凭据放在被 `.gitignore` 忽略的 `.dev.vars` 与 `firmware/config/.env`（后者需设置 `chmod 600`）；
- 线上部署配置使用本地 `wrangler.local.jsonc` 和 Worker Secrets，前端目标设备通过 `web/.env.local` 中的 `VITE_DEVICE_ID` 指定；
- Android 联调通过 `-PwebUrl=https://...` 或 `android/gradle.properties` 传入目标页面地址。
