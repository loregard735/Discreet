#!/usr/bin/env node
// ESP32 firmware build environment for Discreet.
//
//   node tools/firmware/build.mjs setup      # download arduino-cli, ESP32 core, libraries
//   node tools/firmware/build.mjs build      # compile Discreet.ino -> .build/esp32/
//                                            #   (-DNAME=value passes a define, e.g. -DSERIAL_DEBUG=1)
//   node tools/firmware/build.mjs monitor    # serial console (auto-detects the port)
//   node tools/firmware/build.mjs upload     # flash over USB (esptool)
//   node tools/firmware/build.mjs ports      # list boards connected
//   node tools/firmware/build.mjs info       # chip + flash size + MAC (esptool flash_id)
//   node tools/firmware/build.mjs flash-raw  # esptool directly (--no-reset for boards
//                                            #   whose auto-reset is broken)
//   node tools/firmware/build.mjs decode     # turn a panic backtrace into file:line
//   node tools/firmware/build.mjs debug      # how to attach a JTAG debugger (ESP-Prog)
//   node tools/firmware/build.mjs doctor     # what is installed / what is missing
//
// Everything the toolchain downloads lives in .tools/firmware/ on Windows and in
// .tools/firmware-<platform>/ elsewhere (gitignored): the ESP32 core ships host
// binaries, so a dual-boot checkout needs one toolchain per OS. Point
// DISCREET_FW_HOME somewhere else to keep it out of the repo.

import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, '..', '..');
const IS_WIN = process.platform === 'win32';
// arduino-cli treats a tool as installed by its version folder alone, so a Windows
// core sitting in the same data dir would be "already installed" on Linux and fail
// at compile time. Windows keeps the original folder; other hosts get their own.
const HOME =
  process.env.DISCREET_FW_HOME ||
  path.join(REPO, '.tools', IS_WIN ? 'firmware' : `firmware-${process.platform}`);
const CLI = path.join(HOME, 'bin', IS_WIN ? 'arduino-cli.exe' : 'arduino-cli');
const CONFIG = path.join(HOME, 'arduino-cli.yaml');
// Default sketch is the repo root (Discreet.ino). Override with DISCREET_SKETCH=tools/sd-test
// to build a side sketch without touching the main firmware.
const SKETCH = process.env.DISCREET_SKETCH
  ? path.resolve(REPO, process.env.DISCREET_SKETCH)
  : REPO;
const SKETCH_NAME = path.basename(SKETCH);
const OUTPUT = path.join(
  REPO,
  '.build',
  SKETCH === REPO ? 'esp32' : SKETCH_NAME,
);

// Core version is pinned: the sketch was written against the 2.x API and
// ArduinoJson 6 (StaticJsonDocument). Bump deliberately, not accidentally.
const CORE = process.env.DISCREET_CORE || 'esp32:esp32@2.0.17';
// arduino-cli is pinned too: "latest" has served release candidates before.
const CLI_VERSION = process.env.DISCREET_CLI_VERSION || '1.6.0';
// Partition scheme is a board option. Default is min_spiffs: it moves flash from
// the (unused) SPIFFS data partition into the app slots, so each OTA slot is 1.9 MB
// instead of 1.2 MB. Discreet serves its UI from the SD card and never touches
// SPIFFS, so that space is free. Set DISCREET_PARTITION=default to go back, or
// 'none' to leave the FQBN completely alone.
const PARTITION = (process.env.DISCREET_PARTITION ?? 'min_spiffs').trim();
const BASE_FQBN = process.env.DISCREET_FQBN || 'esp32:esp32:esp32';

// Board options are one comma-separated list after the third colon
// (vendor:arch:board:opt1=a,opt2=b), so they have to be merged, not appended.
function fqbn(extra = {}) {
  const [vendor, arch, board, opts = ''] = BASE_FQBN.split(':');
  const merged = Object.fromEntries(opts.split(',').filter(Boolean).map((o) => o.split('=')));
  if (PARTITION && PARTITION !== 'none') merged.PartitionScheme = PARTITION;
  Object.assign(merged, extra);
  const list = Object.entries(merged).map(([k, v]) => `${k}=${v}`).join(',');
  return `${vendor}:${arch}:${board}${list ? `:${list}` : ''}`;
}
const FQBN = fqbn();

