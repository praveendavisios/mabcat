# MabCat: what we've done and how to continue

Last updated: 5 December 2026. Open this file first when you start again.

* Firmware repo: `praveendavisios/mabcat`, branch `claude/friendly-bardeen-44kfct`
* Server repo: `praveendavisios/aivideo`, branch `claude/friendly-bardeen-44kfct`
* Step-by-step guide: [`docs/STEP_BY_STEP.md`](STEP_BY_STEP.md)
* Previous session: https://claude.ai/code/session_01XT2qdJMwTEy1ygJcvUwMtg

---

## 1. Paste this into the next session

```text
Continue the MabCat AI teacher robot project.

Repos (both on branch claude/friendly-bardeen-44kfct):
- praveendavisios/mabcat: firmware for the Waveshare ESP32-S3-Touch-LCD-4.3C (firmware/),
  guide docs/STEP_BY_STEP.md, handoff docs/SESSION_HANDOFF.md
- praveendavisios/aivideo: MabixAI server (mabixai/), web console at /console/,
  Pipecat voice pipeline, Kokoro (English) + Indic Parler-TTS (hi/ml/ta/kn)
Read docs/SESSION_HANDOFF.md in mabcat first: it lists what is done, the open problem and the rules.

My PC: Ubuntu, RTX 5080.
- mabcat:  ~/Projects/robotics/mabcat
- aivideo: ~/Projects/Videos/ai video   (its .venv is Python 3.14)
- ESP-IDF 5.5: ~/esp/esp-idf
- robot USB port: /dev/ttyACM0, device id mabcat-001

How I want answers: step by step; every command starts with the cd into the right folder and
activates the venv in the same command; one command per code block.

Open problem: the robot connects, says the greeting and listens, but then says
"Sorry, I didn't catch that" (the server's speech-to-text fails). Next: start the server with
MABCAT_WARMUP=stt,tts, set "lang en" on the robot, and read the server's stt / warm-up lines.

Rules: never put an admin key or server secret in the firmware (only the per-robot device token);
no public HTTP/WebSocket server without login and TLS; never git reset --hard, git clean -fdx or
delete ESP-IDF to remove "-dirty"; don't overwrite mabcat with the Waveshare example; GPIO pins only
from the Waveshare schematic/examples for this exact board.
```

---

## 2. What you asked, and what was done

