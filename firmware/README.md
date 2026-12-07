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
| `autolisten always\|question\|off` | When the microphone opens by itself. `always` (default): hands-free, after every reply and while the board is open; after 2 minutes of silence she rests and wakes on "Hey Mab Cat" (or a tap). `question`: only after Mab Cat asks something. `off`: tap to talk. |
| `bargein on\|off` | Off by default: talking over Mab Cat stops her (tapping her always does). It was on, but on some robots it mistook her own voice for the child, stopped her mid-sentence and sent her own words to the server. Turn it on only after checking the `barge-in:` log numbers. |
| `config` / `status` | Show settings (token masked) / Wi-Fi, server, session, board, standby and echo canceller (delay, dB removed, CPU time). |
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
| `main/mc_audio.c` | Speaker playback (1 MB PSRAM buffer, 300 ms prebuffer, the speaker clock never stops) and 16 kHz mono mic capture in 100 ms frames, echo-cancelled; barge-in and standby events |
| `main/mc_aec.c` | Echo canceller (bulk delay by cross-correlation + 256-tap NLMS, double-talk freeze), barge-in detector and standby voice gate; plain C, host-tested |
| `main/mc_face.c`, `main/mc_ui.c` | The face (full size, and small for the board's top bar), status bar, captions, quiz buttons, mic level bar, full-screen notices |
| `main/mc_board.c` | Mab Cat's board: writes the problem stroke by stroke, the child writes the answer with a finger, ✓/✗, hints, Yes/No, stars |
| `main/mc_lesson.c` | The lesson board: a lesson step by step, a picture drawn shape by shape, words written in with the key words marked, Back / Again / Next, the questions to tap, ✓/✗, stars and confetti |
| `main/mc_wifi.c`, `main/mc_config.c`, `main/mc_console.c` | Wi-Fi station, NVS settings, USB console commands |
| `components/` | Board drivers from Waveshare's examples (Apache-2.0); see `components/README.md` |
| `test/host/` | Host tests: `./test/host/run.sh [path/to/aivideo]` checks the frame format against the server code and runs the echo canceller test (simulated voices, echo path, a child talking over her) |
| `test/host/board_sim/` | The boards on your PC: the real `mc_board.c`, `mc_lesson.c` + `mc_face.c` on LVGL, played against the server code, with screenshots (see its README) |

## Math board

The board opens whenever a problem is being solved: the child says or types one ("what is 7 + 5?", "3 x 4"),
the AI teacher asks a sum, or the child says "let's do maths". The face turns into a whiteboard with a small Mab Cat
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

The face screen has no buttons: Mab Cat is spoken to. Ask for a lesson ("teach me about leaves", "next
lesson", in any launch language), or start one from the teaching console's lesson library with *Teach on: the robot's own screen*. Only lessons from the
curricula assigned to the child are taught. The face moves into the top bar, next to the lesson's name and a
dot for each step. For every step Mab Cat draws a picture shape by shape (sun, plant, leaf, water, abacus, …
38 of them, sent by the server as circles, ellipses, rectangles, polygons, lines and arcs), writes the title and
a few lines word by word with the key words in a yellow highlighter, and says it. About 1.2 s after she has
finished speaking the board goes on by itself (it waits while the child is talking); **Back**, **Again** and
**Next** work any time, ✕ stops the lesson, and tapping the small face lets the child ask a question. The
lesson's questions come on the board as answers to tap (or say), with a ✓ or ✗ stamp, then stars, confetti
and the next lesson. The built-in font is Latin only: for a lesson in Malayalam, Hindi, Tamil, Kannada or
Telugu the board shows the picture and "Mab Cat is saying this in Malayalam", and she says it.

Every step has a picture, even when the curriculum has none: the step's own drawing and up to two more that
its words name, with arrows when one makes or turns into the other (leaf → plant, sun). When it is drawn,
the parts move on their own (bob, sway, pulse). Tapping a part makes it jump and shows its name, and Mab
Cat says what it is. A finger moved over the picture draws on it in ink. Two steps are added before the
recap:

* **Find it** ("Tap the plant") — three drawings; she says right or wrong (✓ / ✗), and after two misses she
  shows the right one and goes on.
* **Draw it** — the drawing shown pale to copy, 5 pens, **Clear** and **Done**. The drawing goes to the
  server, kept with the session for parents and teachers.

**Lesson or worksheet.** When the child says hello, Mab Cat asks "Shall we start a lesson, or do a worksheet?"
and names today's lesson. "Yes" or "lesson" starts it; "worksheet" (or "practice", "test me", in any launch
language) puts a purple **Worksheet** card on the board and asks up to 8 questions from the curriculum on the
last lesson the child learned. Every question has a moving picture (a tap only makes a part jump — no name,
it could give the answer away). When the child gets one wrong or says "I don't know", she does not tell the
answer; she helps step by step under the question: a **hint** ("Take your time" — "I don't know" in any of the
six languages skips it and she teaches straight away), then her **rough sheet** over the picture card — a small
example from the curriculum (a smaller sum from it, or the book's own worked example) written line by line,
ending "Your turn: 7 + 5 = ?" — then **Step by step**: the child's *own* question worked out together on the
paper, one small question at a time ("What comes after 7?", or for words "Sunlight, ___"); each step the child
says stays written, the next one is added, and at the end they say the whole answer. Then **Let's learn it
again** (the lesson's own step and its picture), and only last **Let's solve it together**. Questions come only
from the curriculum (the approved plan, else the book's own questions and answers). "Hmm, let me think" is not
a try: Mab Cat says "Take your time, I'm listening", and waits longer for a child to finish talking while a
question is open (server `MABCAT_VAD_THINK_SECS`).

**The board waits for the child.** The lesson board's step timer never moves on while the child is talking or
Mab Cat is thinking about what they said: after her answer the child gets 3 s more, a step that asks something
waits 8 s for an answer, and with a slow voice server a step waits up to 45 s for her voice. If the Wi-Fi drops
in the middle of a lesson or worksheet, the robot connects again and carries on from the same step or question —
no new greeting or introduction (server `MABCAT_REJOIN_MINUTES`, 10).

**Rough sheet on the maths board.** Stuck on a sum, the child gets the counting dots first ("I don't know"
skips them), then the rough sheet over the left of the board (a smaller sum from the same curriculum, worked out
line by line) with a **My turn** button that puts it away. Still stuck: **Step by step** — their own sum on
the paper, one small question at a time ("What comes after 7?"); the child says or writes each step in the
answer box, gets ✓ or "think again", and the paper fills in line by line until they say the whole sum
themselves. Only after every step is the answer shown in green. Sums made up for the fun corner never become
examples.

**Fun corner.** A child with no curriculum assigned yet gets games instead of lessons: "Shall we do some
sums, or play What is this?". Sums open the maths board with sums for the child's age; "What is this?" shows
an orange **Fun corner** card, then 5 moving pictures with three names to tap or say (in any launch
language), a clue when stuck ("it starts with c"), and stars at the end. Once a parent or teacher assigns a
curriculum, Mab Cat teaches only from it again.

The pictures and the ink are kept in PSRAM. Protocol: aivideo `docs/mabcat/WEBSOCKET_PROTOCOL.md` section 8. The robot tells the server it has the lesson
board (`features: ["board", "teach"]`); older firmware gets the spoken lesson.

## Listening, barge-in and standby

Hands-free (`autolisten always`, the default) the microphone opens after every reply and stays open; the
server's voice detector splits what the child says into utterances.

**Standby and "Hey Mab Cat".** After 2 minutes with nobody talking she rests (sleepy face, "Resting - say
"Hey Mab Cat" or tap me") and tells the server `{"type":"standby","on":true}`. The microphone stream stays
off; a voice gate on the robot watches the level against the room's noise floor (learned while it is
quiet). When someone talks for 0.2 s the robot opens the stream, sending the last 0.3 s it kept so the
wake phrase is not cut. The server transcribes it without storing anything and answers `wake` (the phrase
was there: she is awake and answers what came after it, e.g. "Hey Mab Cat, can we start today's lesson?")
or `standby_ignored` (back to resting). After four voices in a row without the wake phrase (a TV, grown-ups
talking) the gate rests for 30 s. A tap always wakes her. The wake phrase is checked on the server in all
six languages; there is no wake-word model on the robot yet (see `docs/VOICE_FIRST.md` in aivideo).

**Barge-in.** The microphone stream is off while Mab Cat speaks (half duplex), but the robot keeps
listening for the child. Tapping her always stops her (touch barge-in). Voice barge-in (`bargein on`, now
the default) works on her echo-cancelled signal (`main/mc_aec.c`):

* The speaker never stops its clock: silence is written between replies, so what she plays stays a fixed
  number of samples ahead of the microphones (they share one I2S bus). Every chunk written to the speaker is
  the canceller's reference.
* The bulk delay (I2S buffers + air, 0-200 ms) is found by cross-correlation; a 256-tap NLMS filter after
  it (16 ms) learns her echo and subtracts it. While the child talks over her the filter stops learning.
* Barge-in fires when the residual is clearly louder than what her echo leaves (and the canceller saw
  double talk) in 3 of 4 frames of 100 ms. Those frames are sent first when the stream opens, so the
  child's first words reach the server. The `interrupt` message carries `reason` (`voice`/`touch`) and
  `played_ms`, so the server knows which sentences she did not get to say (and says them if the
  interruption was only a cough).
* Smooth playback: if the network runs dry in the middle of a reply, she waits until 150 ms are buffered
  again (one short pause instead of many clicks); the log says `the network ran dry N time(s)` after it.
  Each barge-in is logged with its levels (`barge-in: mic after echo removal ...`); if she stops by herself
  while nobody talks, send those lines, or turn `bargein off`.
* After every reply the console log shows `echo canceller: delay X ms, Y dB removed, Z us per 100 ms`
  (`status` shows the same). Host test with simulated voices: `test/host/run.sh` (results in
  `docs/VOICE_FIRST.md` of aivideo). A speaker driven into distortion leaves echo the filter cannot
  remove: if she stops by herself, lower `volume` or turn `bargein off`.
* The canceller's 38 KB live in PSRAM; internal RAM is kept for Wi-Fi, DMA and task stacks. The boot
  log shows `memory: internal X KB free ...`; `mem` shows the lowest since boot (keep it above ~30 KB).
  If something fails at start-up, the screen still turns on and the log says what failed (no restart loop).

Both codecs share one I2S bus, so speaker and microphone both run at 16 kHz (the firmware asks the server
for 16 kHz TTS).

**Language.** The small tag next to the Wi-Fi icon shows the language she speaks (EN, ML, HI, TA, KN, TE).
When the child switches by voice ("can you speak Malayalam?") the server sends `language_changed` and the
tag and status line change; the lesson stays where it was.

## Known limits (next milestones, see `../docs/STEP_BY_STEP.md`)

* Captions and the lesson board use the built-in Latin font. Malayalam, Hindi, Tamil, etc. show "(Mab Cat is
  speaking Malayalam)" until server-rendered caption images (or an Indic font) are added.
* No camera: the Waveshare 4.3C has no camera connector free (the RGB screen uses those pins). The plan is a separate XIAO ESP32S3 Sense camera board (`../docs/PARTS_LIST.md`); its software is not written yet.
* Illustrations made on the server (`media_ready`) are not shown on the robot; it draws its own pictures.
* No over-the-air update yet (the partition table already has two 6 MB app slots for it).
* Setup needs the USB cable (no phone/Bluetooth provisioning yet).