// Every library pinned: a silent major bump (ArduinoJson 7, NimBLE 3) breaks the
// sketch in ways that look like bugs in our code.
const LIBS = [
  'Dimmable Light for Arduino@1.6.0',
  'MAX6675 library@1.1.2',
  'PID@1.2.0',
  'ArduinoJson@6.21.5', // StaticJsonDocument is the v6 API
  'ArduinoOTA@1.1.1',
  'NimBLE-Arduino@2.5.2', // 2.x API: NimBLEScanCallbacks / setScanCallbacks
  'HX711 Arduino Library@0.7.5', // bogde's HX711.h (load cell)
];
const libName = (lib) => lib.split('@')[0];
const libVersion = (lib) => lib.split('@')[1];

const BAUD = process.env.DISCREET_BAUD || '115200';

// ── helpers ───────────────────────────────────────────────────────────────────

function log(msg) {
  console.log(`[firmware] ${msg}`);
}

function fail(msg) {
  console.error(`[firmware] ${msg}`);
  process.exit(1);
}

function run(cmd, args, opts = {}) {
  return execFileSync(cmd, args, { stdio: 'inherit', ...opts });
}

function cli(args, opts = {}) {
  return run(CLI, ['--config-file', CONFIG, ...args], opts);
}

function cliOut(args) {
  return execFileSync(CLI, ['--config-file', CONFIG, ...args], { encoding: 'utf8' });
}

function cliJson(args) {
  const out = cliOut([...args, '--format', 'json']);
  try {
    return JSON.parse(out);
  } catch {
    return null;
  }
}

const arduinoCliDownload = () => {
  const arch = IS_WIN ? 'Windows_64bit' : process.platform === 'darwin' ? 'macOS_64bit' : 'Linux_64bit';
  // Windows builds ship as .zip, Linux and macOS as .tar.gz.
  return `https://downloads.arduino.cc/arduino-cli/arduino-cli_${CLI_VERSION}_${arch}.${IS_WIN ? 'zip' : 'tar.gz'}`;
};

// ── setup ─────────────────────────────────────────────────────────────────────

function ensureConfig() {
  fs.mkdirSync(path.join(HOME, 'bin'), { recursive: true });
  const yaml = [
    '# Generated by tools/firmware/build.mjs',
    'board_manager:',
    '  additional_urls:',
    '    - https://espressif.github.io/arduino-esp32/package_esp32_index.json',
    'directories:',
    `  data: ${path.join(HOME, 'data').replace(/\\/g, '/')}`,
    `  downloads: ${path.join(HOME, 'downloads').replace(/\\/g, '/')}`,
    `  user: ${path.join(HOME, 'user').replace(/\\/g, '/')}`,
    'logging:',
    '  file: ""',
    '  level: info',
    'metrics:',
    '  enabled: false',
    'network:',
    '  connection_timeout: 300s',
    '',
  ].join('\n');
  fs.writeFileSync(CONFIG, yaml);
  log(`config: ${CONFIG}`);
}

function ensureCli() {
  if (fs.existsSync(CLI)) {
    const current = /Version: (\S+)/.exec(cliOut(['version']))?.[1];
    if (current === CLI_VERSION) return;
    log(`arduino-cli ${current ?? '?'} found, want ${CLI_VERSION}, replacing…`);
  } else {
    log('arduino-cli not found, downloading…');
  }
  fs.mkdirSync(path.join(HOME, 'bin'), { recursive: true });
  const zip = path.join(HOME, IS_WIN ? 'arduino-cli.zip' : 'arduino-cli.tar.gz');
  run(IS_WIN ? 'curl.exe' : 'curl', ['-fsSL', '-o', zip, arduinoCliDownload()]);
  if (IS_WIN) {
    run('powershell', [
      '-NoProfile',
      '-Command',
      `Expand-Archive -Path '${zip}' -DestinationPath '${path.join(HOME, 'bin')}' -Force`,
    ]);
  } else {
    run('tar', ['-xzf', zip, '-C', path.join(HOME, 'bin')]);
  }
  fs.rmSync(zip, { force: true });
  log(`arduino-cli: ${cliOut(['version']).trim()}`);
}

function installedCore() {
  const out = cliJson(['core', 'list']);
  const platforms = out?.platforms ?? [];
  return platforms.find((p) => p.id === 'esp32:esp32') ?? null;
}

