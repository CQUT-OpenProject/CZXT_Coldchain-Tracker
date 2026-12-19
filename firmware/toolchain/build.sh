#!/bin/bash
set -euo pipefail
cd /sdk
tar -xf /sdk.tar
# 保持 SDK 检出目录原状；其默认 blinky 示例会驱动 GPIO 2。
config=build/config/target_config/ws63/menuconfig/acore/ws63_liteos_app.config
grep -q '^CONFIG_SAMPLE_SUPPORT_BLINKY=y' "$config"
sed -i 's/^CONFIG_SAMPLE_SUPPORT_BLINKY=y.*/# CONFIG_SAMPLE_SUPPORT_BLINKY is not set/' "$config"
mkdir application/samples/custom
cp -R /project/src /project/CMakeLists.txt application/samples/custom/
if [[ -f /project/board.local.h ]]; then
    cp /project/board.local.h application/samples/custom/src/board/board.local.h
fi
if [[ ${COLDCHAIN_INIT_BLANK:-0} == 1 ]]; then
    echo "Bench firmware: initialize ONLY erased partition 0x30"
    sed -i '1i#define COLDCHAIN_INIT_BLANK 1' application/samples/custom/src/main.c
elif [[ ${COLDCHAIN_LOG_BATCHES:-0} == 1 ]]; then
    echo "Bench firmware: append batches to verified LittleFS"
    sed -i '1i#define COLDCHAIN_LOG_BATCHES 1' application/samples/custom/src/main.c
fi
if [[ ${COLDCHAIN_WIFI:-0} == 1 ]]; then
    echo "Wi-Fi STA: receive temporary credentials over UART0"
    sed -i '1i#define COLDCHAIN_WIFI 1' application/samples/custom/src/main.c
fi
if [[ ${COLDCHAIN_MQTT:-0} == 1 ]]; then
    # 固定版本 WS63 硬件适配层即使在 TLS 配置启用后仍会取消定义 ECDHE-RSA。
    adapter=open_source/mbedtls/mbedtls_v3.1.0/harden/platform/connect/mbedtls_platform_hardware_config.h
    grep -q '^#undef MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED' "$adapter"
    sed -i '/^#undef MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED/d' "$adapter"
    sed -i '/"CONFIG_NO_VERIFY_TLS_TIME",/d' build/config/target_config/ws63/config.py
    sed -i '1i#define COLDCHAIN_MQTT 1' application/samples/custom/src/main.c application/samples/custom/src/net/wifi_task.c
fi
if [[ ${COLDCHAIN_DURABLE:-0} == 1 ]]; then
    sed -i '1i#define COLDCHAIN_DURABLE 1' application/samples/custom/src/main.c application/samples/custom/src/net/cloud_task.c
fi
python3 build.py ws63-liteos-app -j6
target=ws63-liteos-app
app=output/ws63/acore/$target
pkg=output/ws63/fwpkg/$target/${target}_all.fwpkg
test -s "$pkg"
test -s "$app/$target.elf"
readelf -h "$app/$target.elf" | grep 'Machine:.*RISC-V'
strings "$app/$target.elf" | grep -F 'Coldchain Tracker: boot'
if [[ ${COLDCHAIN_MQTT:-0} == 1 ]]; then
    strings "$app/$target.elf" | grep -Fx 'TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256'
fi
cp "$pkg" "$app/$target.elf" "$app/$target.map" /out/
cd /out
sha256sum *.elf *.map *.fwpkg > SHA256SUMS

case "${1:-build}" in
  build) exit 0 ;;
  plan|flash) ;;
  *) exit 2 ;;
esac

# BurnTool_H3863's saved WS63 profile uses 1,000,000 baud.  Keep that
# throughput by default; set WS63_BAUD=115200 when using a board or adapter
# that cannot sustain the faster rate.
baud="${WS63_BAUD:-1000000}"
if [[ ! $baud =~ ^[0-9]+$ ]] || (( baud <= 0 || baud > 4000000 )); then
  echo "WS63_BAUD must be an integer between 1 and 4000000" >&2
  exit 2
fi

# SDK 08d28809 param_sector.json：imageA 占用 Flash 偏移 [0x30000,0x270000)。
# 固件包使用绝对地址，Flash 映射基址为 0x200000。
cat > /tmp/app.conf <<'LAYOUT'
size=0x600000
protect=0:0x230000
protect=0x470000:0x190000
LAYOUT
args=("$pkg" "${target}-sign.bin" --layout /tmp/app.conf)
cd /sdk
ws63flash flash --dry-run --baud "$baud" "${args[@]}" --json > /out/plan.json
python3 - <<'PY'
import json
with open('/out/plan.json') as stream:
    plan = json.load(stream)['plan']
if len(plan) != 1 or plan[0]['address'] != 0x230000 or not plan[0]['erase_size']:
    raise SystemExit('Expected one application image at 0x230000 with erase metadata')
PY
cat /out/plan.json
if [[ $1 == flash ]]; then
  ws63flash flash --baud "$baud" /dev/ttyUSB0 "${args[@]}"
fi
