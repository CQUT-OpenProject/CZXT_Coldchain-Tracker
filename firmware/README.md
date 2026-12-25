# H3863 固件开发、烧录与调试

本目录包含 BearPi-Pico H3863（OpenHarmony 轻量系统 LiteOS）的设备端源码、LittleFS 存储适配与 Docker 交叉编译脚本。

## 硬件接线与采集规则

默认引脚配置位于 `firmware/src/board/board_inputs.c`，如需修改可复制 `firmware/config/board.example.h` 为 `firmware/config/board.local.h` 覆盖：

- **DHT11（温度）**：DATA 接 `GPIO12`（需与开发板共地、3.3 V 上拉，禁止接 5 V）。按器件手册最小 2 s 读取间隔，固件每秒产生一个时隙，仅在 3 s 网格尝试读取；非测温时隙标为 `not_due`，读取失败标为 `failed`，不沿用旧值伪造读数。
- **槽型光耦（门磁）**：OUT 接 `GPIO11`，默认低电平表示开门（`open_level=0`）。采集任务每 20 ms 轮询一次，经 30 ms 软件去抖后更新门状态。
- 启动串口应输出 `sensor_gpio=ready dht11=12 opto=11 open_level=0`。

## 本机无板测试

无需开发板或串口，只需 C11 编译器、CMake 3.24+ 和 Vite+，即可在电脑上运行完整主机端测试：

```sh
vp run test:firmware
python3 tests/firmware/provision_test.py
```

测试内容包括：

- **时序与状态机（`acquisition`）**：模拟 24 小时（86,400 秒）连续采集、30 s 完整周期含测温失败与告警跃迁、以及在 8 × 4 KiB LittleFS RAM 盘上的写入、写满通知与恢复校验。
- **Flash 核验与掉电恢复（`flash_probe`）**：覆盖 5 分区错配拦截、只读挂载防写、4 槽持久化轮转、20 次写入途中模拟断电切割、A/B 双区批次切换与整卷墓碑回收。
- **协议编解码（`wifi_frame`、`cloud_packet`、`verify.ts`）**：校验 `CCW1`/`CCP1` 帧解析、NTP 校时、MQTT 封包与 `docs/api/schema.json` 契约一致性。

> 首次配置 CMake 会从 GitHub 下载 LittleFS v2.11.3 并校验 SHA-256。如需离线使用本地源码，可先执行：
> `cmake -S tests/firmware -B build/host -DFETCHCONTENT_SOURCE_DIR_LITTLEFS=/path/to/littlefs`

## 交叉编译与烧录

编译环境由 Docker（`linux/amd64`）提供，自动缓存 BearPi-Pico H3863 固定版本 SDK（提交 `08d2880956249642cc90d7eae9b80ed721646967`）到 `build/ws63/`，无需在宿主机安装 RISC-V 工具链。

### 常用命令

| 命令 | 作用 | 是否需要串口 |
| --- | --- | --- |
| `vp run build:firmware` | 交叉编译并导出固件产物到 `build/ws63/output-*` | 否 |
| `vp run plan:firmware` | 编译并生成烧录地址预览 `plan.json` | 否 |
| `vp run probe:firmware` | 测试芯片 ROM 串口握手 | 是 |
| `vp run flash:firmware` | 编译、校验分区保护范围并烧录应用镜像 | 是 |

固件固定启用 Wi-Fi、MQTT 和持久化日志。运行 `vp run build:firmware` 构建。

### 烧录步骤与地址保护

1. macOS（OrbStack）先通过 `orbctl usb list` 找到 CH340 设备并用 `orbctl usb attach <ID>` 透传进 Linux，再设置 `export WS63_PORT=/dev/ttyUSB0`；原生 Linux 直接指定对应串口即可。
2. 关闭占用串口的监视器，运行 `vp run probe:firmware` 或 `vp run flash:firmware`，看到等待复位提示后短按开发板 `RST`。默认波特率 `1000000`，若不稳定可设 `WS63_BAUD=115200`。
3. 烧录脚本只刷写应用分区 `ws63-liteos-app-sign.bin`，并将可擦写范围严格限制在映射地址 `[0x230000, 0x470000)`，保护引导区、FOTA、用户保留区与 NV 不被误擦。

## Flash 分区与持久化存储

板端固件只链接 LittleFS 核心源码，**不启用** SDK 适配层（该适配层会在挂载失败时自动调用 `lfs_format`）。每次启动先由 `flash_probe` 只读核对 5 个分区表项，全部匹配才允许访问用户保留区 `0x30`：

| 分区 | 相对偏移 | 长度 | 用途 |
| --- | --- | --- | --- |
| 应用 `0x20` | `0x30000` | `0x240000` | 应用程序镜像 |
| FOTA `0x21` | `0x270000` | `0x183000` | 升级预留（严禁占用） |
| 用户保留区 `0x30` | `0x3F3000` | `0x8000` | LittleFS 日志专用（8 × 4 KiB） |
| 崩溃记录 `0x11` | `0x3FB000` | `0x1000` | 系统崩溃转储 |
| NV `0x10` | `0x3FC000` | `0x4000` | Wi-Fi/云端持久化凭据（键 `0x5cc2`） |

