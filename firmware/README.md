# H3863 采集、存储与联网调试

## 在电脑上复现

需要 C11 编译器、CMake 3.24+ 和 Vite+。在仓库根目录运行：

```sh
vp install
vp run test:firmware
vp check
vp test
```

首次配置从 GitHub 下载 LittleFS v2.11.3 并校验 SHA-256。离线使用本地同版本源码时，先运行 `cmake -S tests/firmware -B build/host -DFETCHCONTENT_SOURCE_DIR_LITTLEFS=/absolute/path/to/littlefs`。测试只访问 RAM 块设备和本地文件，无需 SDK、串口或云凭据。

测试使用合成的 DHT11 帧和光耦电平，输入仅存在于 `tests/firmware/`。30 个逐秒样本按模拟单调时间推进，覆盖 30 秒，包含 10 次测温尝试、一次读取失败和 4 次温度状态变化。非空时间窗口向 RAM 上的 LittleFS 写入并同步。另写临时文件直至空间耗尽，验证写满通知、恢复通知以及原日志重新挂载后的内容。该过程不模拟物理掉电。

- `build/host/records.ndjson` 前 6 条是即时事件，后 34 条为读回的采样和温度事件。即时与周期上报中的同一事件应完全一致。
- `build/host/fragments.ndjson` 每行是一个 JSON 数组。测试使用 1024 字节缓冲区，含字符串结尾。按行展开后必须与读回的 34 条记录一致。缓冲区大小是测试参数，接入 IoTDA 后还需扣除协议封装长度。
- 用 `ctest --test-dir build/host -V` 查看日志字节数。写满测试预期出现一次 LittleFS 空间不足提示。8 × 4096 字节仅是测试几何参数，JSON 行格式用于验证记录完整性。正式分卷前须用实际标识长度和存储格式重新测量容量。

## 固件调用约定

1. 在传感器就绪后调用 `tracker_init`。温度配置单位为 0.1 ℃，单调时钟和 UTC 单位为毫秒，未校时传入 -1。每次重启换 bootId，分卷时换 volumeId。旧窗口编码完成前保留对应的配置和标识字符串。
2. 同一任务管理 Tracker。以短于去抖时间的间隔调用 `tracker_opto`，读失败传 -1。持续调用 `tracker_tick`，每个 1 秒时隙生成一条样本；仅到 3 秒测温网格时调用 ReadFrame 读取 5 字节，超时返回 false。`seq` 表示启动后的秒数，正常相邻序号相差 1；未到测温时间标为 `TEMP_NOT_DUE`，跳过的时隙保留缺口，延迟时不背靠背补采。
3. 每条样本返回时向状态任务传递快照。仅当 latest.reading 或 last_valid.reading 为 TEMP_VALID 时使用相应温度。首次采样之前无快照。事件由 has_event 指示，立即交给发送队列，不等待批量写入。
4. 日志与发送任务各持有一个清零的 Window，周期分别固定为 10 和 30 秒。按时隙所属窗口追加。边界先处理旧窗口，再放入新时隙。即便缺样，定时检查 window_due 也能结算非空窗口。参数 elapsed_ms 从 tracker_init 的 origin_ms 算起。确认下游接管后才清零 count，不能覆盖积压数据。
5. `log_window` 仅写入已经打开的文件。写入或同步失败保留现场，暂停追加，检查尾部后再决定恢复方式。存储任务把结果送回采集任务，空间耗尽传 STORE_FULL，其他错误传 STORE_ERROR，确认恢复后传 STORE_OK。tracker_storage 返回的事件直接交给发送队列。
6. `window_fragment` 在完整样本及其关联事件之间分片。游标从 0 开始，成功时推进。仍有记录却返回 0 表示容量不足。发送失败保留旧游标和原窗口。内存窗口不提供断电持久性，发送完成也不授权删除日志。

## 交叉编译

macOS 和 Windows 安装 Git、Vite+ 及支持 Linux 容器的 Docker 环境。ARM 架构的 macOS 主机需要启用 linux/amd64 模拟。启动 Docker 后在仓库根目录运行：

```sh
vp run build:firmware
```