// name (lowercase) -> installed version
function installedLibs() {
  const out = cliJson(['lib', 'list']);
  return new Map(
    (out?.installed_libraries ?? []).map((l) => [String(l.library.name).toLowerCase(), l.library.version]),
  );
}

// On Linux and macOS core 2.0.x runs esptool.py with the system python3 (Windows
// gets a bundled .exe), so the image step and every upload need pyserial there.
function hasPyserial() {
  if (IS_WIN) return true;
  try {
    execFileSync('python3', ['-c', 'import serial'], { stdio: 'ignore' });
    return true;
  } catch {
    return false;
  }
}
const PYSERIAL_HINT =
  'python3 has no pyserial: sudo pacman -S python-pyserial (Arch) / sudo apt install python3-serial (Debian)';

function setup() {
  ensureConfig(); // first: cliOut() passes --config-file
  ensureCli();

  log('updating the board index…');
  cli(['core', 'update-index']);

  const core = installedCore();
  const wantCore = CORE.split('@')[1];
  if (!core || (wantCore && core.installed_version !== wantCore)) {
    log(`installing ${CORE} (~1.5 GB, one time)…`);
    cli(['core', 'install', CORE]);
  } else {
    log(`core already installed: esp32:esp32 ${core.installed_version}`);
  }

  const have = installedLibs();
  for (const lib of LIBS) {
    const current = have.get(libName(lib).toLowerCase());
    if (current && (!libVersion(lib) || current === libVersion(lib))) continue;
    log(`installing library ${lib}${current ? ` (had ${current})` : ''}…`);
    cli(['lib', 'install', lib]);
  }

  if (!hasPyserial()) log(`WARNING: ${PYSERIAL_HINT}`);
  log('environment ready.');
}

// ── commands ──────────────────────────────────────────────────────────────────

// Dimmer library (Dimmable Light) settings. They live in its own .cpp, so a #define in the
// sketch never reaches them: they go in as -D flags, which compiler.cpp.extra_flags passes to
// the libraries too. Brazilian mains is 60 Hz (the library defaults to 50), and the bench
// dimmer module sends a spurious Z-C pulse ~530 us after the real one about once every 6
// half-cycles: FILTER_INT_PERIOD drops it instead of letting it restart the gate timing.
// A -DNETWORK_FREQ_* on the command line replaces the frequency default.
const DIMMER_DEFINES = {
  [REPO]: ['-DNETWORK_FREQ_FIXED_60HZ', '-DFILTER_INT_PERIOD'],
  [path.join(REPO, 'tools', 'dimmer-test')]: ['-DNETWORK_FREQ_RUNTIME', '-DMONITOR_FREQUENCY', '-DFILTER_INT_PERIOD'],
};

function withDimmerDefines(defines) {
  const userFreq = defines.some((d) => d.startsWith('-DNETWORK_FREQ_'));
  const defaults = (DIMMER_DEFINES[SKETCH] || []).filter(
    (d) => !defines.includes(d) && !(userFreq && d.startsWith('-DNETWORK_FREQ_')),
  );
  return [...defaults, ...defines];
}

function build({ verboseLogs = false, defines: userDefines = [] } = {}) {
  const defines = withDimmerDefines(userDefines);
  if (!fs.existsSync(CLI)) fail('toolchain missing — run: node tools/firmware/build.mjs setup');
  if (!hasPyserial()) fail(PYSERIAL_HINT);
  fs.mkdirSync(OUTPUT, { recursive: true });

  // The core's own log level is a board option. Overriding build.extra_flags instead
  // would also wipe -DESP32 and the other defines the core puts there.
  const target = verboseLogs ? fqbn({ DebugLevel: 'verbose' }) : FQBN;
  const args = ['compile', '--fqbn', target, '--output-dir', OUTPUT, '--warnings', 'default'];
  // -DNAME[=value] on the command line goes to the sketch's compiler flags, through the
  // hook the core leaves empty for this (compiler.cpp.extra_flags).
  if (defines.length) args.push('--build-property', `compiler.cpp.extra_flags=${defines.join(' ')}`);
  args.push(SKETCH);

  log(`compiling ${SKETCH_NAME}.ino for ${target}${defines.length ? ` with ${defines.join(' ')}` : ''}…`);
  let out = '';
  try {
    // stdout is captured for the size report, stderr (warnings) goes straight through.
    out = execFileSync(CLI, ['--config-file', CONFIG, ...args], {
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'inherit'],
    });
  } catch (err) {
    if (err.stdout) process.stdout.write(err.stdout);
    fail('compile failed (see the errors above)');
  }
  process.stdout.write(out);

  const size = /Sketch uses (\d+) bytes \((\d+)%\)/.exec(out);
  if (size) {
    const pct = Number(size[2]);
    if (pct >= 85) {
      log(`WARNING: ${pct}% of program storage used — close to the limit.`);
      log('         Drop a library, or raise the app partition (see tools/firmware/README.md).');
    }
  }
  for (const f of fs.readdirSync(OUTPUT)) {
    if (/\.(bin|elf|partitions\.bin|bootloader\.bin)$/.test(f)) {
      const size = fs.statSync(path.join(OUTPUT, f)).size;
      log(`  ${f.padEnd(42)} ${(size / 1024).toFixed(0)} KiB`);
    }
  }
  log(`artifacts in ${OUTPUT}`);
}

