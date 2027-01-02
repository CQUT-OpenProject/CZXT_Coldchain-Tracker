# Coldchain Tracker

《操作系统课程设计》**课题二：医药冷链运输温控追溯终端**。

BearPi-Pico H3863 采集箱内温度（DHT11）与门磁状态（光耦），经 Wi-Fi + MQTT/TLS 上报至华为云 IoTDA，再由 Cloudflare Workers（Hono + D1）幂等入库。Web 与 Android WebView 共用同一看板，展示温度曲线、告警、存储状态与运输批次。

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

- **采样与落盘**：每秒生成一条时隙记录；DHT11 每 3 s 读取一次，光耦每 20 ms 轮询并去抖 30 ms。未到周期（`not_due`）和读取失败（`failed`）如实标记，不填旧值或插值。每 10 s 写原子快照，每 30 s 封存一卷。
- **确认与回收**：Worker 验签并幂等写入 D1 后，下发整卷入库回执 `CC1-<SHA-256>`。设备校验并持久化该回执后才回收本地槽位；MQTT `PUBACK` 或 HTTP 200 不会触发删盘。
- **在线状态与批次**：设备每 10 s 上报在线与存储可写状态。看板与 Android 端共用响应式页面，支持按批次查看曲线与告警，并在设备在线且可写时下发切批命令 `B1`。

## 目录结构

| 目录                     | 说明                                                               |
| ------------------------ | ------------------------------------------------------------------ |
| [`firmware/`](firmware/) | H3863 固件、GPIO 驱动、LittleFS 存储卷、Docker 交叉编译与烧录工具  |
| [`iotda/`](iotda/)       | 华为云 IoTDA 规则配置、上下行鉴权与链路诊断说明                    |
| [`worker/`](worker/)     | Cloudflare Workers（Hono）API、IoTDA 回调验签、D1 表结构与整卷确认 |
| [`web/`](web/)           | React + Ant Design 监控看板（与 Android WebView 共用）             |
| [`android/`](android/)   | Kotlin WebView 壳工程（仅加载受信任的 HTTPS 同源页面）             |
| [`docs/api/`](docs/api/) | v1 接口说明、`schema.json`、`examples.json` 与整卷确认协议         |
| [`tests/`](tests/)       | API 契约、Worker/D1 事务、前端状态及固件主机端单元测试             |

## 本地开发与验证

仓库统一使用 [Vite+](https://viteplus.dev/)（`vp`）管理 Node.js、依赖与脚本。

### 检查与测试

```sh
vp install
vp check
vp test
vp run typecheck
vp run build
```

### 启动本地看板与 D1

```sh
vp exec wrangler d1 execute DB --local --file worker/schema.sql
vp exec wrangler d1 execute DB --local --command "INSERT INTO devices(device_id) VALUES ('demo-01')"
VITE_DEVICE_ID=demo-01 vp run dev
```

启动后访问 <http://127.0.0.1:5173>。

### 测试与编译固件

主机端测试无需开发板，需本机 CMake 3.24+ 与 C11 编译器；交叉编译需启动 Docker。

```sh
# 主机端单元测试
vp run test:firmware
python3 tests/firmware/provision_test.py

# 交叉编译 H3863 持久化固件（启用 MQTT 上报与 LittleFS 持久化）
vp run build:firmware
```

### 构建 Android 端

需要 JDK 25 与 Android SDK 37：

```sh
cd android && ./gradlew :app:assembleDebug :app:lintDebug :app:testDebugUnitTest
```

## 课题要求与验收指标

### 操作系统工程问题与实现

| 工程问题                       | 对应知识点                   | 本项目实现                                                                                                                                                                                   |
| ------------------------------ | ---------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 多周期任务重叠、采样缺口       | 处理机调度与抖动控制         | 以 `uapi_systick_get_ms` 为统一时基，1 s 时隙采样、3 s 测温；按 `Coldchain > Journal > Cloud > ColdWifi` 分层调度，事件驱动阻塞唤醒，DHT11 启动时先休眠 10 ms，再补足 18 ms 拉低时间         |
| 日志只追加不轮转、静默丢数据   | 文件空间管理与回收           | 仅用保留区 `0x30`（32 KiB，8 个 4 KiB 块），其中 4 块做日志卷槽位；收到 `CC1-<SHA-256>` 后回收，写满上报 `storage_full` 并前端告警                                                           |
| 写入未同步、掉电损坏与写盘超时 | 缓冲落盘、擦写分离与原子更新 | 32 KiB 块缓存减少小块读取，日志任务在每次提交和回收后预擦除。临时卷经物理回读校验后原子替换旧卷，回收前重新读取 Flash；批次状态用 A/B 双区与单调版本号，挂载失败绝不自动格式化               |
| 固定缓冲缺少边界检查           | 内存管理与静态分配           | 日志卷、MQTT 报文和 LittleFS 缓冲静态分配，采样和告警使用静态环形队列，采样入队后通过计数信号量唤醒日志任务；JSON 序列化统一经 `snprintf` 校验长度，关键容量用 `_Static_assert` 在编译期核验 |

### 故障模拟场景

1. **写日志时反复断电（20 次）**：对比文件损坏、截断与可恢复条数。
2. **采样任务高优先级死循环**：观察上报周期拉长、曲线断点与时间戳抖动。
3. **持续写入耗尽存储**：复现未处理写满错误时的静默丢数据与无提示现象。
4. **移除字符串拼接边界检查**：观察缓冲越界导致的数据错乱或任务异常。

### 验收参考指标

- 连续 24 h 温度曲线无断点，采样点缺失率 ≤ 0.1%
- 上报周期抖动不超过标称周期（30 s）的 ±10%
- 强制断电 20 次后文件系统均正常挂载，最近一条已提交记录不丢失
- 单次日志写入耗时 ≤ 20 ms
- 存储写满时正确轮转或暂停，并在页面与手机端提示

## 详细文档

- [固件构建、烧录与板端调试](firmware/README.md)
- [接口契约与整卷确认协议](docs/api/README.md)
- [华为云 IoTDA 接入与下行管理](iotda/README.md)

## 配置与安全说明

仓库不包含真实 Wi-Fi 密码、设备密钥、云端凭据或线上域名：

- **本地调试**：凭据放在被 `.gitignore` 忽略的 `.dev.vars` 和 `firmware/config/.env`（后者设置 `chmod 600`）。
- **线上部署**：使用本地 `wrangler.local.jsonc` 和 Worker Secrets；前端目标设备通过 `web/.env.local` 中的 `VITE_DEVICE_ID` 指定。
- **Android 联调**：通过 `-PwebUrl=https://...` 或 `android/gradle.properties` 传入目标页面地址。
