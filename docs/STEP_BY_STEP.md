# MabCat: step-by-step guide to finish the robot

Your setup: Ubuntu PC with ESP-IDF 5.5 in `~/esp/esp-idf`, this repo in `~/Projects/robotics/mabcat`, the
MabixAI server (repo `aivideo`) on the same PC, and the Waveshare ESP32-S3-Touch-LCD-4.3C on USB
(`/dev/ttyACM0`).

**Where you are:** ESP-IDF is installed and works. The firmware is written and builds cleanly (1.6 MB of a
6 MB app slot). Next: put it on the board (steps 1–8), then the remaining milestones (step 9).

---

## Step 1: Get the firmware onto your PC

The code is on the branch `claude/friendly-bardeen-44kfct`.

```bash
cd ~/Projects/robotics/mabcat
```

```bash
git fetch origin claude/friendly-bardeen-44kfct
```

```bash
git checkout claude/friendly-bardeen-44kfct
```

If `git checkout` complains about local changes, run `git status` and tell me what it shows; don't delete
anything.

## Step 2: Check the board with Waveshare's own example (once, 10 minutes)

This proves the screen, touch, microphone and speaker work before MabCat's code is involved. Build it in its
own folder, outside the MabCat repo:

```bash
cd ~/Projects/robotics && git clone https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4.3C.git waveshare-4.3c
```

```bash
cd ~/Projects/robotics/waveshare-4.3c/examples/esp-idf/11_speaker_microphone
```

```bash
idf.py set-target esp32s3 && idf.py build && idf.py -p /dev/ttyACM0 flash monitor
```

Tap the red button on the screen, say something, and it plays your recording back. That's touch, mic and
speaker all working. If the serial port is refused (`Permission denied`):

```bash
sudo usermod -aG dialout $USER
```

then log out and back in. If flashing cannot connect: hold **BOOT**, press **RESET**, release **BOOT**, and
flash again. Leave the monitor with `Ctrl+]`.

## Step 3: Build and flash MabCat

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

The first build downloads LVGL and two Espressif components (needs internet), then takes a few minutes.

```bash
idf.py -p /dev/ttyACM0 flash monitor
```

**Check:** the screen shows a sleeping cat and "Hi! I'm Mab Cat. Let's set me up." Keep the monitor open:
you'll type setup commands into it in step 6.

## Step 4: Start the MabixAI server so the robot can reach it

In a second terminal, get the server branch with the new voices (Pipecat, Kokoro, Indic Parler-TTS, the 5
languages) and install its packages once:

```bash
cd ~/Projects/Videos/ai\ video && . .venv/bin/activate
```

```bash
git fetch origin claude/friendly-bardeen-44kfct && git checkout claude/friendly-bardeen-44kfct
```

```bash
pip install -r requirements-mabcat.txt
```

Then start it the usual way, but listening on the network (`--host 0.0.0.0`):

```bash
uvicorn mabixai.backend.main:app --host 0.0.0.0 --port 8000
```