// Only trust USB serial ports: a laptop's built-in COM1 is not an ESP32, and
// silently probing it produces a confusing "failed to connect".
function boardPort() {
  if (process.env.DISCREET_PORT) return process.env.DISCREET_PORT;

  const detected = cliJson(['board', 'list'])?.detected_ports ?? [];
  const looksUsb = (p) =>
    Boolean(p.port?.properties?.pid) || /usb|acm/i.test(p.port?.protocol_label ?? '');

  const pick = detected.find(looksUsb);
  if (!pick) {
    const seen = detected.map((p) => `${p.port.address} (${p.port.protocol_label ?? 'not USB'})`);
    fail(
      `no USB board found. Ports seen: ${seen.join(', ') || 'none'}.
  - plug the ESP32 in with a data USB cable (some are charge-only)
  - Windows may need the CP210x or CH340 driver
  - or set DISCREET_PORT=COM5`,
    );
  }
  return pick.port.address;
}

function upload() {
  const port = boardPort();
  if (!fs.existsSync(path.join(OUTPUT, `${SKETCH_NAME}.ino.bin`))) fail('no build yet — run build first');
  log(`flashing ${OUTPUT} over ${port}…`);
  // --input-dir: flash exactly what `build` produced, not whatever the cache holds.
  cli(['upload', '--fqbn', FQBN, '--port', port, '--input-dir', OUTPUT, SKETCH]);
}

// arduino-cli monitor asserts DTR/RTS when it opens the port, and on DevKit clones
// with a half-wired auto-reset circuit that holds EN low: the chip stays in reset and
// the monitor sees nothing. The PowerShell logger opens the port without touching the
// modem lines, which is what actually receives data on this hardware.
function monitor() {
  const port = boardPort();
  const seconds = Number(process.env.DISCREET_MONITOR_SECONDS || 0);
  const logger = path.join(HERE, 'serial-log.ps1');

  if (IS_WIN && fs.existsSync(logger)) {
    log(`serial monitor on ${port} @ ${BAUD} (Ctrl-C to leave)`);
    try {
      return run(
      'powershell',
      [
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', logger,
        '-Port', port,
        '-Baud', String(BAUD),
        '-Seconds', String(seconds),
        ],
        { stdio: 'inherit' },
      );
    } catch {
      fail(
        `could not listen on ${port} — the port is busy.
  - the Arduino IDE's Serial Monitor holds it: close that pane (or the IDE)
  - another terminal may be running a monitor: close it`,
      );
    }
  }

  log(`serial monitor on ${port} @ ${BAUD} (Ctrl-C to leave)`);
  cli(['monitor', '--port', port, '--config', `baudrate=${BAUD}`], { stdio: 'inherit' });
}

function ports() {
  const out = cliJson(['board', 'list']);
  const detected = out?.detected_ports ?? [];
  if (!detected.length) return log('no board detected (plug the ESP32 in)');
  for (const p of detected) {
    const board = p.matching_boards?.[0]?.name ?? 'unknown board';
    log(`${p.port.address}  ${board}  ${p.port.protocol ?? ''}`);
  }
}

