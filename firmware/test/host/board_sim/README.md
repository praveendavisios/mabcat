# Mab Cat's board on your PC

Runs the robot's real board code (`main/mc_board.c`, `main/mc_lesson.c`, `main/mc_face.c`) on LVGL 9.2 on your computer, with
an 800 x 480 screen in memory, a scripted finger and the real server code (problems, Mab Cat's writing and
the handwriting reader from aivideo). It plays a short round and checks every step:

* the problem is written, ids match, a tap outside the box sends nothing;
* a finger-written answer is sent after the pause, within the server's limits, and read correctly;
* ✓ for right, ✗ + counting dots for wrong, the answer in green only after every help;
* "Did you write 10?" with Yes / No, Clear, ✕;
* stuck on a curriculum sum: the dots, then the rough sheet (a smaller sum from the curriculum worked out line by line) and My turn;
* "I don't know": their own sum step by step on the paper (no My turn), a written step read against the step, the next line written in;
* the stars, and the face again;
* after each step, what the robot redrew piece by piece equals a full redraw (no missing ink or strokes).

Screenshots of each step and `board_round.png` (all of them) go to `shots/`.

```bash
cd ~/Projects/robotics/mabcat/firmware && . ~/esp/esp-idf/export.sh && ./test/host/board_sim/build.sh
```

```bash
cd ~/Projects/robotics/mabcat/firmware && ~/Projects/Videos/ai\ video/.venv/bin/python test/host/board_sim/run_board_sim.py ~/Projects/Videos/ai\ video
```

`build.sh` needs a C compiler, LVGL (in `managed_components/lvgl__lvgl` after the first `idf.py build`, or
pass its path) and cJSON from ESP-IDF (`$IDF_PATH`, set by `export.sh`). The first build compiles LVGL once
(about a minute). The Python run needs numpy (the aivideo venv has it) and Pillow for PNGs (else PPM files).

Files: `sim.c` (the screen, touch and clock; commands on stdin), `lv_conf.h` (same colour depth, fonts and
refresh period as the robot), `stubs/` (tiny stand-ins for the ESP-IDF headers the board code uses),
`run_board_sim.py` (the round).

## The lesson board

`run_lesson_sim.py` teaches a lesson on the real `main/mc_lesson.c`: every kind of step the server makes
(`lesson_board.py`), every picture (`pictures.py`), a question with answers to tap, ✓ and ✗, the done screen
with stars and the next lesson, and a Malayalam step. A scripted finger taps Next, Back, Again, the answers
and ✕. It checks that the pictures are drawn shape by shape, that the buttons send the right actions, and that
partial redraws always match a full redraw.

It also plays the interactive parts: the scenes' parts move (and stand still under ink), a tap on a part
sends `teach_tap` with its name, a tap on an empty spot sends nothing, a finger stroke leaves ink, the "find
it" step takes ✓ / ✗ from the server (`teach_mark`), and the "draw it" step sends `teach_drawing` with the
pen colours and points in the 100 x 100 box, within the server's limits. A Malayalam scene is checked
against the robot's shape budget. Then a worksheet: the worksheet card, a question with a moving picture
(a tap on it sends nothing), and the help screens (`quiz_help`): hint, the rough sheet over the picture card
(the example the server's `rough.py` picks from the curriculum, written line by line; a Malayalam one is read
out), finish it together, learn it again (the lesson's picture replaces the sheet) and solve it together. Last, the fun corner: its card and "What is this?" questions built by
the server's `fun.py`, each one drawing within the robot's shape budget, with a clue.

Simulator commands used for this, besides `tap`, `run`, `shot` and `check`: `lstroke <file>` (a finger
stroke over the lesson picture), `ltmark <file>` (a `teach_mark` from the server), `lqhelp <file>` (a
`quiz_help`), `rough <file>` (a `board_rough`) and `ldrawing <file>`
(write the drawing the robot would send). Events: `lesson_tap <part>` and `lesson_drawing`.

```bash
cd ~/Projects/robotics/mabcat/firmware && ~/Projects/Videos/ai\ video/.venv/bin/python test/host/board_sim/run_lesson_sim.py ~/Projects/Videos/ai\ video
```

`shots/lesson_pictures.png` shows all 38 pictures as the robot draws them.