| # | You asked | Done |
|---|---|---|
| 1 | Analyse the MabixAI API guide + aivideo repo; propose an AI teacher robot on the Waveshare ESP32-S3-Touch-LCD-4.3C with all-language STT and TTS | Read the PDF, the server and the board examples; proposed the design |
| 2 | Analyse your setup progress PDF | Checked what was already working on the PC and board |
| 3 | "Start building the mabcat firmware skeleton" | Full firmware written, compiled with ESP-IDF 5.5, pushed (commit `3c7fa18`) |
| 4 | Step-by-step guide to finish MabCat | `docs/STEP_BY_STEP.md` (steps 1–9, milestones M1–M7) |
| 5 | Decisions: aivideo access **yes**; console = **its own AI chat teacher** (no mirroring); voices **free** (Kokoro, Pipecat architecture, **no Piper**); languages **English, Malayalam, Hindi, Tamil, Kannada** | All four built into the server (below) |
| 6 | "Need more realistic voice" (Kokoro's Malayalam/Tamil/Kannada were not real) | Indic Parler-TTS (AI4Bharat, Apache-2.0, runs on your GPU) for hi/ml/ta/kn; Kokoro stays for English |
| 7 | "Implement in backend and console the necessary changes" | aivideo commits `d4402bd`, `c9f6017`, `7bf879e`, `df3bf8d` |
| 8 | How to flash, step by step | 12-step flash guide; you flashed the board |
| 9 | pip error: `kokoro-onnx` needs Python < 3.14 | Requirements now pick kokoro-onnx 0.4.7 on Python 3.14 (tested) |
| 10 | "Not listening" | Robot log showed it *is* listening; speech-to-text on the server fails (open problem, section 3) |
| 11 | `uvicorn` traceback from `/usr/bin/uvicorn` | The venv wasn't active: use the start command in section 4 |
| 12 | `/dev/ttyACM0 is not readable` | Serial-port permission: section 5 |

### Firmware (mabcat repo)

* `firmware/main/`: app state machine (setup → Wi-Fi → server → login → ready / listening / thinking /
  speaking), cat face and captions on the 4.3" screen (LVGL 9.2), touch to talk, quiz buttons,
  microphone + speaker at 16 kHz, binary "MC" audio frames, heartbeat, auto-listen after questions.
* Settings saved on the robot (NVS), typed in the USB monitor: Wi-Fi, server, device id + token,
  student, language, volume, mic gain.
* Board drivers copied from Waveshare's own examples for this exact board (`firmware/components/`).
* Host test that the robot's audio frames match the server's protocol (`firmware/test/host/`).

### Server (aivideo repo)

* **Languages** (`mabixai/backend/languages.py`): one table for en, hi, ml, ta, kn with the speech
  model, voice order and speaker for each. `GET /api/v1/tts/languages` gives it to the consoles.
* **Voices**:
  * English → **Kokoro** `af_heart` inside the server (model downloads from GitHub the first time).
  * Hindi `Divya`, Malayalam `Anjali`, Tamil `Jaya`, Kannada `Anu` → **Indic Parler-TTS**, a separate
    service (`mabixai/tts_worker/parler_server.py`, port 8010, own Python 3.12 venv).
  * Each sentence is spoken in its script's language; if a voice fails, the next one speaks it.
  * Change a voice: `MABCAT_VOICES="ml=parler:Harish,hi=parler:Rohit"`.
* **Pipecat pipeline** (`mabixai/backend/voice/pipecat_session.py`): Silero VAD → speech-to-text →
  teacher → voice, and the child can interrupt Mab Cat. Same messages as before, so the firmware didn't
  change. `MABCAT_VOICE_PIPELINE=classic` switches back to the old loop.
* **Teaching console** (`/console/`): language list with native names, which voice will speak,
  🔊 Test voice button, the voice shown under each reply, a clear message when the browser blocks
  the microphone.
* Tests: 49 pass on Python 3.12 and 3.14.

---

## 3. Where we stopped (open problem)

Robot log from your board:

```
mc_app: authenticated as mabcat-001 ...
state thinking -> speaking        (greeting)
state speaking -> listening
state listening -> thinking       (your voice reached the server)
state thinking -> ready           ("Sorry, I didn't catch that")
```

So Wi-Fi, server, login, voice output and microphone all work. The server's **speech-to-text** fails:

* English uses **faster-whisper large-v3** (downloads ~3 GB the first time).
* Malayalam/Hindi/Tamil/Kannada use **IndicConformer**, which needs `torch` + the matching `torchaudio`
  and a Hugging Face login (the model is gated). With `lang auto` the robot uses the child's profile
  language.

**Next steps:**

1. Start the server with warm-up (section 4A, step 2) and wait for `warmed up STT faster-whisper` or a
   `warm-up ... failed:` line.
2. On the robot: `lang en`, `reboot`, tap, speak English.
3. Still "didn't catch that"? Copy the server lines with `stt`, `warm-up` or `WARNING` into the next
   session.

---

## 4. Commands

### A. Server (terminal 1)

1. Update and install (after every `git pull`):

```bash
cd ~/Projects/Videos/ai\ video && . .venv/bin/activate && git pull origin claude/friendly-bardeen-44kfct && pip install -r requirements-mabcat.txt
```

2. Start the server (loads speech models at start):

```bash
cd ~/Projects/Videos/ai\ video && . .venv/bin/activate && MABCAT_WARMUP=stt,tts python -m uvicorn mabixai.backend.main:app --host 0.0.0.0 --port 8000
```

3. Check it answers:

```bash
cd ~/Projects/Videos/ai\ video && curl http://localhost:8000/healthz
```

4. Your PC's LAN IP (for the robot's `server` setting):

```bash
cd ~/Projects/Videos/ai\ video && hostname -I
```

5. Only if the logs say IndicConformer needs `torchaudio`:

```bash
cd ~/Projects/Videos/ai\ video && . .venv/bin/activate && pip install "torchaudio==$(python -c 'import torch;print(torch.__version__.split("+")[0])')" --index-url https://download.pytorch.org/whl/cu128
```

6. Only if the logs say a Hugging Face model is gated or needs login (first accept the model's terms on
   huggingface.co, e.g. `ai4bharat/indic-conformer-600m-multilingual`):

```bash
cd ~/Projects/Videos/ai\ video && . .venv/bin/activate && hf auth login
```

### B. Indian-language voices: Indic Parler-TTS (terminal 3, not installed yet)

Full steps: aivideo `docs/mabcat/DEPLOYMENT.md`, section A2. First accept the terms of
`ai4bharat/indic-parler-tts` on huggingface.co.

1. Install `uv` (it makes a Python 3.12 venv; the service can't install on 3.14):

```bash
cd ~/Projects/Videos/ai\ video && . .venv/bin/activate && pip install uv
```

2. Make the voice venv:

```bash
cd ~/Projects/Videos/ai\ video && . .venv/bin/activate && uv venv --seed --python 3.12 ~/venvs/indic-tts
```

3. Install into it:

```bash
cd ~/Projects/Videos/ai\ video && . ~/venvs/indic-tts/bin/activate && pip install torch --index-url https://download.pytorch.org/whl/cu128 && pip install -r requirements-indic-tts.txt
```

4. Log in to Hugging Face:

```bash
cd ~/Projects/Videos/ai\ video && . ~/venvs/indic-tts/bin/activate && hf auth login
```

5. Start it (every day, after the server):

```bash
cd ~/Projects/Videos/ai\ video && . ~/venvs/indic-tts/bin/activate && uvicorn mabixai.tts_worker.parler_server:app --host 127.0.0.1 --port 8010
```

6. Check it:

```bash
cd ~/Projects/Videos/ai\ video && curl -s localhost:8010/health
```

### C. Robot (terminal 2)

1. Open the monitor (close any other monitor first with **Ctrl+]**):

