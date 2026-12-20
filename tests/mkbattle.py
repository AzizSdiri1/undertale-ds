#!/usr/bin/env python3
"""Write the battle test routes (frame buttons), used by the PC host (-input) and the DS autoplay build.

Both follow route_dodge2.txt (intro, Flowey) back to the overworld, then start a battle directly
with a route command (see route_command in world.c):
  route_dummy.txt    the Dummy (group 2): FIGHT target menu, back, ACT -> Dummy -> its options; stays there
  route_froggit.txt  a Froggit (group 4): several turns of FIGHT / ACT with its attacks in between
"""
import os

HERE = os.path.dirname(os.path.abspath(__file__))
A, B, X, Y, L_, R_, START, SELECT = 1, 2, 4, 8, 16, 32, 64, 128
L, R, U, D = 256, 512, 1024, 2048
OBJ_BATTLER = 143


def base():
    ev = [tuple(map(int, l.split())) for l in open(os.path.join(HERE, 'route_dodge2.txt')) if l.strip()]
    return [e for e in ev if e[0] < 4700]


class Route:
    def __init__(self, group):
        self.ev = base()
        self.f = 4700
        self.ev.append((self.f, 0x80000000 | (OBJ_BATTLER << 12) | group))
        self.f += 1
        self.ev.append((self.f, 0))
        self.f += 150

    def press(self, b, wait=20):
        self.ev.append((self.f, b))
        self.f += 2
        self.ev.append((self.f, 0))
        self.f += wait

    def hold(self, b, n):
        self.ev.append((self.f, b))
        self.f += n
        self.ev.append((self.f, 0))

    def wait(self, n):
        self.f += n

    def save(self, name):
        with open(os.path.join(HERE, name), 'w', newline='\n') as f:
            f.writelines('%d %d\n' % e for e in self.ev)
        print(name, len(self.ev), 'events, ends at frame', self.f)


r = Route(2)
r.press(A, 60)        # FIGHT: target list
r.press(B, 30)        # back
r.press(R)            # ACT
r.press(A, 60)        # target list
r.press(A, 60)        # the Dummy's options
r.save('route_dummy.txt')

r = Route(4)
for turn in range(4):
    r.press(A, 30)        # FIGHT
    r.press(A, 40)        # target
    r.press(A, 120)       # stop the attack bar
    for k in range(12):   # dodge during the enemy's turn
        r.hold([L, R, U, D][k % 4], 15)
    r.wait(60)
    r.press(A, 40)        # skip text
r.save('route_froggit.txt')
