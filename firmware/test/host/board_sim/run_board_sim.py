"""Play a math practice round on the robot's board code, on this computer.

The real firmware (main/mc_board.c, main/mc_face.c on LVGL 9.2, built by build.sh) talks to the real
server code (aivideo: mabixai/backend/board): problems, Mab Cat's writing, the handwriting reader.
A scripted finger writes the answers. Screenshots of every step go to the output folder.

    ./build.sh                                   # once
    python3 run_board_sim.py ~/Projects/Videos/ai\\ video [--out shots]

Run it with the aivideo virtualenv's Python (it needs numpy). Exits non-zero when a check fails.
"""
import argparse
import json
import math
import os
import subprocess
import sys
import tempfile

import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
failures = []


def check(ok, what):
    print(("  ok   " if ok else "  FAIL ") + what)
    if not ok:
        failures.append(what)


class Sim:
    def __init__(self, exe, tmp):
        self.tmp = tmp
        self.n = 0
        self.p = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        self.events = []
        self._read()

    def _read(self):
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise RuntimeError("simulator stopped")
            line = line.strip()
            if line.startswith("EVENT "):
                self.events.append(line[6:])
            elif line.startswith("OK") or line.startswith("ERR"):
                if line.startswith("ERR"):
                    raise RuntimeError(line)
                return line[3:]

    def cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        return self._read()

    def send(self, cmd, obj):
        self.n += 1
        path = os.path.join(self.tmp, f"m{self.n}.json")
        with open(path, "w") as f:
            json.dump(obj, f)
        return self.cmd(f"{cmd} {path}")

    def take_events(self):
        ev, self.events = self.events, []
        return ev


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    parts = data.split(b"\n", 3)  # P6, size, max, pixels
    w, h = map(int, parts[1].split())
    return np.frombuffer(parts[3], dtype=np.uint8).reshape(h, w, 3)


