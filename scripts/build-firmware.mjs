import { execFileSync } from 'node:child_process'
import { existsSync, mkdirSync, mkdtempSync, renameSync, rmSync } from 'node:fs'
import { resolve } from 'node:path'

const revision = '08d2880956249642cc90d7eae9b80ed721646967'
const url = 'https://gitee.com/bearpi/bearpi-pico_h3863.git'
const cache = resolve('build/ws63')
const sdk = resolve(cache, 'sdk.git')
const mode = process.argv[2] ?? 'build'
if (!['build', 'plan', 'probe', 'flash'].includes(mode) || process.argv.length > 3) {
  throw new Error('Expected build, plan, probe or flash')
}
const port = process.env.WS63_PORT
const baud = process.env.WS63_BAUD ?? '1000000'
const device = mode === 'flash' || mode === 'probe'
if (device && !/^\/dev\/tty(?:USB|ACM)\d+$/.test(port ?? '')) {
  throw new Error('Set WS63_PORT to a Linux serial port such as /dev/ttyUSB0')
}
if (!/^\d+$/.test(baud) || Number(baud) <= 0 || Number(baud) > 4000000) {
  throw new Error('WS63_BAUD must be an integer between 1 and 4000000')
}
const image = mode === 'build' ? 'coldchain-ws63:sdk' : 'coldchain-ws63:local'
const platform = 'linux/amd64'

function run(command, ...args) {
  execFileSync(command, args, { stdio: 'inherit' })
}

mkdirSync(cache, { recursive: true })
const archive = resolve(cache, revision + '.tar')
if (mode !== 'probe' && !existsSync(archive)) {
  if (!existsSync(sdk)) run('git', 'init', '--bare', sdk)
  run('git', '-C', sdk, 'fetch', '--depth=1', url, revision)
  const temp = archive + '.tmp'
  run('git', '-C', sdk, 'archive', '--format=tar', '--output=' + temp, revision)
  renameSync(temp, archive)
}

run(
  'docker',
  'build',
  '--platform',
  platform,
  '--target',
  mode === 'build' ? 'sdk' : 'workstation',
  '-t',
  image,
  'firmware/toolchain'
)
const initialize = process.env.COLDCHAIN_INIT_BLANK === '1'
const logging = process.env.COLDCHAIN_LOG_BATCHES === '1'
if (initialize && logging) throw new Error('Choose initialization or batch logging, not both')
const mqtt = process.env.COLDCHAIN_MQTT === '1'
if (initialize && mqtt) throw new Error('MQTT diagnostics cannot initialize storage')
const durable = process.env.COLDCHAIN_DURABLE === '1'
if (durable && (!mqtt || logging))
  throw new Error('Durable mode requires MQTT and exclusive storage')
const runtime = [
  'run',
  '--rm',
  '--platform',
  platform,
  '--network=none',
  ...(initialize ? ['-e', 'COLDCHAIN_INIT_BLANK=1'] : []),
  ...(durable ? ['-e', 'COLDCHAIN_DURABLE=1'] : []),
  ...(mqtt ? ['-e', 'COLDCHAIN_MQTT=1'] : []),
  ...(mqtt || process.env.COLDCHAIN_WIFI === '1' ? ['-e', 'COLDCHAIN_WIFI=1'] : []),
  ...(logging ? ['-e', 'COLDCHAIN_LOG_BATCHES=1'] : []),
  '-e',
  `WS63_BAUD=${baud}`,
  ...(device ? ['--device', port + ':/dev/ttyUSB0'] : [])
]
if (mode === 'probe') {
  run('docker', ...runtime, '--entrypoint', 'ws63flash', image, 'probe', '--baud', baud, '/dev/ttyUSB0')
  process.exit(0)
}
const boardLocal = resolve('firmware/config/board.local.h')
const output = mkdtempSync(resolve(cache, 'output-'))
try {
  run(
    'docker',
    ...runtime,
    '-v',
    archive + ':/sdk.tar:ro',
    '-v',
    resolve('firmware/src') + ':/project/src:ro',
    ...(existsSync(boardLocal) ? ['-v', boardLocal + ':/project/board.local.h:ro'] : []),
    '-v',
    resolve('firmware/CMakeLists.txt') + ':/project/CMakeLists.txt:ro',
    '-v',
    output + ':/out',
    image,
    mode
  )
  console.log('WS63 output:', output)
} catch (error) {
  if (existsSync(resolve(output, 'SHA256SUMS'))) console.error('WS63 output:', output)
  else rmSync(output, { recursive: true, force: true })
  throw error
}
