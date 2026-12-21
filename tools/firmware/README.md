# ESP32 build environment

Everything needed to compile (and later flash/debug) `Discreet.ino` without the
Arduino IDE. Self-contained: the toolchain lives in `.tools/firmware/` on Windows
and `.tools/firmware-linux/` (or `-darwin`) elsewhere, all gitignored; the artifacts
in `.build/esp32/`. One folder per OS because the ESP32 core ships host binaries:
on a dual-boot checkout each OS runs `setup` once.

On Linux, serial access needs the `uucp` group (Arch, CachyOS) or `dialout`
(Debian, Ubuntu): `sudo usermod -aG uucp $USER`, then log out and back in.
Core 2.0.x also runs `esptool.py` with the system `python3` there, so it needs
pyserial: `sudo pacman -S python-pyserial` (Arch) or `sudo apt install python3-serial`.

```bash
node tools/firmware/build.mjs setup     # arduino-cli + ESP32 core + libraries (one time, ~1.5 GB)
node tools/firmware/build.mjs build     # compile
node tools/firmware/build.mjs doctor    # what is installed
```

## Commands

| Command | What it does |
|---|---|
| `setup` | Downloads `arduino-cli`, the ESP32 core and the libraries into the toolchain folder above |
| `build` | Compiles the sketch for `esp32:esp32:esp32` (`min_spiffs` partitions), writes `.build/esp32/` |
| `build -DSERIAL_DEBUG=1` | Same, with extra defines for the sketch (any `-DNAME[=value]`) |
| `build -DLOAD_CELL=1` | Adds the HX711 load cell as a fallback weight source when no Bluetooth scale is connected (off by default) |
| `build -DBUZZER_MUTE=1` | Silences the buzzer; every beep is still logged (bench debugging) |
| `build -DNETWORK_FREQ_FIXED_50HZ` | Dimmer for 50 Hz mains. By default `build` adds `-DNETWORK_FREQ_FIXED_60HZ -DFILTER_INT_PERIOD`, see [Dimmer flags](#dimmer-flags) |
| `build --verbose-logs` | Same, with the board option `DebugLevel=verbose` (chatty core/Wi-Fi/BLE logs on serial) |
| `ports` | Lists connected boards (`arduino-cli board list`) |
| `info` | `esptool flash_id`: chip, flash size and MAC — confirms `min_spiffs` will fit (needs 4 MB) |
| `upload` | Flashes the last `build` (`.build/esp32/`) over USB via `arduino-cli upload` |
| `monitor` | Serial console at 115200 baud (`Ctrl-C` to leave). On Windows this is `serial-log.ps1`, see below |
| `flash-raw` | esptool directly. `--no-reset` / `--wait` for boards whose auto-reset does not work |
| `info --wait` | Same trick for `flash_id`: waits for manual download mode, leaves the chip there |
| `decode` | Pipes a panic backtrace through `xtensa-esp32-elf-addr2line` → `file:line` |
| `debug` | Prints the JTAG recipe (probe wiring, OpenOCD, GDB) |
| `doctor` | Versions + what is missing |

## First time you plug the board in

```bash
node tools/firmware/build.mjs ports     # a new COM port should appear (not just COM1)
node tools/firmware/build.mjs info      # chip + flash size + MAC
node tools/firmware/build.mjs upload
node tools/firmware/build.mjs monitor   # 115200 baud
```

If `ports` shows only `COM1`, the board is not enumerating: try another USB cable
(charge-only cables never enumerate), or install the CP210x / CH340 driver that
matches the module. If `upload` hangs at `Connecting.....`, hold **BOOT**, then
release it once it connects.

With only the ESP32 and nothing else attached, the boot log is (measured):

```
SD card initialization failed!      <- no SD module: no config, no web UI, no WiFi
Connecting to WiFi ................. <- 20 s, empty SSID
FAILED connecting to WiFi
SD card initialization failed!
HTTP server started.
```

That is expected — `ssid`/`password` live in `config.json` **on the SD card**, so the
network only comes up once the card is there.

⚠️ While it runs bare, the firmware still drives GPIO13 (SSR), GPIO18/19 (dimmer) and
GPIO4 (buzzer). With no thermocouple the MAX6675 bus can read 0 °C, which passes the
firmware's `isnan / <0 / >160` guard, so the SSR pin may sit HIGH. Harmless into
nothing, but keep the machine's mains and SSR disconnected until the sensors are in.

## Verified on hardware

A generic DevKit V1 clone (the board this was set up against):

| | |
|---|---|
| Chip | ESP32-D0WDQ6 rev 1.0, dual core, 240 MHz, 40 MHz crystal |
| Flash | **4 MB** — `min_spiffs` is valid |
| USB bridge | Silicon Labs CP210x (`VID_10C4/PID_EA60`) → `COM3` |
| MAC | inspect with `info` |

Three quirks cost real time getting there, all board-side:

1. **The first cable was charge-only.** The board's power LED lit, but Windows saw
   no USB event at all — no driver problem, no COM port, nothing in the device tree.
   A cable that has ever transferred data fixed it.
2. **No working auto-reset.** `arduino-cli upload` and `esptool --before default_reset`
   both fail with `Wrong boot mode detected (0x13)`. Put the board in download mode by
   hand: **hold BOOT, tap EN/RST, release BOOT**. Then:
   ```bash
   node tools/firmware/build.mjs flash-raw --wait   # waits for you, then flashes
   ```
   `--wait` retries the connection forever and does not touch DTR/RTS, so you have as
   long as you like to press the buttons.
3. **`arduino-cli monitor` receives nothing on this board.** It asserts DTR/RTS when it
   opens the port, which on a half-wired reset circuit holds `EN` low: the chip sits in
   reset while the monitor listens. `monitor` therefore uses `serial-log.ps1`, which
   opens the port without touching the modem lines. (`DISCREET_MONITOR_SECONDS=30` to
   capture a fixed window instead of running until Ctrl-C.)

Flashing speed: this board corrupts the upload at 460 800 baud
(`Invalid head of packet (0x65)`). `flash-raw` therefore defaults to 115 200 —
~70 s, but it has never failed. Override with `DISCREET_FLASH_BAUD=460800` if your
link is healthy.

Also: opening the port from *anything* (Arduino IDE's Serial Monitor, a PowerShell/.NET
`SerialPort`) pulses DTR/RTS and resets the chip. The IDE's `serial-monitor` helper
respawns and re-grabs the port, so close that pane before flashing.

## Pinned versions

| | Version | Why pinned |
|---|---|---|
| `arduino-cli` | **1.6.0** | `latest` has served release candidates; `setup` replaces any other version |
| `esp32:esp32` | **2.0.17** | The sketch is written against the 2.x API; 3.x changed enough that a bump deserves its own pass |
| `ArduinoJson` | **6.21.5** | `StaticJsonDocument` is the v6 API used throughout the firmware |
| `NimBLE-Arduino` | **2.5.2** | The sketch uses the 2.x API (`NimBLEScanCallbacks`, `setScanCallbacks`) |
| `HX711 Arduino Library` | **0.7.5** | bogde's `HX711.h`, load cell; only built with `-DLOAD_CELL=1` |
| `Dimmable Light for Arduino` | **1.6.0** | Dimmer + zero-cross |
| `MAX6675 library` | **1.1.2** | Thermocouple |
| `PID` | **1.2.0** | `PID_v1` by Brett Beauregard |
| `ArduinoOTA` | **1.1.1** | jandrassy's OTA |

Every version lives in `build.mjs` (`CLI_VERSION`, `CORE`, `LIBS`). `setup` installs
the pinned version over whatever is there, and `doctor` flags a mismatch.

Override without editing the script:

```bash
DISCREET_FQBN=esp32:esp32:esp32da node tools/firmware/build.mjs build   # different board
DISCREET_CORE=esp32:esp32@3.3.12 node tools/firmware/build.mjs setup   # try a newer core
DISCREET_CLI_VERSION=1.5.0 node tools/firmware/build.mjs setup         # another arduino-cli
DISCREET_PORT=COM5 node tools/firmware/build.mjs upload                # skip auto-detect
DISCREET_FW_HOME=D:/esp-tools node tools/firmware/build.mjs setup      # keep it out of the repo
```

## Debugging

**Today, without a probe:** `upload` + `monitor`, and `decode` for panics. A
backtrace copied off the console becomes file:line via the ELF from the last build.

**With JTAG (ESP-Prog, or a board with built-in USB-JTAG):** `decode`'s sibling
`debug` prints the wiring and the two commands to run — OpenOCD (shipped inside the
ESP32 core, so no extra install) on port 3333, then `xtensa-esp32-elf-gdb` against
`.build/esp32/Discreet.ino.elf` with `mon reset halt` and a breakpoint. Nothing
here needs hardware to be *configured*; it just cannot be exercised until the ESP32
is on the desk.

`arduino-cli`'s own `debug` command needs a `debug.json` that this ESP32 core does
not ship, which is why the recipe uses OpenOCD + GDB directly.

## Partition scheme

`build` defaults to **`min_spiffs`** as a board option:
`esp32:esp32:esp32:PartitionScheme=min_spiffs`.

An ESP32 build does not just need room for the app — the flash is divided into
partitions (`nvs`, two OTA app slots, a data partition, `coredump`), and the scheme
decides how the 4 MB is split. `min_spiffs` takes space away from the SPIFFS data
partition and gives it to the app slots:

| | `default` | `min_spiffs` |
|---|---|---|
| app0 / app1 | 1.25 MB each | **1.88 MB each** |
| spiffs data | 1.38 MB | 0.12 MB |
| nvs / otadata / coredump | unchanged, same offsets | unchanged, same offsets |

Both schemes keep two app slots, so **OTA still works**. SPIFFS is a small
filesystem in the ESP32's own flash; Discreet stores everything on the SD card
instead (the web UI, `config.json`, themes, uploads), so that partition holds
nothing and the space is free. Discreet uses 1.11 MB of app: 89% of the default
slot, **59% of the min_spiffs slot**.

Overrides:

```bash
DISCREET_PARTITION=default node tools/firmware/build.mjs build   # back to 1.2 MB slots
DISCREET_PARTITION=none    node tools/firmware/build.mjs build   # leave the FQBN alone
```

Things to know:

- Changing the scheme rewrites the bootloader + partition table, which only happens
  over **USB** (`upload` flashes bootloader, partition table, `boot_app0` and the app
  every time). OTA updates only ever write the app slot.
- If you build in the **Arduino IDE**, set *Tools → Partition Scheme → "Minimal SPIFFS
  (1.9MB APP with OTA)"* too, or the IDE compile enforces the 1.2 MB limit again.
- `min_spiffs` needs a **4 MB** flash module (a normal WROOM-32 devkit). If your board
  has 2 MB, use `DISCREET_PARTITION=minimal` and expect a tight build.
- Other schemes, for reference: `huge_app` (3 MB app, **no OTA slot**), `no_ota`
  (2 MB app, no OTA), `default_8MB` / `fatflash` (8/16 MB modules only).

## Notes

- The sketch folder is the repo root, so the sketch name (`Discreet.ino`) has to
  keep matching the folder name. The code is in `src/`, which arduino-cli compiles
  recursively; other folders of the repo are not part of the build.
- First `setup` downloads ~1.5 GB (toolchains for xtensa + esptool + openocd). It
  is a one-time cost; `doctor` tells you if it is all there.

## Dimmer flags

`Dimmable Light for Arduino` is configured in its own `.cpp`, so a `#define` in the sketch
never reaches it. `build` passes these as compiler flags (they reach the libraries too):

| Flag | Why |
|---|---|
| `-DNETWORK_FREQ_FIXED_60HZ` | Brazilian mains is 60 Hz; the library defaults to 50 Hz, which shifts the firing angle for a given `pumppower` and cuts the TRIAC below ~45 |
| `-DFILTER_INT_PERIOD` | The dimmer module sends a spurious zero-cross pulse ~530 µs after the real one, about once every 6 half-cycles (measured with `tools/dimmer-test`). Unfiltered, each one restarts the gate timing |

Pass `-DNETWORK_FREQ_FIXED_50HZ` (or any `-DNETWORK_FREQ_*`) to replace the 60 Hz default.
`tools/dimmer-test` gets `-DNETWORK_FREQ_RUNTIME -DMONITOR_FREQUENCY -DFILTER_INT_PERIOD`
instead: it measures the mains frequency and reports it on serial. Built from the Arduino IDE
the flags are missing, and `src/Pump.cpp` prints a compiler warning.
