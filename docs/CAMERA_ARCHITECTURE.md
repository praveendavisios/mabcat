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
  (face, voice, touch) ──┼─▶ /ws  role "robot"  ─┐                                                      │
     device token        │                       ├─ session for one child ─▶ teacher.py (decisions)     │
                         │                       │        ▲          ▲                                  │
  HiWonder camera        │                       │        │          └── answers, misconceptions        │
  (OV3660 eye)        ───┼─▶ /ws  role "camera" ─┘   learning state                                    │
     device token,       │      JPEG frames            (engaged · confused · frustrated · distracted     │
     paired to the robot │           │                  · away · writing · showing notebook)             │
                         │           ▼                        ▲                                         │
                         │  backend/vision/router ──▶ T4 vision worker :8020 (GPU) ──┘                  │
                         │   (drops frames without     face · landmarks · looking · expression          │
                         │    consent or lesson)       · activity · signs (ISL / ASL) · notebook        │
                         │                                                                              │
                         │  T3  Indic Parler-TTS :8010 (voices)                                         │
                         └──────────────────────────────────────────────────────────────────────────────┘
```

- **Robot connection:** exactly as today.
- **Camera connection:** to the same `/ws`, with role `camera` and its own device token. It's paired to one robot
  in the portal, and its frames go to that robot's session.
- **Vision worker:** a separate GPU service, like the voice service. It keeps frames in memory only and returns
  labels and numbers, never images.
- **Teacher:** receives the learning state in its decision context, and logs it in the decision log.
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
| Connection | `ws://<server>:8000/ws`, hello with role `camera`, device id and token; reconnects like the robot |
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

## 6. Messages (added to `WEBSOCKET_PROTOCOL.md` when built)

| Direction | Message |
|---|---|
| camera → server | `hello {role:"camera", device_id, token}`, `camera_hello {firmware, sensor}`, binary kind 3 JPEG, `snapshot {id}` |
| server → camera | `camera_mode {mode, fps, width, height}`, `snapshot_request {id}` |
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
| 1 | frame source (HiWonder `/capture`, PC webcam) + camera device, pairing and consents | server | nothing |
| 2 | vision worker: face, looking, expression; `/diagnostics/vision` | server | nothing |
| 3 | learning state + teacher reactions | server | nothing |
| 4 | notebook snapshot → handwriting reader | server | nothing |
| 5 | signs v1, ISL and ASL | server | licence check on datasets |
| 6 | camera firmware `camera/` | this repo | camera pin list |
| 7 | power load test, wiring, head | hardware | step 6 |