def child_writes(glyphs, text, box, seed):
    """A child's finger writing `text` in the box: wobbly, slanted, not quite centred."""
    rng = np.random.default_rng(seed)
    x, y, w, h = box
    height = h * rng.uniform(0.55, 0.8)
    width = glyphs.tokens_width([text]) * height
    strokes, _ = glyphs.write([text], x + (w - width) / 2 + rng.uniform(-12, 12), y + (h - height) / 2, height)
    a = math.radians(rng.normal(0, 6))
    rot = np.array([[math.cos(a), -math.sin(a)], [math.sin(a), math.cos(a)]])
    out = []
    for s in strokes:
        p = np.asarray(s, float)
        c = p.mean(axis=0)
        p = (p - c) @ rot.T + c
        t = np.linspace(0, 1, len(p))[:, None]
        p += rng.normal(0, 3, (1, 2)) * np.sin(t * math.pi * rng.uniform(1, 3)) + rng.normal(0, 0.8, p.shape)
        out.append([[round(px), round(py)] for px, py in p])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("aivideo", help="path to the aivideo checkout (server code)")
    ap.add_argument("--sim", default=os.path.join(os.environ.get("BOARD_SIM_BUILD", os.path.join(
        tempfile.gettempdir(), "mabcat_board_sim")), "board_sim"))
    ap.add_argument("--out", default=os.path.join(here, "shots"))
    args = ap.parse_args()
    sys.path.insert(0, os.path.abspath(args.aivideo))
    from mabixai.backend.board import glyphs, handwriting, math_practice as mp

    os.makedirs(args.out, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="board_sim_")
    sim = Sim(args.sim, tmp)
    shots = []

    def shot(name):
        path = os.path.join(args.out, name + ".ppm")
        sim.cmd(f"shot {path}")
        shots.append(path)

    def redraw_ok(what):
        out = sim.cmd("check")
        diff = int(out.split("diff=")[1].split()[0])
        check(diff == 0, f"{what}: partial redraws match a full redraw ({diff} pixels differ{' ' + out.split('at=')[1] if 'at=' in out else ''})")

    def answer(text, seed):
        """The finger writes, pauses; the robot sends board_answer; the server reads and judges it."""
        sim.take_events()
        sim.send("stroke", child_writes(glyphs, text, practice.problem.show()["answer_box"], seed))
        sim.cmd("run 2700")  # a short pause: "Sending your answer... keep writing if you're not done"
        check("submit" not in sim.take_events(), f"writing {text!r}: a short pause only warns, it does not send")
        sim.cmd("run 1600")  # the pause that means "I'm done" (4 s)
        check("submit" in sim.take_events(), f"writing {text!r} then pausing sends the answer")
        path = os.path.join(tmp, "answer.json")
        sim.cmd(f"answer {path}")
        msg = json.load(open(path))
        check(msg["type"] == "board_answer" and msg["board_id"] == practice.problem.id, "board_answer has the right id")
        pts = sum(len(s) for s in msg["strokes"])
        check(len(msg["strokes"]) <= 40 and pts <= 6000 and all(len(p) == 3 for s in msg["strokes"] for p in s),
              f"strokes within the server's limits ({len(msg['strokes'])} strokes, {pts} points, "
              f"{len(json.dumps(msg))} bytes)")
        status, reading = practice.judge_strokes(msg["strokes"])
        print(f"       server read {reading['text']!r} ({reading['confidence']:.2f}) -> {status}")
        msgs, said, _ = practice.outcome(status, reading["text"], reading)
        print(f"       Mab Cat says: {said}")
        for m in msgs:
            if m["type"] == "board_result":
                nxt = sim.send("result", m)
            elif m["type"] == "board_rough":
                sim.send("rough", m)
            else:
                sim.send("hint", m)
        sim.cmd("run 2500")
        return status, nxt

    class Student:  # grade 1: small sums, counting dots shown at level 1
        grade, age = "1", 6

    practice = mp.MathPractice(Student(), "en", level=2, total=3, seed=7)

    print("1. Mab Cat writes the first problem")
    p = practice.next_problem()
    check(sim.cmd("state").startswith("active=0"), "the face shows before practice")
    sim.send("show", p.show())
    sim.cmd("run 400")
    shot("01_writing")
    sim.cmd("run 4000")
    redraw_ok("problem written")
    shot("02_problem")
    check(sim.cmd("state") == f"active=1 id={p.id}", "board open with the problem's id")

    print("1b. Hands-free: the microphone level shows under the problem")
    sim.cmd("level 20")
    redraw_ok("mic level")
    shot("02b_listening")
    sim.cmd("level -1")
    redraw_ok("mic level hidden")

    print("2. Tapping outside the box asks for the box")
    sim.cmd("tap 200 300")
    sim.cmd("run 100")
    shot("03_outside")
    check(not sim.take_events(), "no answer sent for a tap outside the box")

    print(f"3. The child writes the right answer: {p.expression} {p.answer}")
    status, nxt = answer(str(p.answer), seed=1)
    check(status == "correct" and nxt == "next=1", "read as correct; the robot goes on after Mab Cat speaks")
    redraw_ok("tick")
    shot("04_correct")

    print("4. Next problem; a wrong answer gets a hint")
    p = practice.next_problem()
    sim.send("show", p.show())
    sim.cmd("run 4000")
    wrong = str(p.answer + 1 if p.answer < 9 else p.answer - 1)
    status, nxt = answer(wrong, seed=2)
    check(status == "wrong" and nxt == "next=0", f"{wrong} read as wrong; the child may try again")
    redraw_ok("hint")
    shot("05_hint")

    print("5. Wrong again: Mab Cat explains it another way (counting dots / tens), and the child tries again")
    status, nxt = answer(wrong, seed=3)
    check(status == "wrong" and nxt == "next=0", "after the second miss she explains; the problem stays")
    redraw_ok("explained")
    shot("05b_explained")

    print("5b. A third miss: they solve it together and Mab Cat shows the answer in green")
    status, nxt = answer(wrong, seed=5)
    check(nxt == "next=1", "after the third miss the robot goes on")
    redraw_ok("answer shown")
    shot("06_answer_shown")

    print("6. Unsure reading: \"Did you write 7?\" with Yes / No")
    p = practice.next_problem()
    sim.send("show", p.show())
    sim.cmd("run 3000")
    sim.send("stroke", child_writes(glyphs, str(p.answer), p.show()["answer_box"], seed=4))
    sim.cmd("tap 725 412")  # Done: sends at once, no pause needed
    check("submit" in sim.take_events(), "Done sends the answer")
    sim.send("result", {"type": "board_result", "board_id": p.id, "status": "confirm", "read": str(p.answer),
                        "confidence": 0.6, "attempt": 1, "clear": False})
    sim.cmd("run 300")
    shot("07_confirm")
    sim.cmd("tap 330 418")  # Yes
    check("confirm 1" in sim.take_events(), "Yes answers the question")

    print("7. Clear wipes the ink; X asks the server to close")
    sim.send("result", {"type": "board_result", "board_id": p.id, "status": "unreadable", "read": None,
                        "confidence": None, "attempt": 1, "clear": True})
    sim.cmd("run 1500")
    sim.send("stroke", child_writes(glyphs, "5", p.show()["answer_box"], seed=5))
    sim.cmd("tap 603 412")  # Clear
    sim.cmd("run 3000")
    check("submit" not in sim.take_events(), "nothing is sent after Clear")
    redraw_ok("cleared")
    sim.cmd("tap 748 50")  # X
    check("close" in sim.take_events(), "X asks to close the board")

    print("7b. Stuck on a curriculum sum: a hint, then Mab Cat's rough sheet (a smaller sum from the curriculum)")
    practice = mp.MathPractice(Student(), "en", total=2, seed=7, problems=[("add", 7, 5), ("add", 2, 3)])
    p = practice.next_problem()
    check(p.expression.startswith("7 + 5"), f"the curriculum's sum first: {p.expression}")
    sim.send("show", p.show())
    sim.cmd("run 4000")
    status, nxt = answer("11", seed=6)
    check(status == "wrong" and nxt == "next=0", "a miss: a hint first, the problem stays")
    status, nxt = answer("11", seed=8)
    check(status == "wrong" and nxt == "next=0", "a second miss: the rough sheet, the problem stays")
    sim.cmd("run 5000")  # the example's lines come one by one
    path = os.path.join(args.out, "06b_rough.ppm")
    sim.cmd(f"shot {path}")
    shots.append(path)
    img = read_ppm(path)
    sheet = img[100 + 12 + 8:100 + 368 - 8, 16 + 50:16 + 500].astype(int)  # inside the sheet, right of its margin
    cream = (np.abs(sheet - np.array([0xff, 0xfd, 0xf2])).sum(axis=2) < 7).mean()
    ink = (sheet.sum(axis=2) < 300).mean()
    check(cream > 0.6 and ink > 0.01, f"the rough sheet covers the left of the board, with writing on it "
                                      f"({cream:.2f} cream, {ink:.3f} ink)")
    redraw_ok("rough sheet")
    sim.cmd("tap 443 420")  # My turn
    sim.cmd("run 300")
    sim.cmd(f"shot {path[:-4]}_gone.ppm")
    after = read_ppm(path[:-4] + "_gone.ppm")
    os.remove(path[:-4] + "_gone.ppm")
    sheet = after[100 + 12 + 8:100 + 368 - 8, 16 + 50:16 + 500].astype(int)
    check((np.abs(sheet - np.array([0xff, 0xfd, 0xf2])).sum(axis=2) < 7).mean() < 0.2,
          "My turn puts the sheet away: the child writes their own answer")
    redraw_ok("rough sheet put away")
    check(not sim.take_events(), "My turn sends nothing")

    print("8. The end: stars, then the face again")
    sim.send("close", {"type": "board_close", "reason": "stopped", "summary": {"correct": 2, "total": 3, "level": 2}})
    sim.cmd("run 500")
    shot("08_stars")
    sim.cmd("run 3500")
    check(sim.cmd("state").startswith("active=0"), "back to the face after the stars")
    sim.cmd("expr happy")
    shot("09_face")

    sim.p.stdin.close()
    sim.p.wait(timeout=10)
    try:  # PNG copies and one contact sheet, when Pillow is installed
        from PIL import Image
        imgs = []
        for s in shots:
            im = Image.open(s)
            im.save(s[:-4] + ".png")
            os.remove(s)
            imgs.append(im)
        rows = (len(imgs) + 2) // 3
        sheet = Image.new("RGB", (800 * 3 + 40, 490 * rows + 10), "white")
        for i, im in enumerate(imgs):
            sheet.paste(im, (10 + (i % 3) * 810, 10 + (i // 3) * 490))
        sheet.save(os.path.join(args.out, "board_round.png"))
        print(f"screenshots: {args.out}/board_round.png")
    except ImportError:
        print(f"screenshots (PPM): {args.out}")
    print("ALL PASSED" if not failures else f"{len(failures)} FAILED")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
