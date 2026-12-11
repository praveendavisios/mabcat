# MabCat camera: final architecture

How the camera joins MabCat. This is the design to implement. The step-by-step server plan, with tests per phase, is
in the server repo: `aivideo/docs/mabcat/VISION_PLAN.md`.

Status (2026-12-11):
- **Tested:** the hardware, and HiWonder's factory firmware (photo over Wi-Fi).
- **Not built yet:** everything else.

## 1. The parts

| Part | Role | Status |
|---|---|---|
| Waveshare ESP32-S3-Touch-LCD-4.3C | Mab Cat's face: screen, voice, touch, speaker, battery and charger | working, firmware in `firmware/` (unchanged by the camera) |
| HiWonder ESP32 S3-Cam AI Vision Module | the camera computer: ESP32-S3 (QFN56 rev 0.2), 8 MB PSRAM in the chip, 8 MB flash, USB-serial on USB-C (`/dev/ttyUSB0`) | tested: factory firmware takes photos |
| OV3660 3 MP, 80°, 75 mm ribbon | the eye, in the cat's forehead | fitted and working (factory firmware has the OV3660 driver) |
| Built-in camera (short ribbon, probably GC2145) | spare | removed |
| MabixAI server on the PC (RTX 5080) | all the thinking: speech, teaching, vision | running; vision part to be built |

The camera module is a **separate computer**. The Waveshare board has no camera socket and no free pins (its
800×480 screen uses them), so the two boards never exchange pictures directly. **The server joins them.**

## 2. The whole system

```
                         ┌──────────────────────────── MabixAI server (PC) ────────────────────────────┐
                         │                                                                              │
  Waveshare 4.3C         │  T1  FastAPI :8000                                                           │
  (face, voice, touch) ──┼─▶ /ws/mabcat/{robot} ─┐                                                      │
     device token        │                       ├─ session for one child ─▶ teacher.py (decisions)     │
                         │                       │        ▲          ▲                                  │
  HiWonder camera        │                       │        │          └── answers, misconceptions        │
  (OV3660 eye)        ───┼─▶ /ws/mabcat/camera/ ┘   learning state                                    │
     device token,       │      JPEG frames            (engaged · confused · frustrated · distracted     │
     paired to the robot │           │                  · away · writing · showing notebook)             │
                         │           ▼                        ▲                                         │
                         │  backend/vision/manager ─▶ T4 vision worker :8020 (CPU) ──┘                  │
                         │   (drops frames without     face · landmarks · looking · expression          │
                         │    consent or lesson)       · activity · signs (ISL / ASL) · notebook        │
                         │                                                                              │
                         │  T3  Indic Parler-TTS :8010 (voices)                                         │
                         └──────────────────────────────────────────────────────────────────────────────┘
```

- **Robot connection:** exactly as today.
- **Camera connection:** its own socket `/ws/mabcat/camera/{camera_id}` with its own device token (built; a camera
  token can never teach). It's paired to one robot in the portal, and its frames go to that robot's session.
- **Vision worker:** a separate service (MediaPipe on the CPU, 40–55 ms a picture), like the voice service. It
  keeps frames in memory only and returns labels and numbers, never images.
- **Teacher:** uses the learning state only to make the help gentler; the decision log records only that it did
  (`camera_gentler`), never the state.
- **Signs:** a signed answer enters as `student_answer` with `input:"sign"`, the same path as voice or tap.

## 3. Hardware: power and placement

```
 LiPo 2000 mAh ─▶ Waveshare BAT socket (+ battery switch, charger ~580 mA)
                        │
                        └─ Waveshare 5V terminal ──▶ camera module 5V ─┐  (2 wires of the HiWonder 4-pin cable)
                           Waveshare GND terminal ─▶ camera module GND ┘
```

- **5V and GND only.** Never VIN (that's a 7–36 V input) or VOUT (that's a 3.3 V output). SDA and SCL are not
  connected for now.
- **Load test before the final wiring:** on battery, with the screen, speaker and camera all streaming, the 5V
  terminal must stay at or above 4.75 V and neither board may restart. If it fails, power the camera from an MT3608
  set to 5.0 V, taken off the battery after the switch.
- **Turn the battery switch OFF whenever the Waveshare is on the PC's USB** (Waveshare's own note).
- **Head layout B:**
  - only the OV3660 lens (~10 mm hole) goes in the forehead, at the child's eye height and tilted slightly down;
  - the module (27 × 42 × 19 mm) sits behind the screen, held by its two Ø4 mm holes with M3×8 screws;
  - the antenna is kept away from the battery and metal;
  - add a sliding privacy shutter over the lens, a window for the camera light, and air slots.

## 4. Camera firmware (new folder `camera/` in this repo)

ESP-IDF 5.5 + `esp32-camera`, the same toolchain as `firmware/`.

