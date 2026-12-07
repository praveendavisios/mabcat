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
import json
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
        out = sim.cmd("check")
        diff = int(out.split("diff=")[1].split()[0])
        check(diff == 0, f"{what}: partial redraws match a full redraw ({diff} pixels differ{' ' + out.split('at=')[1] if 'at=' in out else ''})")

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

    # 6. interactive pictures (aivideo teaching/scenes.py): parts that move, tap to explore, finger drawing,
    #    "find it" and "draw it" steps
    from mabixai.backend.teaching import scenes
    pic_x, pic_y, pic_s = CARD[0] + 20, CARD[1] + 20, 222      # the picture's 100 x 100 box on the screen

    def at(part, dx=0.5, dy=0.5):
        x, y, w, h = part["box"]
        return int(pic_x + (x + w * dx) * pic_s / 100), int(pic_y + (y + h * dy) * pic_s / 100)

    def card(img):
        x, y, s = CARD
        return img[y:y + s, x:x + s].astype(int)

    st = {"kind": "explain", "title": "Leaves make food", "lines": ["Leaves use sunlight and water to make food."],
          "say": "Leaves use sunlight and water to make food.", "picture": "leaf", "highlight": []}
    msg = lesson_board.show_message("ses_1", Node, [st, st], 0, "en")
    parts = msg["picture"]["parts"]
    check(len(parts) == 3, f"a scene of three drawings: {[p['name'] for p in parts]}")
    sim.send("lesson", msg)
    sim.cmd("run 4500")
    a = shot("lesson_scene")
    redraw_ok("scene")
    sim.cmd("run 350")
    b = shot("lesson_scene_later")
    redraw_ok("scene, moving")
    moved = int((np.abs(card(a) - card(b)).sum(axis=2) > 60).sum())
    check(moved > 150, f"the parts keep moving once drawn ({moved} px changed)")
    check(colourful(b, CARD) > 2500, "the scene is drawn")

    ev = tap(at(parts[2]))
    check(f"lesson_tap {parts[2]['name']}" in ev, f"tapping the {parts[2]['name']} names it ({ev})")
    sim.cmd("run 200")
    shot("lesson_scene_tapped")
    redraw_ok("tapped part jumps and shows its name")
    sim.cmd("run 2000")
    redraw_ok("the name goes away")
    ev = tap((pic_x + pic_s - 6, pic_y + pic_s - 6))  # bottom right: no drawing there
    check(not any(e.startswith("lesson_tap") for e in ev), f"a tap on empty card sends nothing ({ev})")

    # drawing over the picture with a finger: ink, not a tap; the next step starts clean
    before = colourful(shot("ink_before"), CARD)
    sim.take_events()
    x0, y0 = pic_x + 30, pic_y + 180
    sim.send("lstroke", [[[x0, y0], [x0 + 80, y0 - 60], [x0 + 160, y0]]])
    sim.cmd("run 100")
    ev = sim.take_events()
    check(not any(e.startswith("lesson_tap") for e in ev), f"a stroke is drawing, not a tap ({ev})")
    img = shot("lesson_ink")
    redraw_ok("ink on the picture")
    dark = int((card(img).sum(axis=2) < 200).sum())
    check(dark > 400, f"the child's line is on the card ({dark} dark px)")
    sim.send("lesson", lesson_board.show_message("ses_1", Node, [st, st], 1, "en"))
    sim.cmd("run 4500")
    img = shot("ink_next_step")
    check(int((card(img).sum(axis=2) < 200).sum()) < dark // 3, "the next step starts without the ink")

    # "find it"
    steps2 = scenes.activities([{"kind": "title", "title": "Plants", "lines": [], "say": "Plants.", "picture": "plant"},
                                {"kind": "explain", "title": "Leaves", "lines": ["Leaves are green."], "say": "x",
                                 "picture": "leaf"},
                                {"kind": "recap", "title": "Remember", "lines": ["Plants need water."], "say": "x",
                                 "picture": "plant"}], "en", "n1")
    fi = next(i for i, x in enumerate(steps2) if x["kind"] == "find")
    msg = lesson_board.show_message("ses_1", Node, steps2, fi, "en")
    out = sim.send("lesson", msg)
    check("auto=0" in out, f"find it waits for the child: {out}")
    sim.cmd("run 4500")
    shot("lesson_find")
    redraw_ok("find it")
    target = steps2[fi]["find"]
    tp = next(p for p in msg["picture"]["parts"] if p["name"] == target)
    other = next(p for p in msg["picture"]["parts"] if p["name"] != target)
    ev = tap(at(other))
    check(f"lesson_tap {other['name']}" in ev, f"a wrong tap is sent ({ev})")
    out = sim.send("ltmark", {"type": "teach_mark", "step": fi + 1, "correct": False, "auto_next": False,
                              "part": other["name"]})
    check("auto=0" in out, "a cross, and the step still waits")
    sim.cmd("run 500")
    shot("lesson_find_cross")
    ev = tap(at(tp))
    check(f"lesson_tap {target}" in ev, f"the right one is sent ({ev})")
    out = sim.send("ltmark", {"type": "teach_mark", "step": fi + 1, "correct": True, "auto_next": True, "part": target})
    check("auto=1" in out, f"a tick, and the lesson goes on after the praise: {out}")
    sim.cmd("run 500")
    shot("lesson_find_tick")
    redraw_ok("find it: tick")
    out = sim.send("ltmark", {"type": "teach_mark", "step": 99, "correct": False, "auto_next": False})
    check("auto=1" in out, "a mark for another step is ignored")

    # "draw it": pens, a faint drawing to trace, Clear, Done
    di = fi + 1
    msg = lesson_board.show_message("ses_1", Node, steps2, di, "en")
    out = sim.send("lesson", msg)
    check("auto=0" in out, f"draw it waits for the child: {out}")
    sim.cmd("run 4500")
    img = shot("lesson_draw")
    redraw_ok("draw it")
    reds = np.argwhere((np.abs(img.astype(int) - [222, 36, 36]).sum(axis=2) < 40)[:, 300:])
    check(len(reds) > 300, "the pens are on the board")
    ry, rx = (reds.mean(axis=0) + [0, 300]).astype(int)
    greens = np.argwhere((np.abs(img.astype(int) - [22, 162, 74]).sum(axis=2) < 40)[ry + 35:, 300:])
    check(len(greens) > 300, "and Done below them")
    done_xy = tuple((greens.mean(axis=0)[::-1] + [300, ry + 35]).astype(int))
    faint_px = colourful(img, CARD)
    check(faint_px < 2500, f"Mab Cat's drawing is faint, to trace ({faint_px} coloured px)")
    out = sim.cmd(f"ldrawing {os.path.join(tmp, 'drawing.json')}")
    check("strokes=0" in out and "draw=1" in out, f"nothing drawn yet: {out}")
    tap((rx, ry))                                   # the red pen
    sim.send("lstroke", [[[pic_x + 40, pic_y + 40], [pic_x + 180, pic_y + 60], [pic_x + 120, pic_y + 190]]])
    tap((rx + 64, ry))                              # the orange pen
    sim.send("lstroke", [[[pic_x + 30, pic_y + 200]] * 3, [[pic_x + 60, pic_y + 100], [pic_x + 200, pic_y + 100]]])
    img = shot("lesson_draw_ink")
    redraw_ok("draw it: the child's drawing")
    out = sim.cmd(f"ldrawing {os.path.join(tmp, 'drawing.json')}")
    drawing = json.load(open(os.path.join(tmp, "drawing.json")))
    check(len(drawing) == 3 and "strokes=3" in out, f"three strokes kept: {out}")
    check([d["color"] for d in drawing] == ["#dc2626", "#f59e0b", "#f59e0b"], f"in the pens' colours: {[d['color'] for d in drawing]}")
    check(all(0 <= v <= 100 for d in drawing for v in d["pts"]) and len(drawing[1]["pts"]) == 2,
          "points are in the picture's 100 x 100 box; a dot is one point")
    check(abs(drawing[0]["pts"][0] - 18) <= 1 and abs(drawing[0]["pts"][1] - 18) <= 1,
          f"the first point is where the finger was ({drawing[0]['pts'][:2]})")
    ev = tap(done_xy)
    check("lesson_drawing" in ev, f"Done sends the drawing ({ev})")
    # the server takes it (teacher.py cleans it the same way for any client)
    pts = sum(len(d["pts"]) // 2 for d in drawing)
    check(pts < 1500 and len(json.dumps({"type": "teach_drawing", "strokes": drawing})) < 40000,
          f"the drawing is small enough to send ({pts} points)")
    sim.send("ltmark", {"type": "teach_mark", "step": di + 1, "correct": True, "auto_next": True})
    sim.cmd("run 500")
    shot("lesson_draw_done")
    redraw_ok("draw it: tick")

    # the scenes of a whole lesson in Malayalam fit what the robot draws
    for i in range(len(ml)):
        m = lesson_board.show_message("ses_1", Node, scenes.activities(ml, "ml", "n1"), i, "ml")
        check(len(m["picture"]["shapes"]) <= 96 and len(m["picture"].get("parts", [])) <= 3,
              f"Malayalam step {i + 1}: {len(m['picture']['shapes'])} shapes")
    sim.cmd("lclose")

    # 7. a worksheet: questions one after another, each with a moving picture; help on the same screen
    print("7. Worksheet: questions with pictures, help step by step")
    ws = {"kind": "worksheet", "title": "Worksheet: Photosynthesis", "lines": ["3 questions about Photosynthesis"],
          "say": "Great! Let's do a worksheet on Photosynthesis.", "picture": "plant", "highlight": []}
    sim.send("lesson", lesson_board.show_message("ses_1", Node, [ws], 0, "en"))
    sim.cmd("run 3500")
    shot("worksheet_start")
    redraw_ok("worksheet")
    qtext = "What does a leaf need from the sun to make food?"
    qpic = scenes.for_step({"kind": "quiz", "title": qtext, "lines": [], "say": "", "picture": None}, "en")
    check(len(qpic.get("parts", [])) >= 1 and len(qpic["shapes"]) <= 96, f"the question's picture: {qpic['name']}")
    sim.send("lquiz", {"text": qtext, "options": [], "picture": qpic})
    sim.cmd("run 4000")
    q_img = shot("worksheet_question")
    redraw_ok("question with a moving picture")
    ev = tap(at(qpic["parts"][0]))
    check(not any(e.startswith("lesson_tap") for e in ev), "a tap on a question's picture sends nothing (it only jumps)")
    sim.cmd("run 1200")
    sim.send("lqhelp", {"type": "quiz_help", "kind": "hint", "title": "Hint", "highlight": [],
                        "lines": ["Here's a hint: it starts with \"sunlight\"..."]})
    sim.cmd("run 2500")
    shot("worksheet_hint")
    redraw_ok("help: a hint")
    from mabixai.backend.conversation import phrases
    from mabixai.backend.teaching import rough
    ex = rough.math_example(("add", 7, 5), [("add", 7, 5), ("add", 2, 3)], "en")
    check(ex and ex["lines"][0] == "2 + 3 = ?", f"the rough sheet's example is the curriculum's smaller sum: {ex and ex['lines']}")
    sim.send("lqhelp", {"type": "quiz_help", "kind": "example", "title": phrases.text("en", "help_example"),
                        "lines": ex["lines"], "highlight": [], "your_turn": ex["your_turn"],
                        "note": phrases.text("en", "rough_your_turn")})
    sim.cmd("run 600")
    early = shot("worksheet_rough_start")
    sim.cmd("run 4500")
    r_img = shot("worksheet_rough")
    redraw_ok("help: the rough sheet")
    cream = lambda img: (np.abs(card(img) - np.array([0xff, 0xfd, 0xf2])).sum(axis=2) < 7).mean()  # noqa: E731
    inked = lambda img: (card(img).sum(axis=2) < 300).mean()  # noqa: E731
    check(cream(r_img) > 0.55, f"the rough sheet covers the picture card ({cream(r_img):.2f} cream)")
    check(inked(r_img) > inked(early) + 0.005, f"its lines are written one by one ({inked(early):.3f} -> {inked(r_img):.3f} ink)")
    ev = tap((CARD[0] + CARD[2] // 2, CARD[1] + CARD[2] // 2))
    check(not any(e.startswith("lesson_tap") for e in ev), "a tap on the rough sheet sends nothing")
    g_lines, _ = rough.worked("add", 7, 5, "en", hide=True)
    sim.send("lqhelp", {"type": "quiz_help", "kind": "guided", "title": phrases.text("en", "help_guided"),
                        "lines": g_lines, "highlight": []})
    sim.cmd("run 3000")
    g_img = shot("worksheet_guided")
    redraw_ok("help: finish it together (the rough sheet stays to look at)")
    check(cream(g_img) > 0.55, "the example stays on the card while the child finishes their own sum")
    # "I don't know": the child's own sum worked out together, one small step at a time (kind "walk")
    w = rough.walk("add", 7, 5, "en")
    s1 = w["steps"][0]
    sim.send("lqhelp", {"type": "quiz_help", "kind": "walk", "title": phrases.text("en", "help_walk"), "highlight": [],
                        "lines": s1["lines"], "ask": s1["q"], "your_turn": s1["turn"], "walk": True, "new_from": 0})
    sim.cmd("run 4000")
    w1 = shot("worksheet_walk_1")
    redraw_ok("help: step by step on the paper (walk)")
    check(cream(w1) > 0.55, "the step-by-step paper covers the picture card")
    s2 = w["steps"][1]
    sim.send("lqhelp", {"type": "quiz_help", "kind": "walk", "title": phrases.text("en", "help_walk"), "highlight": [],
                        "lines": s2["lines"], "ask": s2["q"], "your_turn": s2["turn"], "walk": True, "new_from": 1})
    sim.cmd("run 150")
    w2a = shot("worksheet_walk_2_start")
    same = (np.abs(card(w2a)[: card(w2a).shape[0] // 4] - card(w1)[: card(w1).shape[0] // 4]).sum(axis=2) > 60).mean()
    check(same < 0.02, f"the line already written stays still on the next step ({same:.3f} of its rows changed)")
    sim.cmd("run 3000")
    w2 = shot("worksheet_walk_2")
    check(inked(w2) >= inked(w1) - 0.002, f"the next small step is written ({inked(w1):.3f} -> {inked(w2):.3f} ink)")
    explain = steps[1]
    epic = scenes.for_step(explain, "en")
    sim.send("lqhelp", {"type": "quiz_help", "kind": "explain", "title": "Let's learn it again",
                        "lines": explain["lines"], "highlight": explain["highlight"], "picture": epic})
    sim.cmd("run 4500")
    e_img = shot("worksheet_explain")
    redraw_ok("help: the lesson's step again")
    check(cream(e_img) < 0.3, "the lesson's picture replaces the rough sheet")
    diff = np.abs(card(e_img) - card(q_img)).sum(axis=2) > 60
    check(diff.mean() > 0.02 or epic["name"] == qpic["name"], f"the lesson's own picture is drawn again ({diff.mean():.2f} of the card changed)")
    sim.send("lqhelp", {"type": "quiz_help", "kind": "together", "title": "Let's solve it together",
                        "lines": ["Sunlight, water and carbon dioxide"], "highlight": ["Sunlight", "water"]})
    sim.cmd("run 2500")
    shot("worksheet_together")
    redraw_ok("help: the answer together")
    sim.send("lqhelp", {"type": "quiz_help", "kind": "hint", "title": "സൂചന", "lines": ["ഇത് സൂര്യനിൽ നിന്ന് വരുന്നു"],
                        "highlight": []})
    sim.cmd("run 1500")
    redraw_ok("help in Malayalam (said, not written)")
    sim.send("lqhelp", {"type": "quiz_help", "kind": "example", "title": "പരുക്കൻ ഷീറ്റ്", "highlight": [],
                        "lines": ["ഇലകൾ സൂര്യപ്രകാശം ഉപയോഗിക്കുന്നു."], "your_turn": "ഇലകൾക്ക് എന്താണ് വേണ്ടത്?"})
    sim.cmd("run 2500")
    m_img = shot("worksheet_rough_malayalam")
    redraw_ok("rough sheet in Malayalam (Mab Cat reads it out)")
    check(cream(m_img) > 0.55, "a Malayalam example still shows the rough sheet")
    sim.cmd("lclose")

    print("8. Fun corner (no curriculum yet): What is this?")
    from mabixai.backend.conversation import phrases
    from mabixai.backend.teaching import fun

    class Fun:
        id, title = None, phrases.text("en", "fun_title")

    intro = {"kind": "fun", "title": Fun.title, "lines": [phrases.text("en", "fun_line")],
             "say": phrases.text("en", "fun_go"), "picture": "star", "scene": ["star"], "highlight": []}
    sim.send("lesson", lesson_board.show_message("ses_1", Fun, [intro], 0, "en"))
    sim.cmd("run 3000")
    shot("fun_start")
    redraw_ok("fun corner card")
    for i, fq in enumerate(fun.questions(seed=3)[:3]):
        fq = fun.localize(fq, "en")
        fpic = fun.picture(fq, "en")
        check(len(fpic["shapes"]) <= 96 and [x["name"] for x in fpic["parts"]] == [fq["fun"]],
              f"{fq['fun']}: one drawing, within the robot's shape budget ({len(fpic['shapes'])} shapes)")
        out = sim.send("lquiz", {"text": fq["question"], "options": fq["options"], "picture": fpic})
        check("options=3" in out, f"three names to tap: {fq['options']}")
        sim.cmd("run 3500")
        if i == 0:
            shot("fun_question")
            ev = tap(at(fpic["parts"][0]))
            check(not any(e.startswith("lesson_tap") for e in ev), "a tap on the picture sends nothing (no name: it is the answer)")
        redraw_ok(f"What is this? ({fq['fun']})")
    sim.send("lqhelp", {"type": "quiz_help", "kind": "hint", "title": "A little hint", "highlight": [],
                        "lines": [fun.hint(fq, "en")]})
    sim.cmd("run 2000")
    shot("fun_hint")
    redraw_ok("fun corner clue")
    sim.cmd("lclose")

    print(f"\nscreenshots in {args.out}")
    if failures:
        print(f"{len(failures)} check(s) failed")
        sys.exit(1)
    print("all checks passed")


if __name__ == "__main__":
    main()