首次构建从 Gitee 拉取 BearPi-Pico H3863 SDK 的固定提交 `08d2880956249642cc90d7eae9b80ed721646967`，在 `build/ws63/` 缓存源码归档。Docker 镜像提供 Linux x86-64 构建环境，使用 SDK 随附的 RISC-V GCC。无需在宿主机配置 Python、CMake 或交叉编译器。

普通构建和离线预览在无网络、无 USB 映射的临时容器中解包 SDK，关闭默认 LED 示例，把固件源码复制到 `application/samples/custom`。成功后终端打印本次独立的输出目录，避免误用旧产物。清理 `build/ws63/` 会同时清除缓存和历次产物。

| 产物 | 用途 |
| --- | --- |
| `ws63-liteos-app_all.fwpkg` | SDK 打包的整包固件，烧录前核对目标板和分区范围 |
| `ws63-liteos-app.elf`、`ws63-liteos-app.map` | 检查架构、符号和链接布局 |
| `SHA256SUMS` | 在编译机和烧录机之间传递产物时核对文件 |

## 在同一容器内编译和烧录

预览、探测和烧录任务构建工作镜像时，从 [CZXT_ws63flash Releases](https://github.com/CQUT-OpenProject/CZXT_ws63flash/releases) 下载固定版本 `v0.4.1` 的 `ws63flash-linux-amd64` 和 `SHA256SUMS`。安装前要求清单中只有一条对应摘要，校验 SHA-256 后再检查程序版本。下载或检查失败会停止构建。镜像构建完成后，容器运行时无需联网。普通 `vp run build:firmware` 仅使用 SDK 镜像。

升级时先确认目标 Release 已发布，再更新 [安装脚本](toolchain/install-ws63flash.py) 的 `TAG`，执行 `vp run plan:firmware` 检查新版本。

| 根目录任务 | 行为 | 串口 |
| --- | --- | --- |
| `vp run build:firmware` | 编译和导出固件 | 无 |
| `vp run plan:firmware` | 编译并生成应用烧录预览 `plan.json` | 无 |
| `vp run probe:firmware` | 仅测试 ROM 握手 | 必需 |
| `vp run flash:firmware` | 在同一容器内编译、检查并烧录本次应用镜像 | 必需 |

在 macOS 上先用 `orbctl usb list` 查出 CH340 的 ID，再执行 `orbctl usb attach <ID>`。将 `WS63_PORT` 设为 Linux 侧实际的 ttyUSB 或 ttyACM 设备，容器内统一使用 `/dev/ttyUSB0`。原生 Linux 直接指定设备。关闭占用串口的监视器，看到等待复位的提示后按开发板 RST。

```sh
vp run plan:firmware
export WS63_PORT=/dev/ttyUSB0
vp run probe:firmware
```

烧录任务默认使用 1000000 波特率，与原厂 BurnTool 的 WS63 配置一致。若串口适配器或目标板不稳定，可先设置 `WS63_BAUD=115200` 再运行 `vp run flash:firmware`。

核对目标板已有兼容的启动固件和分区布局、备份与恢复方式后，再单独执行 `vp run flash:firmware`。完成后用 `orbctl usb detach <ID>` 将设备归还 macOS。查看烧录参数可运行 `docker run --rm --platform linux/amd64 --entrypoint ws63flash coldchain-ws63:local help flash`。

项目任务只选择 `ws63-liteos-app-sign.bin`。固定 SDK 的 `build/config/target_config/ws63/param_sector/param_sector.json` 使用相对地址，应用分区 0x20 的偏移为 0x30000，长度为 0x240000。加上 0x200000 映射基址后，仅允许写入和擦除 [0x230000, 0x470000)。保护范围包括启动区、FOTA、用户保留区和 NV。变更 SDK 或分区表时须重新核对。离线预览不能确认板上现有布局。首次安装及整包恢复不在项目任务范围内。

## 固件时序与串口检查

容器内编译命令为 `python3 build.py ws63-liteos-app -j6`。当前固件启动一个 LiteOS 采集任务，每 20 ms 检查单调时钟，每秒生成一条样本，按 3 秒网格尝试 DHT11 测温。使用串口 115200 8N1 观察启动和至少 35 秒的输出。正常情况下应看到以下内容。

- 启动后应看到 `sensor_gpio=ready dht11=12 opto=11`。如果出现 `task creation failed` 或 `sensor_gpio=init_error`，检查任务创建、引脚模式及板级连接。
- `seq` 从 0 按 1 递增，`elapsed_ms` 是从任务初始化起算的毫秒数（串口仅展示低 32 位）。到测温网格时正常显示 `temp=valid value10=...`，读取失败显示 `temp=failed`，其余时隙显示 `temp=not_due`。`value10` 的单位是 0.1 ℃。核对 `opto` 原始电平与去抖后的 `door` 状态。
- 每跨入下一个 30 秒窗口时出现上一窗口的 `period`、`slots` 和 `attempts` 统计。正常每个窗口包含 30 条逐秒样本和 10 次测温尝试；统计值只代表实际生成的样本和读取回调次数。缺失时隙与 `not_due` 不补造，任何无效温度都不触发温度告警。

保存至少 30 秒、从 30 秒整数倍序号开始的串口文本后，可运行 `python3 tests/firmware/bench.py build/bench.log`（按实际路径替换文件名）。脚本检查 30 条样本的逐秒序号、时序和测温状态，并报告相对计划起点的最大延迟。

主机单元测试使用合成传感器帧；真机固件使用 GPIO12 和 GPIO11。读取任务在 DHT11 测温时同步执行约 18 ms 启动信号与单总线读取，温度解码失败会保留为无效读数。光耦 `open_level` 极性需按实际模块接线与现场观测确认。

## 只读核验 Flash

任务在采样计时开始前调用一次 `flash_probe`。通过 SDK 读取板上分区表，逐项比较下列相对偏移和长度（字节）。启动时打印实际值，每个 30 秒周期结束后重复打印首次检查的结果。

| 分区 | 偏移 | 长度 |
| --- | --- | --- |
| 应用 0x20 | 0x30000 | 0x240000 |
| FOTA 0x21 | 0x270000 | 0x183000 |
| 用户保留区 0x30 | 0x3F3000 | 0x8000 |
| 崩溃记录 0x11 | 0x3FB000 | 0x1000 |
| NV 0x10 | 0x3FC000 | 0x4000 |

查询失败或分区类型异常返回 `partition_error`，地址或大小不同返回 `layout_mismatch`。这两种情况下不读用户区。五项都匹配才以 256 字节为单位读取用户区。发现非 0xFF 字节即返回 `nonblank`，读取失败返回 `read_error` 并输出相对偏移和错误码。全部 32 KiB 均为 0xFF 才返回 `blank`。探测函数不修改分区。主机测试使用模拟分区和读取函数覆盖上述分支。

## LittleFS 单批读写与复位检查

普通固件只读。空白区保持原状，非空区只尝试挂载并核验 `bench.ndjson`。固件链接固定 SDK 里的 LittleFS 核心，直接使用同步 SFC 接口，读写均限制在 8 个 4096 字节块内。主机测试覆盖非空拒写、挂载失败、写入故障、重新挂载和数据损坏。

仅在确认允许初始化空白用户区后，为单次命令设置 `COLDCHAIN_INIT_BLANK=1`。例如 `COLDCHAIN_INIT_BLANK=1 vp run build:firmware` 生成初始化镜像。使用容器烧录时需在 `vp run flash:firmware` 前设置相同变量，因为该任务会重新编译。初始化开关随镜像保留，勿将该镜像当作普通版本分发。

1. 开机检查五个分区和整个用户区。只有初始化镜像且首次结果为 `blank` 时才收集前 10 条样本，即序号 0 到 9。第 10 秒再次核验布局、空白状态和样本连续性，全部满足才格式化 0x30 并独占创建文件。不会在挂载失败后格式化。
2. 将预期校验值作为 LittleFS 文件属性随 10 行记录一起同步。关闭文件并卸载后，以只读方式重挂，检查行数和校验值。等待 `storage=init rc=0` 并记录 bytes 和 crc。crc 是初值 0xFFFFFFFF 的 LittleFS CRC 累积值，未做最终异或。
3. 短按 RST。检查 `flash_probe=nonblank` 和 `storage=read rc=0`，两次的 bytes 和 crc 应相同。每 30 秒复述本次启动的检查结果。返回码非零时保留现场，排查分区、SFC 和 LittleFS 错误。

保存首次写入成功、复位启动及后续至少 30 秒的连续串口日志，运行 `python3 tests/firmware/bench.py build/bench.log --storage` 同时核对两次读回和重启后的采样时序。

这项诊断只写一批，后续时隙只在串口输出。

## 诊断采样循环日志

在已初始化的板上用 `COLDCHAIN_LOG_BATCHES=1` 启用，联网构建同时设置 `COLDCHAIN_MQTT=1`。默认构建仍只读。此模式会替换旧的诊断批次，包含未上传的诊断样本。需要长期留存的现场记录不能使用该模式。

- 独立任务每收集 10 条采样保存一个批次，即约 10 秒，最多保留最近 4 个完整批次。事件单独进入联网队列。原始 `bench.ndjson`、正式追溯卷和其他分区不参与轮转。
- 8 个块中 2 个用于元数据，1 个保存原始文件，4 个保存批次，1 个暂存下一批。先写入并同步 `bench-next.tmp`，核对 CRC 后以 LittleFS 重命名替换最旧批次。复位后重新扫描批次代号。未完成的临时文件在下一次写入前清理。
- 挂载、批次顺序或校验异常时停止写入，保留现场，不自动格式化。真正的空间不足仍会报告错误。正式追溯卷继续执行整卷入库确认规则。
- 采集至少 60 秒串口日志，用 `python3 tests/firmware/bench.py build/bench.log --rotate` 检查满四批后连续轮转。

## 串口配网

通过 `COLDCHAIN_WIFI=1 vp run build:firmware` 启用独立 Wi-Fi 任务。使用容器烧录时在 `vp run flash:firmware` 前设置同一变量。可与分批存储同时启用。Wi-Fi 模式接管 UART0 的接收回调，不再处理该串口的 AT 指令。普通构建保留原行为。

1. 在 macOS 或 Linux 上将 `firmware/config/.env.example` 复制为本机 `firmware/config/.env`，执行 `chmod 600 firmware/config/.env`。仅首次创建时复制，不覆盖已有配置。填写区分大小写的 `WIFI_SSID`（1–32 字节）和 `WIFI_PASSWORD`（8–63 字节）。每行按第一个等号分隔，不加引号。配网不需要 IoTDA 凭据。
2. 关闭其他串口工具，将设备交还宿主机。用 Python 3 和实际串口路径执行 `WS63_PORT=/dev/cu.usbserial-3110 vp run wifi:firmware`。串口为 115200 8N1。只连接可信设备，握手和 CRC 用于确认协议与检测误码，串口传输没有加密。
3. 收到 `ready` 后脚本才发送配置，板端按名称查找目标热点，输出信道、RSSI 和安全类型（2 为 WPA2-PSK，7 为 SAE，8 为 WPA2/WPA3 混合）。不尝试开放网络。取得 DHCP 租约后报告 `online`。
4. 断连后 Wi-Fi 任务独立重试，失败退避最长 16 秒，持续尝试。仅启用 Wi-Fi 或使用临时配网时，配置只在 RAM 中有效，重启后需再次配网。构建过程不读取本机配置。不要记录原始串口输入或分享本机配置。

主机配网脚本测试运行 `python3 tests/firmware/provision_test.py`。测试使用临时配置和本地套接字，不读取真实密码。

## 独立供电和热点重连

使用下面的 MQTT 固件，在可信串口上首次保存配置。将端口改为实际设备路径。

```sh
COLDCHAIN_MQTT=1 COLDCHAIN_PERSIST=1 WS63_PORT=/dev/ttyUSB0 vp run wifi:firmware
```

- 持久模式先通过 CCI2 传递 IoTDA 域名、设备 ID 和设备密钥（最多 64 字节），再用 CCW1 设置热点。取得 DHCP 租约后才写用户 NV 键 `0x5cc1` 并读回核对。脚本报告 `profile_saved` 和 `online` 表示已保存、Wi-Fi 可用。另查 MQTT 上线和 D1 最新采样确认云端链路。
- 固定 SDK 的 NV 加密默认关闭，CRC 只检查误码。串口与板载存储均包含可恢复的长期凭据。保护板卡、调试接口和本地配置，勿分享 Flash 转储。改刷应用镜像仍保留该配置。设备丢失或转交前应轮换热点密码和设备密钥。
- 上电后读取并校验保存的两帧，预留 4 秒串口配网窗口，无人操作则自动连接。更换热点时准备好新配置，在复位后立即重新执行持久配网命令。串口临时模式不会覆盖已保存配置。
- 冷启动需要 DNS、NTP（UDP 123）和 IoTDA MQTT/TLS（TCP 8883）。设备依次尝试三个授时服务，核对响应来源请求标识、模式、层级和时间范围。普通 NTP 未认证。校时成功后生成新的随机启动标识，按 UTC 小时派生 MQTT 密码。重连沿用同一启动标识和单调时钟，每次会话重新签名。TLS 验证证书及主机名。
- 断网时采样与循环日志继续。校时前的采样不进入云端队列，校时后队列容量仍有限，长时间离线可能丢样。

## IoTDA 真机诊断（临时配置）

在根目录执行以下命令。第一条只构建固件，签名应用镜像按前面的保护布局单独烧录。第三条在烧录完成且串口空闲后执行。

```sh
COLDCHAIN_MQTT=1 COLDCHAIN_LOG_BATCHES=1 vp run build:firmware
chmod 600 firmware/config/.env
COLDCHAIN_MQTT=1 WS63_PORT=/dev/cu.usbserial-3110 vp run wifi:firmware
```

- 云模式自动启用 Wi-Fi，禁止与空白分区初始化一起构建。上面的分批日志开关只适用于已验证的诊断文件系统，启用后按上文规则自动轮换诊断批次，联网状态不影响轮换。
- [IoTDA 配置](../iotda/README.md)使用北京四的 MQTT 设备接入域名、设备 ID 和设备密钥。先在 D1 登记设备。避免同时运行本机 MQTT 客户端。当前 API 公开，诊断数据包含实测温度和光耦状态。
- 配网前核实主机 UTC。脚本生成随机启动标识并按 UTC 小时派生 MQTT 密码，通过串口先发送 CCI1 配置，再进行 CCW1 配网。串口未加密，需要可信物理连接。设备长期密钥不下发，派生密码也不能公开。设备只在 RAM 保存本次配置。重启或跨小时重连被拒时，复位并重新配网。
- 板端以串口接收时间锚定单调时钟，使用系统时间校验证书有效期。TLS 连接校验主机名和 GlobalSign Root R3 信任链。固定 SDK 的 WS63 硬件适配层默认取消 ECDHE-RSA，MQTT 构建只在容器内移除这条禁用指令并开启证书时间检查，限定 P-256 与 AES-GCM，检查最终 ELF 中包含目标套件。根证书来自系统信任库，更新前核对[签发方证书](https://support.globalsign.com/ca-certificates/root-certificates/globalsign-root-certificates)及实际接入域名的证书链。
- MQTT 独立任务按 QoS 1 发布采样，每 30 秒或满 30 条一组。即时事件单独发送。校时前的存储事件保留空时间，可按启动标识在 D1 核对。未启用 `COLDCHAIN_DURABLE=1` 的诊断配置将本次启动标识同时用作临时卷标识，不对应 Flash 中的历史批次；60 条采样和 8 条事件的 RAM 队列满时报告丢弃，无持久化补传或整卷确认。
- 将配网完成后以 `Coldchain` 开头的串口状态行保存为 `mqtt.log`（至少连续 30 秒），使用 `python3 tests/firmware/bench.py 路径/mqtt.log` 核对时隙；云端入库情况通过 HTTPS 查询接口核对，PUBACK 不代表入库成功。

## 真实传感器 GPIO 接线与检查

已按实际接线使用 BearPi-Pico H3863 的 GPIO12 读取 DHT11 DATA、GPIO11 读取槽型光耦模块 OUT。驱动将两脚设为 GPIO 模式，DHT11 采用锁中断单总线时序读取，光耦输入每轮采样任务轮询并经 30 ms 去抖。启动日志会输出 `sensor_gpio=ready dht11=12 opto=11 open_level=0`。

门状态配置为低电平表示开门（`open_level=0`），已与实物光耦状态及网页显示核对一致。DHT11 模块需与开发板共地，DATA 上拉至 3.3 V；裸传感器应确认外接上拉，GPIO 输入不得承受 5 V。温度读数只接受校验和及现有 0–50 ℃解码规则均通过的数据。

DHT11 手册要求读取间隔大于 2 秒，因此当前固件保留完整的逐秒采集时隙，但只在 3 秒网格上尝试读取温度，其余时隙明确记录为 `not_due`。只有 `valid` 读数进入有效温度曲线和告警判断；`not_due` 与 `failed` 都不保存旧值冒充新采集，也不能据此声称温度达到逐秒连续覆盖。

常规联调仅需构建并检查串口输出，不要启用 `COLDCHAIN_INIT_BLANK` 或 `COLDCHAIN_LOG_BATCHES`。确认 `sensor_gpio=ready` 与 `temp=valid` 正常后再进行云端数据核对。

## 接入真实外设前

- 将 config/board.example.h 复制为 config/board.local.h 记录接线。实测引脚复用、电压、光耦遮挡电平及其与开门的对应关系，确定 open_level。核实 DHT11 实物的温度编码，当前解码按 0–50 ℃、小数位 0–9 处理。
- 每块板都要核对目标分区、烧录范围和应用占用。日志只考虑 0x30，禁止占用升级区 0x21。默认构建不请求初始化。固定 SDK 的 middleware/chips/ws63/littlefs/littlefs_adapt.c 在挂载失败时调用 lfs_format，不可直接启用。挂载失败时保留原分区。
- 真机再验证串口、时序、GPIO、Flash 同步和重启读回。云端接入时再确定物模型和有效载荷上限，核实转发、去重、缺片补传与整卷确认。

## 持久化上报与整卷确认

使用 `COLDCHAIN_MQTT=1 COLDCHAIN_DURABLE=1 vp run build:firmware`。此模式与 COLDCHAIN_LOG_BATCHES 和 COLDCHAIN_INIT_BLANK 互斥。没有运输任务时使用 board-diagnostics，开始运输后按 Web 提交的批次编号记录。先核实 [下行管理](../iotda/README.md#下行管理) 配置。没有回执时四个槽位不会循环复用。

- 启动只挂载已初始化且 bench.ndjson 校验通过的用户分区。首轮写入会逐槽替换 batch1.ndjson 至 batch4.ndjson 诊断缓存。需要留存旧诊断数据时先备份。原始 bench.ndjson 不变。禁止同时运行旧诊断轮转。
- 使用带格式标识、长度、阈值、批次、启动标识和 CRC 的小端卷。每条样本到达时原子替换在写快照，重启时按短卷补传。只接受新卷格式，遇到旧卷或损坏文件停止写入，不自动格式化。每卷最多 30 条采样和 10 条温度事件，四个槽位正常可容纳约 120 秒，重启短卷会减少可用时长。
- 批次版本、操作编号、生效时间和目标批次保存在根目录两个交替写入的带 CRC 属性中。封卷后要求有下一空槽并在本采样时隙内收到当前 MQTT 连接的 PINGRESP。写入新版本并读回后才报告变更。等待期间采样任务独立运行。连接中断清空未执行指令。
- 每 30 秒时间窗口封卷，通常包含 30 条逐秒样本及其温度事件。仅 journal=sealed 表示写入和回读校验成功。write_ms 包含同步落盘及回读。journal=send 表示尝试发送，journal=retired 表示确认后回收。journal=dropped 表示 RAM 队列已满，必须计入缺失率。没有有效校时时 atMs 为 null。
- 四个完整卷覆盖约 120 秒，另有 60 项易失队列。当前待写样本已经写入其短卷快照；独立存储告警仍可能在断电时丢失。当前二进制文件依赖相同结构布局和编码版本，升级前应先确认待发送卷全部入库。写满后暂停落盘，仅在至少释放 2 个空闲槽或待写队列排空后再切回正常状态，避免积压回填引起告警抖动。挂载或校验失败不格式化。