function info({ wait = false } = {}) {
  const port = boardPort();
  const esptool = esptoolCmd();
  log(`probing ${port}…`);
  const args = ['--port', port];
  if (wait) {
    // Boards without working DTR/RTS auto-reset have to be put in download mode by
    // hand (BOOT + EN). Retry forever and leave the chip in download mode afterwards
    // so the flash that follows needs no second button dance.
    log('waiting for download mode: hold BOOT, tap EN/RST, release BOOT');
    args.push('--before', 'no_reset', '--after', 'no_reset', '--connect-attempts', '0');
  }
  args.push('flash_id');
  try {
    run(esptool.cmd, [...esptool.args, ...args], { stdio: 'inherit' });
  } catch (err) {
    if (err.code) fail(`could not start esptool: ${err.message}`);
    fail(
      `could not talk to the board on ${port}.
  - data USB cable? (charge-only cables enumerate nothing)
  - missing CP210x / CH340 driver on Windows?
  - hold BOOT while it prints "Connecting…", release once connected`,
    );
  }
}

// Direct esptool write. arduino-cli's upload assumes DTR/RTS auto-reset works;
// many DevKit clones need BOOT held at plug-in instead. This path lets you say
// --no-reset and flash a board that is already sitting in download mode.
function flashRaw({ noReset = false, wait = false } = {}) {
  const port = boardPort();
  const esptool = esptoolCmd();
  const bootApp0 = findTool('boot_app0.bin');
  const app = path.join(OUTPUT, `${SKETCH_NAME}.ino.bin`);
  const bootloader = path.join(OUTPUT, `${SKETCH_NAME}.ino.bootloader.bin`);
  const partitions = path.join(OUTPUT, `${SKETCH_NAME}.ino.partitions.bin`);

  for (const [label, file] of Object.entries({ app, bootloader, partitions, boot_app0: bootApp0 })) {
    if (!file || !fs.existsSync(file)) fail(`missing ${label} — run build first (and setup)`);
  }

  if (wait) log('waiting for download mode: hold BOOT, tap EN/RST, release BOOT');
  log(`raw esptool flash on ${port} (before=${noReset || wait ? 'no_reset' : 'default_reset'})`);
  try {
    run(
      esptool.cmd,
      [
        ...esptool.args,
        '--port', port,
        // 460800 corrupted mid-upload on the DevKit clone used for testing
        // ("Invalid head of packet"); 115200 takes ~70 s and never failed.
        '--baud', process.env.DISCREET_FLASH_BAUD || '115200',
        '--before', noReset || wait ? 'no_reset' : 'default_reset',
        '--after', 'hard_reset',
        '--connect-attempts', wait ? '0' : '3',
        'write_flash', '-z',
        '0x1000', bootloader,
        '0x8000', partitions,
        '0xe000', bootApp0,
        '0x10000', app,
      ],
      { stdio: 'inherit' },
    );
  } catch (err) {
    if (err.code) fail(`could not start esptool: ${err.message}`);
    fail(
      `esptool could not flash ${port}.
  - if it said "Wrong boot mode detected", the board is not in download mode:
    hold BOOT, tap EN/RST, release BOOT, then retry with --no-reset
  - if it said "Failed to connect", the port closed (replug) or BOOT was released too early`,
    );
  }
}

function decode() {
  // Panics print addresses like "PC: 0x400d1234". Decode them with the toolchain's
  // addr2line, against the ELF from the last build.
  const elf = path.join(OUTPUT, `${SKETCH_NAME}.ino.elf`);
  if (!fs.existsSync(elf)) fail('no build yet — run build first');
  const addr2line = findTool('xtensa-esp32-elf-addr2line');
  if (!addr2line) fail('addr2line not found in the installed toolchain');

  const stdin = process.argv.slice(3).join(' ');
  const text = stdin || fs.readFileSync(0, 'utf8');
  const addrs = [...text.matchAll(/0x[0-9a-fA-F]{8}/g)].map((m) => m[0]);
  if (!addrs.length) return log('no addresses found in the input');

  const out = execFileSync(addr2line, ['-pfiaC', '-e', elf, ...addrs], { encoding: 'utf8' });
  console.log(out);
}

// Windows gets esptool.exe; Linux and macOS get esptool.py, which the core unpacks
// without the exec bit (arduino-cli itself always runs it through python3).
function esptoolCmd() {
  const exe = findTool('esptool');
  if (exe) return { cmd: exe, args: [] };
  const py = findTool('esptool.py');
  if (py) return { cmd: 'python3', args: [py] };
  fail('esptool not found in the installed toolchain — run setup');
}

