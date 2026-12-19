#!/usr/bin/env python3
"""Make a scripted-input file for the headless host: mkin.py START "[(BTN,count,hold,gap),...]" > in.txt
Each step presses BTN `count` times, holding it `hold` frames and then waiting `gap` frames.
Output lines: "frame buttons" (button state changes)."""
import sys
A, B, X, Y, L_, R_, START, SELECT = 1, 2, 4, 8, 16, 32, 64, 128
L, R, U, D = 256, 512, 1024, 2048

frame = int(sys.argv[1])
steps = eval(sys.argv[2])
for btn, count, hold, gap in steps:
    for _ in range(count):
        print(frame, btn)
        frame += hold
        print(frame, 0)
        frame += gap