| Feature | Detail |
|---|---|
| Wi-Fi | joins the home Wi-Fi (STA); set over USB with the same console commands as the robot: `wifi`, `server`, `device`, `config`, `reboot` |
| Connection | `ws://<server>:8000/ws/mabcat/camera/<camera id>`, first message `auth {token}`; reconnects like the robot |
| Modes (set by the server) | `off` (default), `presence` (1 fps), `affect` (1 fps), `sign` (10–15 fps), `snapshot` (one photo) |
| Pictures | JPEG, QVGA 320×240 normally, larger for a notebook snapshot; binary frame kind 3 |
| Light | the fill light / LED is on whenever frames are being sent: the visible "camera on" sign |
| Default | sends nothing until the server asks, and the server asks only with consent and a running lesson |

- **Blocked:** it needs the camera pin list, which we don't guess. The sources are, in order: the pin finder on the
  factory backup (`find_pins.py`), then HiWonder's schematic or source.
- **Backup:** the factory firmware is in `~/Projects/robotics/hiwonder-backup/hiwonder_factory.bin`. Restore it with:

```
esptool.py -p /dev/ttyUSB0 write_flash 0 hiwonder_factory.bin
```

## 5. Development shortcut (before our firmware exists)

The factory firmware makes an open Wi-Fi `HW_ESP32S3CAM_DC` and serves `http://192.168.5.1/capture` (JPEG) and
`/stream`. The PC joins it with its Wi-Fi card, while the server stays on Ethernet (`192.168.220.x`). A developer
setting in the server then pulls frames from there.

**At home only:** that network has no password and no token.

## 6. Messages (built: aivideo `docs/mabcat/WEBSOCKET_PROTOCOL.md` §10, `docs/mabcat/VISION.md`)

| Direction | Message |
|---|---|
| camera → server | `auth {token}` (first), `camera_hello {firmware, sensor, reset_reason}`, `camera_status {rssi, temp_c, capture_fail, error}`, `heartbeat`, binary kind 3 JPEG |
| server → camera | `connected {robot_id}`, `camera_mode {mode, fps, max_width}`, `heartbeat_ack` (snapshot: later) |
| server → robot (optional, later) | `sign_seen {text}` ("You signed 7 ✔"), `vision_hint {look:{x,y}}` (eyes follow the child) |

The robot firmware ignores the new messages, so the camera needs no change to `firmware/`.

## 7. What happens in a lesson

1. The lesson starts. If the parent allowed the camera, the server sends `camera_mode {mode:"affect", fps:1}`.
2. Each frame goes to the vision worker: face found, looking at Mab Cat or the notebook, expression scores, activity.
3. Over about 10 s this becomes a learning state. The face never decides alone:
   - "frustrated" also needs two or more wrong answers or giving up;
   - "confused" also needs a wrong answer, "I don't know" or a long pause.
4. The teacher reacts:

| State | Mab Cat |
|---|---|
| Confused | explains another way, gives a smaller hint |
| Frustrated | an easier step first, encouragement, offers a break |
| Distracted | a picture, scene or game |
| Writing | doesn't start talking |
| Away | pauses; "Welcome back!" on return |
| Showing the notebook | `snapshot_request`, then reads the answer |

5. Mab Cat never says what it thinks the child feels.
6. For a child whose profile uses sign language: the server sends `camera_mode {mode:"sign", fps:12}`, and signs
   (numbers, alphabet, classroom signs in ISL or ASL) arrive as answers.
7. The lesson ends: `camera_mode {mode:"off"}` and the light goes off.

## 8. Privacy (built in, not optional)

- Separate parent consents (camera, emotion, signs), all **off** by default, audited, and shown on the child's page.
- **No picture is ever stored:** not in the database, logs, exports or training data.
- No face recognition: the child is known from the robot's login.
- Camera only during lessons; light on while sending; a physical shutter.
- Learning states aren't stored by default. Optionally, a coarse per-topic note, covered by export, delete and
  retention.
- Production needs our firmware with a token and `wss://`. The factory firmware is for testing at home only.
- Get legal advice before offering emotion features: India's DPDP Act §9 (children; behavioural monitoring), and the
  EU AI Act, which bans emotion recognition in education. Check that every model and dataset licence allows
  commercial use.

## 8b. When the camera fails, the robot keeps teaching

**Rule:** the camera is an extra. With no camera, a broken camera or a crashed vision worker, every lesson runs
exactly as it does today, with the same latency. The fault is detected, named and reported to the adults with a fix
hint.

**How it stays out of the way**
- Frames are handled off the lesson path. The teacher never waits for vision: it reads the latest state if one
  arrived in the last 10 s, otherwise `unknown`.
