#!/usr/bin/env python3
"""Evaluates the [Trace] lines of L4D2VR_TRACE_PORTAL=1 (l4d2vr_debug.log) around a passage.

With the headset and the hand held still, each frame should show the same offsets:
  eye   = left eye relative to the game's eye, in the axes of the game's view (forward, right,
          up); an eye in a portal (marked 'P') is seen from its other side, so it differs then
  gun   = gun (before a portal moves it for an eye) relative to the game's eye, same axes
  ipd   = right eye relative to the left one, in the left eye's axes
  dyaw  = change of the left eye's yaw since the previous frame (the passage turns it once)
  step  = distance the left eye moved since the previous frame (walking speed, or the jump)
A frame that differs from its neighbours is a twitch. 'J': the frame the view turned.

Usage: trace_portal.py [l4d2vr_debug.log]
"""
import math
import os
import re
import sys

LOG = sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser(
    '~/.local/share/Steam/steamapps/common/Portal Reloaded/l4d2vr_debug.log')


def vec(text):
    return [float(v) for v in text.split(',')]


def axes(angles):
    p, y, r = (math.radians(a) for a in angles)
    sp, cp, sy, cy, sr, cr = math.sin(p), math.cos(p), math.sin(y), math.cos(y), math.sin(r), math.cos(r)
    forward = (cp * cy, cp * sy, -sp)
    right = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    up = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return forward, right, up


def local(d, angles):
    return tuple(sum(a * b for a, b in zip(d, axis)) for axis in axes(angles))


def sub(a, b):
    return [x - y for x, y in zip(a, b)]


def fmt(v):
    return '(' + ','.join(f'{x:7.2f}' for x in v) + ')'


frames = []
for line in open(LOG, errors='replace'):
    if line.startswith('[Trace]'):
        fields = dict(re.findall(r'(\w+)=(\S+)', line))
        frames.append({k: (int(v) if k in ('n', 'jump') else vec(v)) for k, v in fields.items()})

seen = set()
prev = None
print(' n    J  eye (f,r,u)               gun (f,r,u)               ipd (f,r,u)                 dyaw    step')
for f in frames:
    if f['n'] in seen:
        continue
    seen.add(f['n'])
    eye = local(sub(f['L'], f['game']), f['Ga'])
    gun = local(sub(f['gun'], f['game']), f['Ga'])
    ipd = local(sub(f['R'], f['L']), f['La'])
    portal = 'P' if math.dist(f['L'], f['game']) > 40 else ' '
    dyaw = step = 0.0
    if prev:
        dyaw = (f['La'][1] - prev['La'][1] + 180) % 360 - 180
        step = math.dist(f['L'], prev['L'])
    print(f"{f['n']:4d} {'J' if f['jump'] else ' '}{portal} {fmt(eye)} {fmt(gun)} {fmt(ipd)} {dyaw:7.2f} {step:7.2f}")
    prev = f