(Use your aivideo folder if it's somewhere else.) Then find your PC's Wi-Fi/LAN IP address:

```bash
hostname -I
```

Use the first address, e.g. `192.168.1.50`. **Not** `0.0.0.0` or `127.0.0.1`: those only work on the PC itself.

Allow the port through the firewall and check it from the PC:

```bash
sudo ufw allow 8000/tcp
```

```bash
curl http://192.168.1.50:8000/healthz
```

(Replace the IP with yours.) It must answer. Your phone on the same Wi-Fi should also open
`http://192.168.1.50:8000/console/`.

### Step 4b: Natural Hindi, Malayalam, Tamil and Kannada voices (once, then a third terminal)

English uses Kokoro inside the server (its model downloads by itself the first time). The four Indian
languages use **Indic Parler-TTS**, a separate small service on your RTX 5080. Follow aivideo
`docs/mabcat/DEPLOYMENT.md`, section **A2** (accept the model's terms on Hugging Face, make its own
**Python 3.12** venv with `uv`, since it can't install on 3.14, then `hf auth login`), then start it in a third terminal:

```bash
cd ~/Projects/Videos/ai\ video && . ~/venvs/indic-tts/bin/activate
```

```bash
uvicorn mabixai.tts_worker.parler_server:app --host 127.0.0.1 --port 8010
```

Check it in the teaching console: pick **മലയാളം — Malayalam**; under the box it should say
"🔊 Indic Parler-TTS · Anjali". Connect, press **🔊 Test voice**. If it says Kokoro "approximate" or eSpeak,
the service isn't running yet: the robot still talks, just with a less natural voice.

## Step 5: Create the student and register the robot in the portal

1. Open `http://192.168.1.50:8000/console/portal.html` and sign in (development: `admin@mabix.local` /
   `admin`; better: a parent account).
2. **Add child**: name, age, language, daily minutes. Then give **learning consent** and **voice consent**
   for that child. Without voice consent the robot can't listen, only show quiz buttons.
3. In **RoboCat devices**: device id `mabcat-001`, pick the child, click **Register**.
4. Copy the **device token** (`mcd_...`). It's shown **only once**. Lost it? Use rotate token for that
   device, which makes a new one.

The token is the robot's own key. Never put your dashboard password or an admin key into the robot.

### Optional: test the server first with the simulator (no board needed)

```bash
python mabixai/esp32-firmware/device_simulator.py --url ws://127.0.0.1:8000 --device mabcat-001 --token mcd_PASTE_TOKEN --say "Can you explain photosynthesis?"
```

It should print the teacher's reply and save the voice as `tts_1.wav`. If this fails, fix the server first:
the robot uses exactly the same messages.

## Step 6: Set up the robot (in the `idf.py monitor` window)

At the `mabcat>` prompt type (with your values):

```
wifi "Your WiFi name" yourpassword
server 192.168.1.50 8000
device mabcat-001 mcd_PASTE_TOKEN
reboot
```

* Wi-Fi must be **2.4 GHz**; the ESP32-S3 can't join 5 GHz-only networks.
* Type `config` to check what's saved (the token is masked) and `help` for all commands.
* Settings are kept when you reflash. `factory-reset yes` erases them.

## Step 7: First lesson: what you should see

1. "Connecting to Wi-Fi..." → "Wi-Fi OK ... Connecting to 192.168.1.50..." → "Signing in..."
2. The cat wakes up and says **"Hi <name>! I'm Mab Cat. What would you like to learn today?"**
3. After a question, it listens by itself (ears/face in listening mode and a green level bar). You can also
   **tap the face** to talk.
4. Speak; stop talking, and the server notices the end of the sentence. The face shows thinking, then Mab Cat
   answers with its voice.
5. Quizzes show up to 4 big answer buttons: tap one.
6. **Tap while Mab Cat is speaking** to interrupt it and speak.

In the monitor, `status` shows Wi-Fi, server, student, session, voice and board state; `mem` shows free memory.

### Step 7b: Math on the board

1. Say **"Let's do maths"** (also "गणित", "കണക്ക്").
2. The eyes change into a whiteboard with a small Mab Cat at the top. Mab Cat writes the problem, e.g.
   **3 + 4 =**, stroke by stroke and reads it out.
3. Write the answer in the white box with a finger, then press **Done** (or just stop for 2–3 seconds).
4. Mab Cat reads the writing: **✓** and praise, or **✗** and a hint with counting dots (blue and orange
   dots to count; for take-away, crossed-out dots). After two tries Mab Cat writes the answer in green and
   goes on. A back-to-front digit gets a green example to copy. If unsure: "Did you write 7?" **Yes / No**.
5. The next problem comes when Mab Cat has finished talking. 5 problems per round; the level goes up after
   3 right in a row and down after 2 misses. **Tap the small face** to say the answer instead.
6. **✕** stops the round: stars, then the face again. Answers appear in the session summary in the portal.

Try the same board in the browser first: teaching console → **🧮 Math board**.

### Step 7c: Lessons on the lesson board

First assign a curriculum to the child: Studio → **MabCat Robotic AI → Teaching console** → lesson library →
**＋ Assign** (an end date is optional). Only assigned curricula are taught.

1. Say **"teach me about leaves"** / **"next lesson"**. From the console you
   can also press **▶ Teach** in the library with *Teach on: the robot's own screen*.
2. The small Mab Cat moves to the top bar next to the lesson name and a dot for each step. For every step she
   draws a picture shape by shape, writes the title and a few lines word by word (key words in yellow), and
   reads it out.
3. About a second after she stops talking the next step comes by itself. **Back**, **Again** and **Next** work
   any time; **✕** stops the lesson; tap the small face to ask a question.
4. Questions come as big answers to tap (or say). A wrong answer gets a hint; after a second miss she gives the
   answer and goes on.
5. At the end: stars, confetti and the next lesson. The library in the console shows the progress.

The built-in font is Latin only: a lesson in Malayalam, Hindi, Tamil, Kannada or Telugu shows the picture and
"Mab Cat is saying this in Malayalam" while she says it.

### If something is wrong

| Screen / log says | Fix |
|---|---|
| "Setup needed" | Step 6 isn't complete: `config` shows what's missing. |
| Wi-Fi keeps retrying, log says "no AP found (is it 2.4 GHz?)" or "wrong password?" | Check the name (quotes for spaces), password, and 2.4 GHz. |
| "Server disconnected - reconnecting..." | Server not started with `--host 0.0.0.0`, wrong IP in `server`, or firewall (step 4). |
| "Robot not accepted" | Wrong token or device id: rotate the token in the portal, then `device mabcat-001 <new token>` and `reboot`. |
| "Who am I teaching?" / "No student for this robot" | Link a child to `mabcat-001` in the portal, or `student <student_id>`. |
| "Parent consent needed" | Give learning consent in the portal, then tap the cat. |
| "Voice is turned off" | Give voice consent in the portal, then `reboot`. |
| No sound | `volume 80`; check the speaker is plugged into the board's speaker connector; step 2's example must play your recording back. |
| It doesn't hear you / words are wrong | Speak 20–40 cm away. Try `micgain 36` then `reboot`. Set the child's language with `lang ml` (or `hi`, `ta`, ...) instead of `auto`. |
| Captions say "(Mab Cat is speaking Malayalam)" | Expected for now: the robot's font is Latin only. Fixed in milestone M2 below. |
| "That's all for today!" | The child's daily minutes are used up (change them in the portal). |
| Board: nothing happens after writing | Press **Done**. Still nothing after 15 s: the board says "Let's try that again"; check the server log for `board` lines. |
| Board: "Say the answer out loud" | The server can't load its digit model (`mabixai/backend/board/digits_cnn.npz` missing): `git pull` in aivideo. |
| Board: "let's do maths" does nothing | A session must have started (after the greeting). The face screen has no buttons any more: maths and lessons start by voice. |

When you ask me for help, paste the monitor log from boot to the problem.

## Step 8: Tune it

* `volume 0-100` changes at once; `micgain 0-37` after `reboot`.
* `lang auto` lets the server detect the language; a fixed `lang ml` / `lang hi` / `lang ta` / `lang kn` /
  `lang te` / `lang en` is more accurate for a child who mostly speaks one language.
* `autolisten always` (default) listens hands-free; `autolisten question` only after questions;
  `autolisten off` if you'd rather the child always taps to speak (good in noisy rooms).
* `bargein on` (experimental) lets the child stop Mab Cat by talking over her; tapping her always works.

---

## Step 9: What's left to finish MabCat (milestones)

Each milestone works on its own; do them in this order. Server-side items are changes to the **aivideo**
repo (branch `claude/friendly-bardeen-44kfct`).

| # | Milestone | Where | What it gives you |
|---|---|---|---|
| **M1** | **Board bring-up**: steps 1–8 above | you, on the robot | Mab Cat teaching by voice in English and the languages the server already supports |
| M2 | **Indic captions** | server + firmware | The server renders each caption line as a small image with a proper Indic font (correct letter shaping); the robot shows it. Malayalam, Hindi, Tamil, Kannada, ... readable on screen |
| ✅ M3b | **Math board** | server + console + firmware (done, needs a try on the robot) | Mab Cat writes problems stroke by stroke; the child writes the answer with a finger; the server reads the handwriting (small digit network, MNIST + finger-style digits), gives hints, adapts the level. Step 7b |
| ✅ M3 | **Language registry + better voices + Pipecat** | server (done, needs a listening test on your PC) | English, Hindi, Malayalam, Tamil, Kannada in one table; Kokoro for English, Indic Parler-TTS for the Indian languages; voice runs through a Pipecat pipeline (Silero VAD, interruption); console shows the voice |
| ~~M4~~ | ~~Mirror mode~~ | not needed | You chose: the `/console/` page is its own AI chat teacher, not a mirror of the robot |
| M5 | **Over-the-air updates** | firmware + server | New firmware from the portal over Wi-Fi; the board already has the two 6 MB slots for it |
| M6 | **Setup without USB** | firmware | Phone setup (Bluetooth or the robot's own Wi-Fi hotspot) instead of the console |
| M7 | **Production** | both | `wss://` with a real certificate (Caddy or a Cloudflare tunnel, see aivideo `DEPLOYMENT.md`, then `tls on`), token rotation policy, enclosure, battery, optional ear servos (the server already sends ear positions) |

### Decisions made

1. **aivideo access**: yes. Server work is on aivideo branch `claude/friendly-bardeen-44kfct`.
2. **Web console**: an AI chat teacher of its own, no mirroring of the robot's conversation.
3. **Voices**: free and local. Pipecat pipeline architecture; Kokoro for English; Indic Parler-TTS
   (Apache-2.0) for Hindi, Malayalam, Tamil and Kannada because Kokoro has no voice for Malayalam, Tamil or
   Kannada. No Piper voices.
4. **Launch languages**: English, Malayalam, Hindi, Tamil, Kannada.

### Safety rules we keep

* Never put an admin key, dashboard password or any server secret in the firmware. Only the per-robot device
  token, set over USB and stored on the robot.
* Don't expose the development server to the internet without TLS and login: use `ws://` only on your home
  or school LAN.
* Don't `git reset --hard`, `git clean -fdx` or delete the ESP-IDF folder to remove the `-dirty` mark; it's
  harmless.
* Board pins come only from Waveshare's schematic and examples for this exact board (already done in
  `firmware/components/`).