### 用户区 8 块空间分配与工作模式

- 固件仅挂载已有 LittleFS 并校验 `bench.ndjson` 的行数与 CRC。空白或损坏的分区无法写日志，固件不会格式化。没有设备凭据时，Journal 等待配网，采样队列最多保留 60 条，队满后新样本会被丢弃。
- **持久化与整卷确认**
  - 8 块中 2 块存根目录元数据、1 块保留 `bench.ndjson`、4 块作为待确认槽位（`pending0~3`，覆盖约 120 s）、1 块作为 LittleFS 写时复制（CoW）空闲切换块。
  - 8 块布局无法再容纳一对根目录块，故设置 `block_cycles = -1` 禁止根目录扩展。代价是根元数据块的磨损集中。已扩展的旧文件系统不会自动缩回，升级前需核对可用空间。
  - **写入性能优化（目标为单次写入 ≤ 20 ms）**：
    - **写穿透块高速缓存（Write-Through Buffer Cache）**：静态 32 KiB 镜像覆盖 `0x30` 全部 8 块，所有编程与擦除 100% 同步落盘真实 SPI NOR Flash，仅读路径命中 RAM 镜像以消除 LittleFS 16 B 读风暴；提交前绕过缓存直读临时卷并逐字节比对。回收前清空块镜像有效位和 LittleFS 读缓存，重新从物理 Flash 读卷。
    - **擦写分离（`volume_maintain()`）**：在日志任务启动、提交或回收后调用 `lfs_fs_gc()`（根元数据超过 2048 B 时提前后台预压缩）与 `lfs_fs_traverse()` 预擦除未引用空闲块，完成后再处理下一条排队样本。维护耗时独立于写入耗时。
    - **原子替换与静态缓冲**：写入 `seal.tmp`，校验成功后用 `lfs_rename` 原子替换 `pending{slot}`。重启时清理未提交的临时文件。LittleFS 读写缓冲、60 项采样队列及 8 项事件队列静态分配，采样使用计数信号量通知 Journal。
    - **优先级分层与事件唤醒**：按 `Coldchain(16) > Journal(18) > Cloud(20) > ColdWifi(22)` 分层（均低于 Wi-Fi/lwIP 系统任务），`Journal` 阻塞等待队列唤醒，DHT11 启动时先休眠 10 ms，剩余拉低时间用微秒延时补足。
  - 每 10 s 原子更新一次快照，每 30 s 封存一卷并交由网络任务发送，串口输出 `journal=checkpoint/sealed ... write_ms=... write_us=... erases=... progs=... reads=...` 遥测；重启前未满 30 s 的快照自动作为短卷补传。
  - 仅在收到云端匹配的 `CC1-<SHA-256>` 回执并逐字节比对磁盘卷一致后，经墓碑文件 `confirmed` 原子回收槽位；4 槽全满时暂停写盘并上报 `storage_full`，至少释放 2 槽或排空队列后再恢复 `STORE_OK`。
  - 运输批次状态（版本号、操作号、生效时间、批次名）交替保存在根目录 A/B 双区属性（编号 10/11），掉电后取校验通过且版本号更高的一区。

## Wi-Fi 与 IoTDA 配网

1. 复制 `firmware/config/.env.example` 为 `firmware/config/.env` 并执行 `chmod 600 firmware/config/.env`，按 `KEY=VALUE` 格式填写热点和 IoTDA 参数（不加引号）。
2. 关闭其他串口工具。以下命令在取得 DHCP 后将热点和云端凭据写入 NV，重启后自动联网。

```sh
WS63_PORT=/dev/cu.usbserial-3110 vp run wifi:firmware
```

- 设备上电预留 4 s 串口配网窗口；无人操作时自动读取 NV 凭据联网，依次尝试阿里云/腾讯云/国内公共 NTP 校时，按 UTC 小时派生 MQTT 密码并启用 TLS 证书时间与主机名校验。
- 已配网设备升级后，使用同版本脚本重新执行一次持久化配网。待脚本输出 `profile_saved` 后重启，核对串口出现 `profile=restored` 并成功联网。新凭据写入 NV 键 `0x5cc2`，重配过程保留 LittleFS 日志。
- 串口传输本身未加密，且 NV 加密默认关闭，请仅在可信物理连接下操作，勿泄露 `.env` 文件或 Flash 转储。

## 串口日志与台架校验

连接串口 `115200 8N1` 保存连续日志后，可用 `tests/firmware/bench.py` 自动核验采样时序：

```sh
python3 tests/firmware/bench.py build/bench.log            # 核对连续 30 s 时隙序号与 3 s 测温网格
```
