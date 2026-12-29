# Discreet ☕

An open-source ESP32-based espresso machine controller with PID temperature control, pressure profiling, pre-infusion, and a web UI served directly from an SD card. Designed on the Gaggia Classic Pro but compatible with any single boiler machine.

Join the discord - discreetcoffee.co.uk

---

## Features

- **PID temperature control** — tunable Kp, Ki, Kd with SSR output
- **Pressure profiling** — closed-loop pump control via a dimmer module, targeting user-defined bar setpoints
- **Pre-infusion** — configurable pre-infusion time at a lower pressure before ramping to full pressure
- **Bloom time** — configurable bloom/pause phase
- **Shot profiles** — up to 15 phases of pressure, flow, pump power or pause, each until a time, weight, pressure, flow or temperature condition, edited as blocks in a page of their own (see [Shot profiles](#shot-profiles))
- **Shot history and replay** — every shot is saved with the recipe or profile that ran; the app can arm any saved shot to run again with exactly those parameters (see [Replaying a shot](#replaying-a-shot))
- **Web UI** — served from SD card, accessible via browser on your local network at `http://discreet.local`
- **Live data** — real-time temperature, pressure, shot timer, and pump power
- **Theme support** — swap CSS themes from the UI without reflashing
- **OTA updates** — update firmware over Wi-Fi via Arduino OTA
- **Buzzer feedback** — audible alerts on boot and error states

---

## Hardware

| Component | Details |
|---|---|
| Microcontroller | ESP32 |
| Temperature sensor | MAX6675 thermocouple |
| Pressure sensor | Analog (0–12 bar), GPIO 34 |
| Heater control | SSR (Solid State Relay), GPIO 13 |
| Pump control | Dimmable light / TRIAC dimmer, GPIO 18/19 |
| Storage | SD card via SPI |
| Buzzer | GPIO 4 |

### Pin Reference

| Function | GPIO |
|---|---|
| SD CS | 32 |
| SD MOSI | 25 |
| SD MISO | 26 |
| SD SCK | 33 |
| SSR (heater) | 13 |
| Dimmer sync | 19 |
| Dimmer output | 18 |
| Thermocouple CS | 22 |
| Thermocouple CLK | 23 |
| Thermocouple DO | 21 |
| Pressure sensor | 34 |
| Buzzer | 4 |

---

## Software Dependencies

- [Arduino ESP32](https://github.com/espressif/arduino-esp32)
- [dimmable_light](https://github.com/fabianoriccardi/dimmable-light)
- [MAX6675 library](https://github.com/adafruit/MAX6675-library)
- [PID_v1](https://github.com/br3ttb/Arduino-PID-Library)
- [ArduinoJson](https://arduinojson.org/)
- [ArduinoOTA](https://github.com/jandrassy/ArduinoOTA)
- ESPmDNS (bundled with ESP32 Arduino core)

---

## Getting Started

### 1. SD Card Setup

Format the SD card as FAT32 and create a `config.json` file in the root:

```json
{
  "ssid": "your_wifi_name",
  "password": "your_wifi_password"
}
```

Place your web UI files (`index.html`, `global.css`, JS files etc.) in the root of the SD card.

### 2. Flash the Firmware

**Arduino IDE / PlatformIO:** open `Discreet.ino`, select your ESP32 board, set
*Tools → Partition Scheme → Minimal SPIFFS (1.9MB APP with OTA)*, and flash. The
firmware already uses ~89% of the default 1.2 MB app partition.

`Discreet.ino` holds only the boot order and the main loop. The firmware itself is in
`src/`, one `.h`/`.cpp` pair per part of the machine (`Heater`, `Pump`, `Shot`, `Steam`,
`BleScale`, `LoadCell`, `ConfigFile`, `WifiLink`, `WebUi`, `Diagnostics`), with the GPIOs in
`src/Pins.h` and the `-D` build switches in `src/BuildOptions.h`. The Arduino IDE and
`arduino-cli` compile everything under `src/` on their own.

**Command line (no IDE):** `tools/firmware/` installs pinned versions of `arduino-cli`,
the ESP32 core and the libraries, then builds and flashes:

```bash
node tools/firmware/build.mjs setup     # one time, ~1.5 GB of toolchain in .tools/
node tools/firmware/build.mjs build     # -> .build/esp32/
node tools/firmware/build.mjs upload    # auto-detects the board
node tools/firmware/build.mjs monitor   # serial console
```

Details, board quirks and the partition note: [tools/firmware/README.md](tools/firmware/README.md).

### 3. Access the UI

Once booted and connected to Wi-Fi, open a browser and navigate to:

```
http://discreet.local
```

Or use the IP address printed to the serial monitor.

---

## Shot profiles

A profile replaces the classic recipe (pre-infusion, bloom, extraction) with up to
15 phases. Each phase holds a pressure, a flow, a pump power or a pause, flat or
along a curve (linear, ease, bell) over time or weight, until one of up to 4 exit
conditions: phase or shot time, weight, % of the target weight, pressure, flow or
temperature. The weight cut-off (target − offset) still ends any shot.
Flow and volume come from the scale (g ≈ ml): flow reads 0 until coffee drips.

### Opening the editor

The editor is a single file, [profile-editor/index.html](profile-editor/index.html).
It is not in the SD card's files: open it in a browser or upload it yourself.

- **On the PC:** open the file in a browser (double-click it, or drag it into a
  window). The box at the top holds the machine's address, `discreet.local` (use
  the IP from `/log` if that does not resolve). *Carregar da máquina* reads the
  profiles on the SD card; *Enviar para a máquina* saves them there.
- **Syncing:** the editor syncs one profile at a time: *Carregar* pulls only the profiles
  it lacks, *Enviar* sends only the ones that changed, and a profile deleted offline is
  deleted on the machine at the next *Enviar*. Tap a profile's name in the list to rename it.
- **In the Android app:** the *Profiles* tab carries its own copy of the file
  (`assets/profile-editor.html` in the app), so it opens with the machine off too.
  Edits stay on the phone; *Carregar* and *Enviar* need the app connected to the
  machine. Copy the file there again after changing it here.
- **From the machine:** copy the file as `profiles.html` (not `index.html`, that
  name is the classic page) and upload it on the *Arquivos* page (`/upload.html`);
  it is then at `/profiles.html` on the machine's address. Opened that way it always
  talks to that machine, and loads its profiles unless this browser has edits not
  sent yet.
- **Not from an `https://` host** (GitHub Pages and the like): the browser blocks
  an https page from calling the machine's `http://`. Only *Abrir JSON* / *Baixar
  JSON* would work.

Edits are kept in the browser between visits, but reach the machine only with
*Enviar para a máquina*. Then pick the profile on the brew screen (the *Profile*
card); *Receita clássica* goes back to the classic recipe. The choice is kept in
`config.json` (`"profileId"`) for the next boot.

The machine keeps one file per profile in `/profiles/` on the SD card,
`/profiles/<id>.json`, where `id` is 8 lowercase hex characters made by the editor and
also kept inside the file with `"name"` and `"updated"`. A card from an older firmware,
with every profile in one `/profiles.json`, is split into `/profiles/` on the first boot
and the old file is kept as `/profiles.json.bak`.

The file format is documented at the top of [src/ProfileStore.h](src/ProfileStore.h); the
phase logic is [src/ProfileEngine.h](src/ProfileEngine.h), tested on the PC with
`g++ -std=c++17 -Isrc tools/profile-test/test.cpp -o /tmp/pt && /tmp/pt`.
The heat pulses and flow heat ([src/HeatPulse.h](src/HeatPulse.h)) are tested the same way with
`g++ -std=c++17 -Isrc tools/heat-pulse-test/test.cpp -o /tmp/hp && /tmp/hp`.

---

## Replaying a shot

Every shot file in `/shots/` stores what ran: the recipe, plus `profileDoc` (the whole
profile, when one ran) and a `pt` column (the pump pressure target at each sample, `null`
where there was none). Weights are written with one decimal. A manual-pressure shot is
replayed from its `pt` column. A shot started by a replay also carries `replayOf` (the
original shot's id) and `replayLabel`.

`POST /replay` arms one saved shot's parameters for the **next shot only**. The body is a
JSON object with `of` (the original shot's id, a whole number, required), `label` (optional,
cut to 31 bytes; without it the machine shows `#<of>`), `recipe` (required: `brewTemp`,
`pressure`, `preinfusion`, `prePressure`, `bloom`, `targetWeight`, `weightOffset`;
`pressure`, `preinfusion`, `prePressure` and `bloom` whole numbers), and at most one of
`profileDoc` (a profile in the `/profiles/<id>.json` format) or `manualTrace`
(`[[t s, bar], …]`, times strictly increasing, bar 0-9, up to 1200 points). There is no mode
field: a profile means a profile replay, a trace a manual replay, neither a classic one.
`GET /replay?cancel=1` disarms it. Both are refused with 409 during a shot, and a body that
does not check out arms nothing (400).

While armed, the web panel shows a banner and the heater follows the replay's temperature.
A shot long enough to be recorded uses the replay up and the temperature goes back to the
brew screen's. A run shorter than 5 s (a group flush, which is not saved as a shot) leaves
the replay armed, temperature included. The armed replay is kept in RAM only:
`GET /replay?cancel=1` or a reboot disarms it. A replay never changes the brew screen's
recipe, the selected profile, manual mode or the list of profiles, and heat pulses, PID, the
weight cut-off's settings and the scale are not part of it.

The machine follows a `manualTrace` by linear interpolation between its points, uses the
first point's bar before the first point, and stops following it after the last. The app
builds the trace from the shot's `pt` column and, where the recording has no target (a gap),
writes a point that holds the last target until the gap ends, so the gap keeps the last
target instead of ramping across it.

Shot names are not stored on the machine: the Android app keeps them on the phone.

---

## Configuration

Key variables at the top of the sketch you may want to adjust:

| Variable | Default | Description |
|---|---|---|
| `setpoint` | `102` | Target boiler temp (°C). Includes offset. |
| `offset` | `9` | Probe offset. If you ask for 93°C, set offset so `setpoint - offset = 93`. |
| `pressuresetpoint` | `9` | Target brew pressure (bar) |
| `PrePressureSetpoint` | `3` | Pre-infusion pressure (bar) |
| `preinftime` | `8000` | Pre-infusion duration (ms) |
| `Kp / Ki / Kd` | `48 / 8 / 50` | PID tuning values |
| `heatPulseStartSecs` | `1` | Seconds of full heat when a shot starts |
| `heatPulseExtractionSecs` | `2` | Seconds of full heat when extraction starts. In a profile, extraction is the first phase that can go above 4 bar |
| `heatPulseLeadSecs` | `0` | Seconds before the end of pre-infusion or bloom that the extraction pulse starts |
| `heatFlowPercent` | `80` | Extra heat that follows the flow measured by the scale. 100 is all it takes to warm the water replacing what went into the cup |

### Temperature Offset

The probe sits outside the boiler, so there's a difference between boiler temp and actual output temp. Tune the `offset` variable to compensate. If you request 93°C and your puck temp is off, adjust accordingly.

---

## Wi-Fi e Bluetooth

Por padrão (`"bluetoothOnlyAfterS": 0`) a máquina usa só Wi-Fi, o tempo todo, sem economia de energia no Wi-Fi. O Bluetooth liga apenas para procurar a balança: 10 minutos depois de ligar a máquina, ou antes pelo botão de busca da página.

Na página de configuração, **Switch to Bluetooth only after (s)** (`bluetoothOnlyAfterS` no `config.json`) troca o Wi-Fi pelo Bluetooth do celular depois de X segundos:

- **Só vale depois de religar.** O valor é lido no boot; salvar outro valor não muda nada até desligar e ligar a máquina.
- **Mínimo de 60 s.** `0`, valor negativo ou chave ausente = desligado. De 1 a 59 vale como 60: o Wi-Fi depois de ligar a máquina é o que garante uma gravação OTA mesmo que o Bluetooth dê problema. O máximo é 1000000 s. Um valor que não é inteiro é recusado pelo `/saveConfig` com 400.
- **Nos primeiros X segundos** o Wi-Fi funciona como sempre. A contagem regressiva aparece só no JSON de `/getValues` (`wifiOffInS`), não na página de status.
- **Em X segundos** o Wi-Fi desliga, mesmo com a página aberta (uma gravação OTA em andamento termina antes), e a máquina passa a aparecer por Bluetooth para o celular. A máquina continua aquecendo normalmente.
- **Se o Bluetooth não ligar**, o Wi-Fi continua ligado. Se o anúncio só começar mais tarde, a troca termina nesse momento: o Wi-Fi desliga e os 10 minutos de pareamento contam daí. Se o Bluetooth falhar de vez, o Wi-Fi fica ligado até religar a máquina.
- **Balança.** Com a opção ligada, a busca da balança começa em X segundos ou em 10 minutos, o que vier primeiro (ou antes, pelo botão de busca da página).
- **Wi-Fi para OTA.** Depois da troca, `GET /wifi?on=1` por Bluetooth reinicia a máquina com o Wi-Fi ligado e o Bluetooth desligado, porque os dois não cabem juntos na memória. Ela responde `{"wifiOffInS": X}` antes de reiniciar e volta ao Bluetooth depois dos mesmos X segundos (o pareamento abre de novo). Durante um shot responde 409. Pelo HTTP essa rota responde 403.

Antigas chaves `blePhone` e `wifiWindowOnly` que tenham ficado no `config.json` são ignoradas.

---

## Bluetooth

Com `bluetoothOnlyAfterS` ligado, depois da troca a máquina aparece por Bluetooth com o nome `Discreet`. Pelo celular (ou pelo cliente de teste do PC) dá para fazer as mesmas requisições do HTTP (`/getValues`, `/profiles`, `/logData`…) e receber um pacote ao vivo com temperatura, pressão, peso e estado da extração. A balança continua sendo tratada como antes; o Bluetooth do celular convive com ela.

- **Pareamento só nos 10 minutos depois da troca.** O celular pode parear durante 10 minutos a partir do momento em que o Wi-Fi desliga (X segundos depois de ligar a máquina). Passou disso, celulares novos são recusados e desconectados. Um celular que já pareou continua conectando normalmente depois da janela.
- **Para parear de novo** (celular novo, ou um que perdeu o pareamento, por exemplo depois de "esquecer dispositivo"): desligue e ligue a máquina e pareie nos 10 minutos depois da troca. Se o celular guardou um pareamento antigo, esqueça o `Discreet` nas configurações de Bluetooth antes.
- **Três pareamentos guardados:** a balança e dois celulares. Um terceiro celular que pareia apaga o celular mais antigo; a balança nunca é apagada.
- **Um celular por vez.** Com um celular conectado a máquina continua anunciando, então outro celular ainda vê o `Discreet`, mas é desconectado logo ao conectar, até o primeiro sair. Uma conexão sem criptografia é derrubada depois de 30 s.
- **O mesmo celular pode reconectar** enquanto a conexão antiga dele ainda não caiu: a nova substitui a antiga quando estiver criptografada e pareada. "O mesmo" quer dizer o mesmo endereço Bluetooth no ar; um celular que trocou o endereço aleatório conta como outro. O anúncio só para enquanto as duas conexões existem.
- **Pareamento recusado fora da janela:** o celular é derrubado logo ao conectar durante 60 s, e cada nova tentativa recomeça os 60 s.

### Cliente de teste no PC

`tools/ble-test/client.py` usa Python 3 e [`bleak`](https://github.com/hbldh/bleak) (`pip install bleak`). Sem `--address` ele procura pelo UUID do serviço.

```bash
python3 tools/ble-test/client.py selftest                       # teste offline, sem bleak
python3 tools/ble-test/client.py req GET /getValues
python3 tools/ble-test/client.py req GET /logData                  # status, tipo e cabeçalhos no stderr
python3 tools/ble-test/client.py -o perfil.json req GET /profiles
python3 tools/ble-test/client.py req POST /saveConfig corpo.json
python3 tools/ble-test/client.py req --live GET /logData         # ao vivo no stderr durante a resposta, com taxa e maior intervalo
python3 tools/ble-test/client.py live --count 50                # pacotes decodificados, com taxa em Hz
python3 tools/ble-test/client.py wifi                           # /wifi?on=1
python3 tools/ble-test/client.py --address AA:BB:CC:DD:EE:FF req GET /getValues
```

O `req` escreve o corpo da resposta no stdout (ou em `-o arquivo`) e imprime o status, o tipo, os cabeçalhos e o MTU negociado no stderr. O `--timeout` (10 s) conta a partir do último pedaço recebido, então respostas longas não estouram. O primeiro pareamento acontece na primeira escrita; faça isso dentro dos 10 minutos depois da troca.

### Protocolo

Para quem for escrever o app. A fonte de verdade é `src/BleProtocol.h` (quadros e pacote ao vivo), `src/BlePolicy.h` e `src/BleLink.cpp`.

- **UUIDs.** Serviço `d15c0001-7e57-4b1d-9a3c-5e2f8a6b4c01`. Características com o mesmo sufixo: requisição `d15c0002-…` (escrita), resposta `d15c0003-…` (notify, criptografada), ao vivo `d15c0004-…` (notify, criptografada).
- **Quadro.** Cabeçalho de 4 bytes little-endian: `id` (u16) e `seq` (u16, bit 15 = último pedaço, bits 0–14 = índice do pedaço, começando em 0), depois o pedaço do texto. Os pedaços vão em ordem; pedaço fora de ordem, `id` novo no meio de outra requisição ou 5 s sem pedaço descartam a requisição parcial (resposta `400`).
- **Requisição.** Texto `MÉTODO caminho?args\n` seguido do corpo, no máximo 49152 bytes, uma requisição por vez. Fique bem abaixo desse limite: a placa não tem PSRAM e monta a requisição inteira na memória (uma requisição grande pode receber `503 busy`). O `id` identifica a resposta; incremente a cada requisição.
- **Resposta.** Texto `<status> <tipo>\n`, zero ou mais linhas `Nome: valor\n` (por exemplo `X-Log-*` em `/logData`), uma linha em branco e o corpo. Assine as notificações da resposta antes de enviar a requisição.
- **Contrato do cliente.** Uma requisição em andamento por vez: só envie a próxima depois do último pedaço da resposta anterior (ou do erro). Escreva todos os quadros com resposta. Peça MTU 247 antes de leituras grandes. Mantenha as requisições bem abaixo de 48 KB.
- **Escrever sempre com resposta** (write with response), em todos os quadros: a fila da placa não tem controle de fluxo, e a primeira escrita com resposta (ou assinar uma característica criptografada) é o que faz o Android e o BlueZ começarem o pareamento.
- **Ver o anúncio não quer dizer que a máquina está livre.** Se a conexão cair logo ao conectar, há outro celular conectado ou o pareamento foi recusado: espere mais de 60 s entre as tentativas.
- **MTU.** Peça MTU 247 logo depois de conectar. Cada pedaço da resposta leva `MTU − 3 − 4` bytes de dados (240 com MTU 247); use a mesma conta para dividir as requisições.
- **Pacote ao vivo v1.** 24 bytes little-endian, 5 Hz parado e 20 Hz com extração:

| byte | campo |
|---|---|
| 0 | versão = 1 |
| 1 | flags: b0 extraindo, b1 bomba rodando, b2 vapor, b3 manual, b4 balança com peso válido, b5 perfil ativo, b6 replay armado, b7 Wi-Fi conectado |
| 2–3 | contador de mudanças (u16): muda quando receita, perfil, config ou modo mudam; releia o que o app guarda |
| 4–5 | temperatura ×10 (i16, °C), `0x8000` (−32768) = inválida (falha da sonda) |
| 6–7 | alvo de temperatura ×10 (i16), `0x8000` = inválido |
| 8–9 | pressão ×100 (u16, bar) |
| 10–11 | alvo de pressão ×100 (u16), `0xFFFF` = nenhum |
| 12–13 | peso ×10 (i16, g) |
| 14–17 | tempo de extração (u32, ms) |
| 18 | fase (i8), `-1` = nenhuma |
| 19 | potência da bomba (u8, 0–100 %), `0` com a bomba parada |
| 20 | bar do dial manual ×10 (u8) |
| 21 | bateria da balança (u8), `255` = desconhecida |
| 22–23 | segundos até o Wi-Fi desligar (u16), `0xFFFF` = Wi-Fi desligado ou sem prazo |

---

## OTA Updates

Firmware can be updated over Wi-Fi using Arduino OTA:

- **Hostname:** `Discreet`
- **Password:** `Discreet`

---

## API Endpoints

The ESP32 runs a local web server with the following endpoints:

| Endpoint | Method | Description |
|---|---|---|
| `/getValues` | GET | Returns JSON of all live values |
| `/adjust` | GET | Adjust a variable: `?var=setpoint&val=1` |
| `/pressure` | GET | Returns current pressure as plain text |
| `/listFiles` | GET | Lists files on SD card |
| `/upload` | POST | Upload a file to SD card |
| `/delete` | GET | Delete a file: `?name=filename` |
| `/applyTheme` | GET | Apply a theme: `?name=theme.css` |
| `/getCurrentTheme` | GET | Returns the currently active theme name |
| `/profiles` | GET | `{"active":"<id>","profiles":[{"id","name","updated"},…]}` (cross-origin allowed, like the other profile routes) |
| `/replay` | POST | Arm one shot's parameters for the next shot only (see [Replaying a shot](#replaying-a-shot)); 400 if the body is invalid, 409 during a shot |
| `/replay` | GET | `?cancel=1` disarms the replay |
| `/profile` | GET | One profile's file: `?id=0a1b2c3d` |
| `/profile` | POST | Save one profile (body = the profile, with `id`, `name` and `updated`); checked first, refused during a shot |
| `/deleteProfile` | GET | Delete a profile: `?id=0a1b2c3d`; if it was the selected one, back to the classic recipe. Refused during a shot |
| `/selectProfile` | GET | Use a profile for the next shots: `?id=0a1b2c3d` (empty = classic recipe). Refused during a shot |

### Adjustable Variables via `/adjust`

| `var` | `val` | Description |
|---|---|---|
| `setpoint` | ±int | Nudge target temperature |
| `pressuresetpoint` | ±int | Nudge target pressure |
| `preinftime` | ±int | Nudge pre-infusion time (ms) |
| `bloomtime` | ±int | Nudge bloom time (ms) |
| `steam` | — | Switch to steam mode (150°C) |
| `stopsteam` | — | Return to brew mode (102°C) |
| `Pause` | — | Cut pump power |
| `Resume` | — | Restore pump power |

### Steam from the machine

Flip the pump switch on, off and on again within 1 second and leave it on: one long beep, and the machine is in steam mode. Three beeps mean the boiler is hot; from then on the pump refills it in short pulses while the wand is open. Switch the pump off to go back to brew mode: two short beeps after 1 second. Steam turned on from the app or the web page also ends when the pump is switched on and then off.

The gesture ([src/SteamSwitch.h](src/SteamSwitch.h)) is tested on the PC with
`g++ -std=c++17 -Isrc tools/steam-switch-test/test.cpp -o /tmp/ss && /tmp/ss`.

---

## Notes

- The SD card and WiFi share SPI and conflict on init. The sketch intentionally initialises the SD card twice — once before WiFi to read `config.json`, and again after WiFi connects. This is a known ESP32 SPI/WiFi interaction and is handled in the setup routine.
- Pressure is only read during an active shot (AC detected). At idle, pressure reads as 0.
- The pressure sensor reads 0 for the first 500ms of a shot to allow initial pressure transients to settle.

---

## License

This project is licensed under the [GNU General Public License v3.0](LICENSE).

You are free to use, modify, and distribute this project, but any derivative work must also be released under GPL v3.
