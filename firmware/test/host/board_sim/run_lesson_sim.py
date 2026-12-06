"""Teach a lesson on the robot's lesson board code, on this computer.

The real firmware (main/mc_lesson.c, main/mc_face.c on LVGL 9.2, built by build.sh) shows the steps the real
server code makes (aivideo: mabixai/backend/teaching/lesson_board.py and pictures.py): every kind of step,
every picture, a question with answers to tap, a tick and a cross, the done screen with stars and the next
lesson, and a Malayalam step (the built-in font is Latin only). A scripted finger taps the buttons.
Screenshots go to the output folder (PNG when Pillow is installed).

    ./build.sh                                   # once
    python3 run_lesson_sim.py ~/Projects/Videos/ai\\ video [--out shots]

Run it with the aivideo virtualenv's Python (it needs numpy). Exits non-zero when a check fails.
"""
import argparse
import os
import sys
import tempfile

import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
from run_board_sim import Sim, check, failures  # noqa: E402

PAPER = (8, 74, 784, 330)       # x, y, w, h on the screen (mc_lesson.c)
CARD = (8 + 18, 74 + 30, 262)   # the picture card
NEXT = (700, 444)
BACK = (86, 444)
AGAIN = (254, 444)
CLOSE = (758, 36)


def read_ppm(path):
    with open(path, "rb") as f:
        assert f.readline().strip() == b"P6"
        w, h = map(int, f.readline().split())
        f.readline()
        return np.frombuffer(f.read(), np.uint8).reshape(h, w, 3)


def colourful(img, box):
    """How many pixels in the box are clearly coloured (not white, paper, grey or the frame)."""
    x, y, s = box
    a = img[y:y + s, x:x + s].astype(int)
    spread = a.max(axis=2) - a.min(axis=2)
    return int((spread > 60).sum())


