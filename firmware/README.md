# MabCat firmware

Firmware for the **Waveshare ESP32-S3-Touch-LCD-4.3C** (ESP32-S3, 16 MB flash, 8 MB PSRAM, 800×480 touch
screen, ES8311 speaker codec, ES7210 microphones). It turns the board into Mab Cat, the AI teacher robot for
the MabixAI server (repo `praveendavisios/aivideo`).

What it does:
* the cat face (a port of the dashboard's `robot.js`) with all 9 expressions the server sends
* tap the face to talk; it streams the microphone to the server, which does speech-to-text, the AI teacher
  and text-to-speech; then it plays the teacher's voice
* quiz answers as touch buttons, captions, lesson and score status
* setup over the USB cable (no passwords or tokens in the source code)

It speaks the server's existing protocol (`docs/mabcat/WEBSOCKET_PROTOCOL.md` in aivideo), the same flow as
`mabixai/esp32-firmware/device_simulator.py`.

## Build and flash

Needs ESP-IDF 5.5 (5.3 or newer works). The first build downloads LVGL 9.2.0, esp_codec_dev and
esp_websocket_client from components.espressif.com (see `main/idf_component.yml`).

```bash
. ~/esp/esp-idf/export.sh
```

```bash
cd ~/Projects/robotics/mabcat/firmware
```

```bash
idf.py set-target esp32s3
```

```bash
idf.py build
```

```bash
idf.py -p /dev/ttyACM0 flash monitor
```

Leave the monitor with `Ctrl+]`. If flashing cannot connect: hold **BOOT**, press **RESET**, release **BOOT**,
then flash again.

## Set it up (USB console)

In `idf.py monitor`, type `help` at the `mabcat>` prompt. The usual first setup:

```
wifi "My WiFi name" mypassword
server 192.168.1.50 8000
device mabcat-001 mcd_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx
reboot
```

| Command | What it does |
|---|---|
| `wifi <ssid> [password]` | Wi-Fi network (2.4 GHz only). Use quotes for names with spaces. |
| `server <host> [port]` | MabixAI server: your PC's LAN IP, not `127.0.0.1` / `0.0.0.0`. Default port 8000. |
| `tls on\|off` | `wss://` with certificate check (for an internet server behind HTTPS), or `ws://` on your LAN. |
| `device <id> <token>` | Device id and token from the portal (RoboCat devices > Register). |
| `student <id\|linked>` | Teach a specific student, or the one linked to this robot in the portal (default). |
| `lang <code>` | Speech language hint: `auto` (default), `en`, `ml`, `hi`, `ta`, `kn`, ... |
| `volume <0-100>` | Speaker volume (applied at once). |
| `micgain <0-37>` | Microphone gain in dB (after reboot). |
| `autolisten on\|off` | Start listening by itself after Mab Cat asks a question. |
| `config` / `status` | Show settings (token masked) / Wi-Fi, server and session state. |
| `reboot` / `factory-reset yes` | Restart / erase all MabCat settings. |

Settings are stored in NVS (namespace `mabcat`) and survive reflashing. Only the device token is stored,
never a dashboard password or admin key; if a robot is lost, rotate or delete its token in the portal.

## Source layout

| Path | |
|---|---|
| `main/app_main.c` | Board bring-up in Waveshare's order (I2C, IO expander, touch, RGB LCD, LVGL), then `mc_app_start()` |
| `main/mc_app.c` | State machine: Wi-Fi → server → auth → session; handles every server message; tap-to-talk |
| `main/mc_ws.c` | WebSocket client (reconnects, reassembles fragmented messages into PSRAM) |
| `main/mc_proto.c` | 12-byte binary audio frame header `"MC" ver kind stream_id seq` (same as server `protocol.py`) |
| `main/mc_audio.c` | Speaker playback (1 MB PSRAM buffer, 300 ms prebuffer) and 16 kHz mono mic capture in 100 ms frames |
| `main/mc_face.c`, `main/mc_ui.c` | The face, status bar, captions, quiz buttons, mic level bar, full-screen notices |
| `main/mc_wifi.c`, `main/mc_config.c`, `main/mc_console.c` | Wi-Fi station, NVS settings, USB console commands |
| `components/` | Board drivers from Waveshare's examples (Apache-2.0); see `components/README.md` |
| `test/host/` | Host tests: `./test/host/run.sh [path/to/aivideo]` checks the frame format against the server code |

Audio is half duplex: the microphone is off while Mab Cat speaks, so it never hears itself. Both codecs share
one I2S bus, so speaker and microphone both run at 16 kHz (the firmware asks the server for 16 kHz TTS).

## Known limits (next milestones, see `../docs/STEP_BY_STEP.md`)

* Captions use the built-in Latin font. Malayalam, Hindi, Tamil, etc. show "(Mab Cat is speaking Malayalam)"
  until server-rendered caption images (or an Indic font) are added.
* No over-the-air update yet (the partition table already has two 6 MB app slots for it).
* Setup needs the USB cable (no phone/Bluetooth provisioning yet).