- `unknown` means the teacher uses the answer-based signals it already has: wrong attempts, "I don't know",
  pauses and misconceptions. Decisions with the camera off match today's.
- The vision client has a 1 s timeout and a circuit breaker. After 3 failures in a row it stops sending for 60 s and
  then tries one frame. A slow or crashed worker can't slow the lesson.
- The camera reconnects by itself (like the robot); the server never blocks on it.

**Faults and how each is detected**

| Fault | Detected by | Reported as | Fix hint shown to the adult |
|---|---|---|---|
| Camera module off, unplugged or not on Wi-Fi | no `camera_hello` within 30 s of lesson start, or no frame or heartbeat for 10 s | `offline` | Check the camera's power and Wi-Fi |
| Sensor not found (ribbon loose, wrong way, broken) | firmware: `esp_camera_init` / probe error (e.g. `0x105`, `0x20004`), retried every 30 s | `sensor_error` + code | Unplug, reseat the camera ribbon (latch down, contacts the right way) |
| Capture keeps failing | firmware: more than 5 failed frame grabs in a row, then re-init | `capture_error` | Restart the camera; if it repeats, reseat or replace the camera |
| Black picture (shutter closed, lens covered, dark room) | server: frame brightness below a floor for 5 s | `dark` | Open the shutter, uncover the lens, turn on a light |
| Washed-out picture | server: brightness near maximum for 5 s | `overexposed` | Turn the robot away from the window or lamp |
| Frozen picture | server: identical frames for 5 s | `frozen` | Restart the camera |
| Blurry picture | server: sharpness score low for 10 s | `blurry` | Clean the lens; check the lens isn't loose |
| Too few frames (weak Wi-Fi) | server: below half the requested fps for 15 s; camera reports Wi-Fi signal | `slow` + signal | Move the robot nearer the router |
| Power dips | firmware: reset reason "brownout" in `camera_hello` | `power` | The 5V supply sags: use the MT3608 or a shorter, thicker wire |
| Too hot | firmware: chip temperature above 75 °C | `hot` | Add air slots; the camera pauses until it cools |
| Vision worker down or out of GPU memory | server: worker health check, timeouts, breaker open | `vision_down` | Start T4; check GPU memory on the diagnostics page |

The child seeing nothing, or a face out of view, is **not** a fault: it's `away` or `no face`.

**Self-test**
- At camera start-up, and on the `camera test` console command or the portal's **Test camera** button:
  probe the sensor, take 3 frames, and check brightness, sharpness and that the frames change.
- The result is shown with the sensor name (e.g. OV3660) and firmware version.

**Who is told, and how**
- **Portal device page:** a camera health card with status, the last error, its fix hint and when it started.
  Parents and admins get one notification per fault per day, not a stream.
- **`/diagnostics/vision`:** live health, fps, worker timings and breaker state.
- **Robot screen (later firmware):** a small "camera off" icon. Mab Cat doesn't announce faults in the middle of a
  lesson, with one exception: for a child who answers by signs, Mab Cat says once "I can't see your signs right now,
  so please tap your answer", and the tap buttons and captions take over (already part of the accessibility profile).
- **Notebook:** if a snapshot fails, Mab Cat asks the child to say, tap or draw the answer on the board instead.
- **Session history:** a `CAMERA_UNAVAILABLE` event (no images), so reports don't read a camera-less lesson as a
  disengaged child.

**Tests (when built)**
- Every existing test passes with no camera configured.
- A full lesson with the camera unplugged has the same decisions and latency as today.
- The camera simulator injects each fault above (no hello, probe error, black, frozen, slow, worker down, timeout).
  For each: the lesson continues, the right status and hint appear, and only one notification is sent.
- A sign-language child with the camera failing gets the tap fallback.

## 9. Running it (when built)

| Terminal | What |
|---|---|
| T1 | server, as today |
| T2 | robot monitor, as today |
| T3 | Indian voices, as today |
| T4 | vision worker (GPU), e.g. `uvicorn mabixai.vision_worker.server:app --host 127.0.0.1 --port 8020` |
| T5 (setup only) | camera monitor: `idf.py -p /dev/ttyUSB0 flash monitor` in `camera/` |

## 10. Build order

| # | What | Where | Blocked on |
|---|---|---|---|
| 1 | frame source (HiWonder `/capture`, PC webcam) + camera device, pairing and consents, **health monitor and fallback (§8b)** | server | nothing |
| 2 | vision worker: face, looking, expression; `/diagnostics/vision` | server | nothing |
| 3 | learning state + teacher reactions | server | nothing |
| 4 | notebook snapshot → handwriting reader | server | nothing |
| 5 | signs v1, ISL and ASL | server | licence check on datasets |
| 6 | camera firmware `camera/` | this repo | camera pin list |
| 7 | power load test, wiring, head | hardware | step 6 |
