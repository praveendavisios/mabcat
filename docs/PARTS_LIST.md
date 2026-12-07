# Mab Cat: parts to buy

For one robot built around the **Waveshare ESP32-S3-Touch-LCD-4.3C**. The server runs on the existing PC
(RTX 5080), so it needs nothing new. Prices are rough Indian prices from late 2025. Check the shop before
buying.

## Why the camera is a separate board

The 4.3C has no camera connector, and its screen uses the pins a camera would need. So the camera is a
small second board, the **Seeed XIAO ESP32S3 Sense**, which sits behind a hole in the cat's forehead:

* It has its own ESP32-S3 with 8 MB PSRAM, so its pictures don't use the main board's memory. Memory on
  the main board is already tight.
* It talks to the server over Wi-Fi on its **own connection with its own short-lived device token**. The
  main board's firmware doesn't change.
* It's 21 × 17.8 mm (about 15 mm thick with the camera board fitted), small enough for the head.
* Camera: OV3660 (3 MP) on new stock; older stock may ship with an OV2640 (2 MP). Either is fine for
  snapshots. The lens has fixed focus.

**The camera software is not written yet.** Buying the board now is fine. Making it work is a new
milestone: firmware that takes a snapshot only when asked, and a server step that checks a parent's camera
consent before taking or keeping any picture. Pictures should not be recorded or stored on the board, so
it needs no SD card.

## Buy list

| # | Part | Qty | What to look for | About |
|---|---|---|---|---|
| 1 | Waveshare ESP32-S3-Touch-LCD-4.3C | 1 (have) | Optional spare. The "-BOX" version comes with a case and a battery | ₹3,500–4,500 |
| 2 | Speaker: **2030 Cavity Speaker Type B**, 8 Ω 2 W | 1 (+1 spare) | **Type B = 2-pin** 1.25 mm plug (PH1.25 / MX1.25), **not** the 4-pin type. A boxed (cavity) speaker distorts less than a bare cone. A distorted speaker makes the echo canceller misfire (the "she hears herself" problem) | ₹150–400 |
| 3 | Battery: 3.7 V **2000 mAh LiPo, 523450** (5.2 × 34 × 50 mm) | 1 (+1 spare) | Listing must mention a **protection circuit (PCM)**. Thin enough for the case. The board charges at about 580 mA, so a full charge takes about 4 h | ₹300–600 |
| 4 | Camera board: Seeed XIAO ESP32S3 **Sense** | 1 | Must be the **Sense** version (camera + mic expansion board). The plain XIAO ESP32S3 has no camera | ₹1,150–1,500 |
| 5 | Small stick-on heatsink for the XIAO | 1 | About 10 × 10 mm. The XIAO gets warm while the camera is on | ₹30–80 |
| 6 | Privacy cover for the camera | 1 | A sliding lens cover, or print one into the case. The child or parent can always see and close it | ₹50 / printed |
| 7 | Power switch | 1 | Small slide or rocker switch, wired into the battery's + lead | ₹20–50 |
| 8 | 2-pin 1.25 mm female connector with wire | 4 | For the battery (and speaker) if their plugs don't fit the board, plus heat-shrink tubing (2–3 mm, 1 small pack) to cover the joints | ₹100–200 |
| 9 | USB-C data cable | 2 | Data, not charge-only: one for the main board, one for the XIAO | ₹150–300 each |
| 10 | 5 V 2 A USB-C charger | 1 | For charging the robot | ₹300–500 |
| 11 | Screws, standoffs | 1 kit | M2 and M2.5 nylon or brass standoff kit | ₹200–400 |
| 12 | Double-sided foam tape, hot glue | — | For mounting the speaker and the XIAO | ₹100–200 |
| 13 | Case | 1 | 3D-printed cat body (PLA or PETG), or the 4.3C-BOX case. Leave holes for the speaker, the microphones, the camera, USB-C and the switch | printed |

Rough total for items 2–12: **₹3,000–5,000**, or about ₹7,000–9,000 with a new main board.

## Optional (later)

| Part | Qty | Notes |
|---|---|---|
| CR927 coin cell | 1 | For the board's clock. Not needed: the time comes from the network |
| 2 × SG90 micro servos + 5 V supply | 2 | Moving ears (the server already sends ear positions). Drive them from the XIAO's free pins, not the 4.3C. Pins and power must be checked against the schematics first. No firmware yet |
| OV5640 autofocus camera for the XIAO | 1 | Only if reading a notebook page from close up turns out to be too blurry with the fixed-focus camera. Check that it's sold for the XIAO ESP32S3 Sense before buying |

## Don't buy

* An OV2640/OV5640 module for the 4.3C itself: there is no free connector or pins for it.
* A microSD card for the camera: pictures are not to be stored on the robot.
* Another microphone: the 4.3C already has two (ES7210).

## Before wiring

* **Battery polarity:** MX1.25 batteries from different sellers can have red and black swapped. Check with a
  multimeter that red goes to the "+" printed next to the board's BAT connector **before** plugging in.
  Reversed, it can destroy the charger.
* **Powering the XIAO from the robot's battery:** the wiring will be taken from the Waveshare 4.3C and Seeed
  schematics before anything is connected. No pin is assumed from another board. Until then, power the XIAO
  with its own USB-C cable on the bench.
* The speaker, battery and camera are bought for the 4.3C as it is. No changes to the main board.