```bash
cd ~/Projects/robotics/mabcat/firmware && . ~/esp/esp-idf/export.sh && idf.py -p /dev/ttyACM0 monitor
```

2. Build and flash after firmware changes:

```bash
cd ~/Projects/robotics/mabcat/firmware && . ~/esp/esp-idf/export.sh && idf.py build && idf.py -p /dev/ttyACM0 flash monitor
```

3. Get firmware updates:

```bash
cd ~/Projects/robotics/mabcat && git pull origin claude/friendly-bardeen-44kfct
```

Robot commands, typed at the `mabcat>` prompt in the monitor (no `cd`):

| Command | What it does |
|---|---|
| `wifi "Wi-Fi name" password` | Wi-Fi (2.4 GHz only) |
| `server 192.168.x.x 8000` | Your PC's LAN IP from `hostname -I` |
| `device mabcat-001 mcd_...` | Device id + token from the portal (token shown once; rotate if lost) |
| `student linked` | Use the child linked to the device |
| `lang en` / `ml` / `hi` / `ta` / `kn` / `auto` | Speech language |
| `volume 0-100` | Speaker volume |
| `micgain 0-37` | Microphone gain (after `reboot`) |
| `autolisten on` / `off` | Listen automatically after questions |
| `config` | Show saved settings |
| `status` | Wi-Fi, server, session, voice state |
| `reboot` | Restart the robot |
| `factory-reset yes` | Erase settings |

### D. Browser pages (open on the same PC as `localhost`, or the microphone is blocked)

* Teaching console (AI chat teacher): http://localhost:8000/console/
* Speech console: http://localhost:8000/console/stt.html
* Teacher & parent portal (students, consent, devices): http://localhost:8000/console/portal.html
* API docs: http://localhost:8000/api/docs
* Development login: `admin@mabix.local` / `admin`

---

## 5. Problems we hit and their fixes

| Problem | Fix |
|---|---|
| `kokoro-onnx>=0.6.1` not found (Python 3.14) | Fixed in requirements (`c9f6017`): `git pull`, then `pip install -r requirements-mabcat.txt` |
| Traceback from `/usr/bin/uvicorn` | The venv wasn't active. Use the start command in 4A (`. .venv/bin/activate && ... python -m uvicorn`) |
| `Path '/dev/ttyACM0' is not readable` | Close other monitors (Ctrl+]). Quick fix: `cd ~/Projects/robotics/mabcat/firmware && sudo chmod a+rw /dev/ttyACM0`. Permanent: `cd ~/Projects/robotics/mabcat/firmware && sudo usermod -aG dialout $USER`, then log out and in |
| Port is `/dev/ttyACM1` instead | Use that name in every `idf.py -p` command |
| Robot: "Sorry, I didn't catch that" | Server speech-to-text failing: section 3 |
| Robot: "Voice is turned off" | Give voice consent for the child in the portal, then `reboot` |
| 🎤 Talk does nothing in the browser | Open `http://localhost:8000/console/`, not the LAN IP or `0.0.0.0` |
| Greeting took ~40 s the first time | Probably Kokoro downloading its voice model; fast afterwards |
| Language box says "approximate" or eSpeak for ml/hi/ta/kn | The Indic Parler-TTS service isn't running (4B) |
| ESP-IDF shows `-dirty` | Harmless. Don't `git reset --hard`, `git clean -fdx` or delete ESP-IDF |

---

## 6. What's next (in order)

1. **Speech-to-text working on your PC**: English first, then IndicConformer for ml/hi/ta/kn (section 3).
2. **Indic Parler-TTS**: install, listen to each language, check speaker names on the model card
   (Tamil `Jaya` is unconfirmed), measure speed (the service reports `X-Synthesis-Ms`).
3. **M2 Indic captions on the robot screen**: the server draws each caption line as an image with a
   proper Indic font so Malayalam/Hindi/Tamil/Kannada letters show correctly.
4. **M5 over-the-air firmware updates** from the portal.
5. **M6 setup without USB** (phone setup over Bluetooth or the robot's own hotspot).
6. **M7 production**: `wss://` with a real certificate, token rotation, enclosure, battery, ear servos.

Not yet tested anywhere: the Indic Parler-TTS model itself (only its client, with a fake service),
faster-whisper / IndicConformer accuracy, and the speech console's separate audio socket on Pipecat
(it still uses the classic loop).

---

## 7. Safety rules we keep

* Never put an admin key, dashboard password or permanent server secret in the firmware: only the
  per-robot device token, set over USB.
* Don't expose the development server to the internet without login and TLS; `ws://` only on your LAN.
* Don't `git reset --hard`, `git clean -fdx` or delete the ESP-IDF folder to remove `-dirty`.
* Don't overwrite the mabcat repo with the Waveshare example; test examples separately.
* GPIO pins only from the Waveshare schematic and examples for this exact board.
