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
| `autolisten always\|question\|off` | When the microphone opens by itself. `always` (default): hands-free, after every reply and while the board is open; it rests after 2 minutes of silence (tap to wake). `question`: only after Mab Cat asks something. `off`: tap to talk. |
| `bargein on\|off` | Experimental, off by default: talking over Mab Cat stops her (tapping her always does). |
| `config` / `status` | Show settings (token masked) / Wi-Fi, server, session and board state. |
| `mem` | Free memory: internal RAM, DMA and PSRAM (now, lowest since boot, largest block). |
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
| `main/mc_face.c`, `main/mc_ui.c` | The face (full size, and small for the board's top bar), status bar, captions, quiz buttons, "1+2=?" math button, mic level bar, full-screen notices |
| `main/mc_board.c` | Mab Cat's board: writes the problem stroke by stroke, the child writes the answer with a finger, ✓/✗, hints, Yes/No, stars |
| `main/mc_lesson.c` | The lesson board: a lesson step by step, a picture drawn shape by shape, words written in with the key words marked, Back / Again / Next, the questions to tap, ✓/✗, stars and confetti |
| `main/mc_wifi.c`, `main/mc_config.c`, `main/mc_console.c` | Wi-Fi station, NVS settings, USB console commands |
| `components/` | Board drivers from Waveshare's examples (Apache-2.0); see `components/README.md` |
| `test/host/` | Host tests: `./test/host/run.sh [path/to/aivideo]` checks the frame format against the server code |
| `test/host/board_sim/` | The boards on your PC: the real `mc_board.c`, `mc_lesson.c` + `mc_face.c` on LVGL, played against the server code, with screenshots (see its README) |

## Math board

The board opens whenever a problem is being solved: the child says or types one ("what is 7 + 5?", "3 x 4"),
the AI teacher asks a sum, the child says "let's do maths", or taps **1+2=?**. The face turns into a whiteboard with a small Mab Cat
in the top bar. Mab Cat writes the problem ("3 + 4 =") stroke by stroke; the child writes the answer in the
box with a finger and presses **Done** (or just stops for 2.5 s). The robot sends the finger strokes (a few
hundred bytes); the server reads the handwriting and decides; the robot shows ✓ or ✗, counting dots as a
hint, or the answer in green after two tries, and goes on when Mab Cat has finished speaking. Tap the small
face to answer by voice instead; ✕ ends the round (stars, then the face again).
Protocol: aivideo `docs/mabcat/WEBSOCKET_PROTOCOL.md` section 7. The board needs about 30 KB of PSRAM and
reads the touch panel every 10 ms while it is open (33 ms otherwise). Hands-free, the robot keeps listening
on the board (a slim green bar under the problem shows the microphone level): the server ignores the child
reading the problem aloud ("4 plus 3...") and takes "it's 7" or "4 plus 3 is 7" as the answer.

## Lessons on the lesson board

Tap **Learn** (under **1+2=?**) for the next lesson, ask ("teach me about leaves", "next lesson"), or start one
from the teaching console's lesson library with *Teach on: the robot's own screen*. Only lessons from the
curricula assigned to the child are taught. The face moves into the top bar, next to the lesson's name and a
dot for each step. For every step Mab Cat draws a picture shape by shape (sun, plant, leaf, water, abacus, …
38 of them, sent by the server as circles, ellipses, rectangles, polygons, lines and arcs), writes the title and
a few lines word by word with the key words in a yellow highlighter, and says it. About 1.2 s after she has
finished speaking the board goes on by itself (it waits while the child is talking); **Back**, **Again** and
**Next** work any time, ✕ stops the lesson, and tapping the small face lets the child ask a question. The
lesson's questions come on the board as answers to tap (or say), with a ✓ or ✗ stamp, then stars, confetti
and the next lesson. The built-in font is Latin only: for a lesson in Malayalam, Hindi, Tamil, Kannada or
Telugu the board shows the picture and "Mab Cat is saying this in Malayalam", and she says it.
Protocol: aivideo `docs/mabcat/WEBSOCKET_PROTOCOL.md` section 8. The robot tells the server it has the lesson
board (`features: ["board", "teach"]`); older firmware gets the spoken lesson.

## Listening and barge-in

Hands-free (`autolisten always`, the default) the microphone opens after every reply and stays open; the
server's voice detector splits what the child says into utterances. It rests after 2 minutes with nobody
talking; tap Mab Cat to wake it, or tap while it listens to pause it.

Audio is half duplex: the microphone stream is off while Mab Cat speaks, so the server never hears her own
voice. Tapping her while she speaks always stops her and listens (touch barge-in). Voice barge-in
(`bargein on`) is experimental: this board gives no echo reference we can rely on (ES7210 with two mics, the
speaker centimetres away), so while she speaks the robot compares the mic level with the level of what it
is playing, learns how loud her echo is, and stops her only when the mic is clearly louder for 0.3 s; the
child's first words are kept and sent. Speak up, close to the robot; turn it off if she stops by herself.
Both codecs share one I2S bus, so speaker and microphone both run at 16 kHz (the firmware asks the server
for 16 kHz TTS).

## Known limits (next milestones, see `../docs/STEP_BY_STEP.md`)

* Captions and the lesson board use the built-in Latin font. Malayalam, Hindi, Tamil, etc. show "(Mab Cat is
  speaking Malayalam)" until server-rendered caption images (or an Indic font) are added.
* No camera: the Waveshare 4.3C has no camera connector free (the RGB screen uses those pins).
* Illustrations made on the server (`media_ready`) are not shown on the robot; it draws its own pictures.
* No over-the-air update yet (the partition table already has two 6 MB app slots for it).
* Setup needs the USB cable (no phone/Bluetooth provisioning yet).