function findTool(name) {
  const tools = path.join(HOME, 'data', 'packages', 'esp32');
  const stack = [tools];
  while (stack.length) {
    const dir = stack.pop();
    let entries = [];
    try {
      entries = fs.readdirSync(dir, { withFileTypes: true });
    } catch {
      continue;
    }
    for (const e of entries) {
      const full = path.join(dir, e.name);
      if (e.isDirectory()) stack.push(full);
      else if (e.name === name || (IS_WIN && e.name === `${name}.exe`)) return full;
    }
  }
  return null;
}

function debug() {
  const openocd = findTool('openocd');
  console.log(`
JTAG debugging needs a probe (ESP-Prog, or a board with built-in USB-JTAG).

Wiring for ESP-Prog -> ESP32 (12-pin header):
  ESP-Prog   ESP32
  TCK        13   (JTAG)
  TDO        15
  TDI        12
  TMS        14
  GND        GND
  VCC        3V3  (need a common ground even with the board self-powered)

1) Flash a build first:            node tools/firmware/build.mjs build
2) Start OpenOCD in one terminal:  ${openocd ?? '<openocd not found>'} -f board/esp32-wrover-kit-3.3v.cfg
3) Attach GDB in another:          ${findTool('xtensa-esp32-elf-gdb') ?? '<gdb not found>'} \\
      -ex 'target remote :3333' \\
      -ex 'mon reset halt' \\
      -ex 'thb app_main' \\
      -ex 'c' \\
      ${path.join(OUTPUT, `${SKETCH_NAME}.ino.elf`)}

Without a probe, the practical debug loop is:
  node tools/firmware/build.mjs upload && node tools/firmware/build.mjs monitor
and, when the board panics, paste the backtrace:
  node tools/firmware/build.mjs decode < backtrace.txt
`);
}

function doctor() {
  console.log(`home     ${HOME}`);
  console.log(`config   ${fs.existsSync(CONFIG) ? 'ok' : 'missing'}`);
  if (!fs.existsSync(CLI)) {
    console.log('cli      missing — run: node tools/firmware/build.mjs setup');
    return;
  }
  console.log(`cli      ${cliOut(['version']).trim()}`);
  const core = installedCore();
  console.log(`core     ${core ? `esp32:esp32 ${core.installed_version}` : 'missing'}`);
  const libs = installedLibs();
  for (const lib of LIBS) {
    const current = libs.get(libName(lib).toLowerCase());
    const state = !current ? 'missing' : current === libVersion(lib) ? 'ok' : `${current} (want ${libVersion(lib)})`;
    console.log(`lib      ${libName(lib).padEnd(28)} ${state}`);
  }
  if (!IS_WIN) console.log(`pyserial ${hasPyserial() ? 'ok' : `missing — ${PYSERIAL_HINT}`}`);
  console.log(`fqbn     ${FQBN}`);
  console.log(`output   ${OUTPUT}`);
  console.log(`node     ${process.version} on ${os.platform()} ${os.arch()}`);
}

// ── entry point ───────────────────────────────────────────────────────────────

const [cmd = 'build', ...rest] = process.argv.slice(2);
switch (cmd) {
  case 'setup':
    setup();
    break;
  case 'build':
    build({ verboseLogs: rest.includes('--verbose-logs'), defines: rest.filter((a) => a.startsWith('-D')) });
    break;
  case 'all':
    setup();
    build();
    break;
  case 'upload':
    upload();
    break;
  case 'monitor':
    monitor();
    break;
  case 'ports':
    ports();
    break;
  case 'info':
    info({ wait: rest.includes('--wait') });
    break;
  case 'flash-raw':
    flashRaw({ noReset: rest.includes('--no-reset'), wait: rest.includes('--wait') });
    break;
  case 'decode':
    decode();
    break;
  case 'debug':
    debug();
    break;
  case 'doctor':
    doctor();
    break;
  case '--help':
  case '-h':
  case 'help':
    fs.readFileSync(fileURLToPath(import.meta.url), 'utf8')
      .split('\n')
      .filter((l) => l.startsWith('//'))
      .forEach((l) => console.log(l.replace(/^\/\/ ?/, '')));
    break;
  default:
    fail(`unknown command "${cmd}" (try: help)`);
}