def white_boxes(img):
    """Answer buttons: pure white boxes in the text column of the paper."""
    x0, y0 = PAPER[0] + 300, PAPER[1] + 12
    a = img[y0:PAPER[1] + PAPER[3], x0:PAPER[0] + PAPER[2] - 10]
    white = (a >= 250).all(axis=2)
    rows = np.where(white.sum(axis=1) > 120)[0]
    boxes = []
    if not len(rows):
        return boxes
    bands, start = [], rows[0]
    for r0, r1 in zip(rows, rows[1:]):
        if r1 != r0 + 1:
            bands.append((start, r0))
            start = r1
    bands.append((start, rows[-1]))
    for b0, b1 in bands:
        cols = np.where(white[b0:b1 + 1].sum(axis=0) > (b1 - b0) * 0.6)[0]
        if not len(cols):
            continue
        segs, s0 = [], cols[0]
        for c0, c1 in zip(cols, cols[1:]):
            if c1 != c0 + 1:
                segs.append((s0, c0))
                s0 = c1
        segs.append((s0, cols[-1]))
        for c0, c1 in segs:
            if c1 - c0 > 60:
                boxes.append((x0 + (c0 + c1) // 2, y0 + (b0 + b1) // 2))
    return boxes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("aivideo", help="path to the aivideo checkout (server code)")
    ap.add_argument("--sim", default=os.path.join(os.environ.get("BOARD_SIM_BUILD", os.path.join(
        tempfile.gettempdir(), "mabcat_board_sim")), "board_sim"))
    ap.add_argument("--out", default=os.path.join(here, "shots"))
    args = ap.parse_args()
    sys.path.insert(0, os.path.abspath(args.aivideo))
    from mabixai.backend.teaching import lesson_board, pictures

    os.makedirs(args.out, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="lesson_sim_")
    sim = Sim(args.sim, tmp)
    try:
        from PIL import Image
    except ImportError:
        Image = None

    def shot(name):
        path = os.path.join(args.out, name + ".ppm")
        sim.cmd(f"shot {path}")
        img = read_ppm(path)
        if Image:
            Image.fromarray(img).save(path[:-4] + ".png")
            os.remove(path)
        return img

    def redraw_ok(what):
        diff = int(sim.cmd("check").split("=")[1])
        check(diff == 0, f"{what}: partial redraws match a full redraw ({diff} pixels differ)")

    def tap(xy):
        sim.take_events()
        sim.cmd(f"tap {xy[0]} {xy[1]}")
        sim.cmd("run 100")
        return sim.take_events()

    class Node:
        id, title = "n1", "Photosynthesis"

    plan = {"introduction": "Let's find out how plants eat!",
            "explanation": "Photosynthesis is the way green plants make their own food. They use sunlight, water "
                           "and carbon dioxide. Chlorophyll is the green pigment in leaves. It traps energy from "
                           "sunlight.",
            "key_terms": [{"term": "Chlorophyll", "meaning": "Chlorophyll is a green pigment that traps sunlight."},
                          {"term": "Stomata", "meaning": "tiny openings on the underside of a leaf"}],
            "real_life_examples": ["A mango tree uses sunlight on its leaves to make sugar."],
            "activities": ["Cover one leaf with black paper for three days and look at it again."],
            "learning_objectives": ["Explain what photosynthesis is."]}
    steps = lesson_board.offline_steps(Node, plan)
    print(f"lesson: {len(steps)} steps: {[s['kind'] for s in steps]}")

    # 1. every step, as the server sends it
    for i in range(len(steps)):
        msg = lesson_board.show_message("ses_1", Node, steps, i, "en")
        out = sim.send("lesson", msg)
        check(f"active=1 step={i + 1} auto=1 done=0" in out, f"step {i + 1} ({msg['kind']}) is on the board: {out}")
        sim.cmd("run 300")
        mid = shot(f"lesson_{i + 1}_{msg['kind']}_drawing")
        sim.cmd("run 4000")
        img = shot(f"lesson_{i + 1}_{msg['kind']}")
        redraw_ok(f"step {i + 1}")
        drawn = colourful(img, CARD)
        check(drawn > 1500, f"step {i + 1}: the {msg['picture']['name']} picture is drawn ({drawn} coloured px)")
        check(colourful(mid, CARD) < drawn, f"step {i + 1}: the picture appears shape by shape")
    ev = tap(NEXT)
    check("lesson_next" in ev, f"Next asks for the next step ({ev})")
    ev = tap(BACK)
    check("lesson_back" in ev, f"Back asks for the step before ({ev})")
    ev = tap(AGAIN)
    check("lesson_repeat" in ev, f"Again asks Mab Cat to say it again ({ev})")
    first = lesson_board.show_message("ses_1", Node, steps, 0, "en")
    sim.send("lesson", first)
    sim.cmd("run 1500")
    ev = tap(BACK)
    check("lesson_back" not in ev, "Back does nothing on the first step")

    # 2. the questions on the board
    q = {"type": "quiz_question", "text": "What do plants need to make food?", "question_index": 1, "total": 2,
         "options": ["Sunlight, water and air", "Only sand", "Milk", "Nothing"]}
    out = sim.send("lquiz", q)
    check("options=4 auto=0" in out, f"the question is on the board, and it waits for an answer: {out}")
    sim.cmd("run 2500")
    img = shot("lesson_quiz")
    redraw_ok("question")
    boxes = white_boxes(img)
    check(len(boxes) == 4, f"four answers to tap ({len(boxes)} found)")
    if boxes:
        ev = tap(boxes[1])
        check("lesson_option 1" in ev, f"tapping the second answer sends it ({ev})")
        ev = tap(boxes[2])
        check(not any(e.startswith("lesson_option") for e in ev), "one answer at a time")
        sim.cmd("lmark 0")
        sim.cmd("run 600")
        shot("lesson_quiz_cross")
        redraw_ok("cross")
        ev = tap(boxes[0])
        check("lesson_option 0" in ev, f"after a cross the child can try again ({ev})")
        sim.cmd("lmark 1")
        sim.cmd("run 600")
        shot("lesson_quiz_tick")
        redraw_ok("tick")
    sim.send("lquiz", {"text": "Why are leaves green?", "options": []})
    sim.cmd("run 1500")
    shot("lesson_quiz_voice")

    # 3. done: stars, confetti, the next lesson
    class Next:
        id, title = "n2", "Parts of a Leaf"
    done = lesson_board.done_message("ses_1", Node, len(steps), 2, 3, "en", {"node_id": "n2", "title": Next.title})
    out = sim.send("lesson", done)
    check("done=1" in out and "auto=0" in out, f"done screen: {out}")
    sim.cmd("run 1000")
    shot("lesson_done_confetti")
    sim.cmd("run 3500")
    img = shot("lesson_done")
    redraw_ok("done screen")
    ev = tap(NEXT)
    check("lesson_next" in ev, f"Next lesson ({ev})")
    ev = tap(CLOSE)
    check("lesson_close" in ev and "active=0" in sim.cmd("lstate"), f"X on the done screen goes back to the face ({ev})")
    redraw_ok("face again")
    last = lesson_board.done_message("ses_1", Node, len(steps), 0, 0, "en", None)
    out = sim.send("lesson", last)
    sim.cmd("run 1500")
    shot("lesson_done_last")

    # 4. a Malayalam step: the picture still shows what it is about
    ml = lesson_board.offline_steps(Node, plan, lang="ml")
    sim.send("lesson", lesson_board.show_message("ses_1", Node, ml, 3, "ml"))
    sim.cmd("run 4500")
    img = shot("lesson_malayalam")
    redraw_ok("Malayalam step")
    check(colourful(img, CARD) > 1500, "Malayalam step: the picture is drawn")

    # 5. every picture
    gallery = []
    for name in pictures.names():
        st = [{"kind": "explain", "title": name.capitalize(), "lines": [f"This is a {name}."], "picture": name,
               "highlight": [name], "say": name}]
        sim.send("lesson", lesson_board.show_message("ses_1", Node, st, 0, "en"))
        sim.cmd("run 3500")
        img = shot("pic_tmp")
        x, y, s = CARD
        gallery.append(img[y:y + s, x:x + s])
        check(colourful(img, CARD) > 600, f"picture {name} is drawn")
    redraw_ok("pictures")
    sim.cmd("lclose")
    for ext in (".png", ".ppm"):
        if os.path.exists(os.path.join(args.out, "pic_tmp" + ext)):
            os.remove(os.path.join(args.out, "pic_tmp" + ext))
    if Image and gallery:
        cols = 8
        rows = (len(gallery) + cols - 1) // cols
        s = gallery[0].shape[0]
        sheet = np.full((rows * s, cols * s, 3), 255, np.uint8)
        for i, g in enumerate(gallery):
            sheet[(i // cols) * s:(i // cols + 1) * s, (i % cols) * s:(i % cols + 1) * s] = g
        Image.fromarray(sheet).save(os.path.join(args.out, "lesson_pictures.png"))

    print(f"\nscreenshots in {args.out}")
    if failures:
        print(f"{len(failures)} check(s) failed")
        sys.exit(1)
    print("all checks passed")


if __name__ == "__main__":
    main()
