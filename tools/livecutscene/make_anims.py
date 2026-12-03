#!/usr/bin/env python3
"""Makes the live cutscenes' joint animations (.bck) from their poses.

usage: tools/livecutscene/make_anims.py [--iso rom/GMSE01.iso] [--out mods/livecutscene] [pose.json ...]

A pose file (ext/livecutscene/anims/*.json) turns joints away from a frame of
one of the game's own animations, at key frames; what is written is a whole
animation for the model's skeleton, so it carries that frame of the game's
(the skeleton's lengths, the joints left alone) and is made from your disc
rather than kept in the repository.

  {"model": "/data/mario.szs:/bmd/ma_mdl1.bmd",   the skeleton (archive on the disc : file in it)
   "base":  "/data/mario.szs:/bck/ma_wait.bck",   the animation the pose starts from
   "base_frame": 0,
   "frames": 60, "loop": false,
   "turn": {"jnt_head": [[0, 0, 0, 0], [12, 0, 0, -40]]},    [frame, x, y, z] degrees about the joint's own axes
   "move": {"center":   [[0, 0, 0, 0], [8, 0, -10, 0]]}}     [frame, x, y, z] added to the joint's place

A joint's own x axis runs along its bone. Between keys the values ease in and
out; each animated joint is written with a key every frame.
"""
import argparse
import glob
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from j3d import Bck, bmd_joint_names, disc_file, rarc_files  # noqa: E402


def matrix(x, y, z):
    """J3D's rotation from Euler angles in degrees: about x, then y, then z."""
    sx, cx = math.sin(math.radians(x)), math.cos(math.radians(x))
    sy, cy = math.sin(math.radians(y)), math.cos(math.radians(y))
    sz, cz = math.sin(math.radians(z)), math.cos(math.radians(z))
    return [[cy * cz, sx * sy * cz - cx * sz, cx * sy * cz + sx * sz],
            [cy * sz, sx * sy * sz + cx * cz, cx * sy * sz - sx * cz],
            [-sy, sx * cy, cx * cy]]


def mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def euler(m, near):
    """Euler angles of a rotation, each within half a turn of `near`'s."""
    sy = -m[2][0]
    if abs(sy) < 0.99999:
        y = math.asin(sy)
        x = math.atan2(m[2][1], m[2][2])
        z = math.atan2(m[1][0], m[0][0])
    else:
        y = math.copysign(math.pi / 2, sy)
        x = math.atan2(-m[1][2], m[1][1])
        z = 0.0
    best = None
    # the same rotation the other way round, whichever is nearer
    for cand in ((x, y, z), (x + math.pi, math.pi - y, z + math.pi)):
        deg = []
        for c, n in zip(cand, near):
            d = math.degrees(c)
            d += 360.0 * round((n - d) / 360.0)
            deg.append(d)
        dist = sum((d - n) ** 2 for d, n in zip(deg, near))
        if best is None or dist < best[0]:
            best = (dist, deg)
    return best[1]


def eased(keys, frame):
    """The [x, y, z] of [frame, x, y, z] keys at `frame`, easing between them."""
    if frame <= keys[0][0]:
        return keys[0][1:]
    for a, b in zip(keys, keys[1:]):
        if frame <= b[0]:
            t = (frame - a[0]) / float(b[0] - a[0])
            t = t * t * (3 - 2 * t)
            return [p + (q - p) * t for p, q in zip(a[1:], b[1:])]
    return keys[-1][1:]


def baked(values):
    """Keys every frame from a value per frame, with the slope through each."""
    keys = []
    for f, v in enumerate(values):
        slope = (values[min(f + 1, len(values) - 1)] - values[max(f - 1, 0)]) / 2.0
        keys.append((float(f), v, slope, slope))
    return keys


def make(pose, iso, cache):
    def res(spec):
        arc, name = spec.split(':')
        if arc not in cache:
            cache[arc] = rarc_files(disc_file(iso, arc))
        return cache[arc][name.lower()]
    names = bmd_joint_names(res(pose['model']))
    base = Bck.read(res(pose['base']))
    at = pose.get('base_frame', 0)
    frames = pose['frames']
    joints = []
    for name, tracks in zip(names, base.joints):
        still = dict((t, [(0.0, Bck.sample(tracks[t], at), 0.0, 0.0)]) for t in Bck.TRACKS)
        turn, move = pose.get('turn', {}).get(name), pose.get('move', {}).get(name)
        if turn:
            own = [still[t][0][1] for t in ('rx', 'ry', 'rz')]
            rest = matrix(*own)
            values, near = [], own
            for f in range(frames):
                near = euler(mul(rest, matrix(*eased(turn, f))), near)
                values.append(near)
            for k, t in enumerate(('rx', 'ry', 'rz')):
                still[t] = baked([v[k] for v in values])
        if move:
            for k, t in enumerate(('tx', 'ty', 'tz')):
                still[t] = baked([still[t][0][1] + eased(move, f)[k] for f in range(frames)])
        joints.append(still)
    for kind in ('turn', 'move'):
        for name in pose.get(kind, {}):
            if name not in names:
                raise SystemExit('%s: no joint %s (the model has %s)' % (kind, name, ', '.join(names)))
    return Bck(frames, 2 if pose.get('loop') else 0, joints).write()


def main():
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--iso', default=None, help='your GMSE01 disc image (default: the one in rom/)')
    ap.add_argument('--out', default=os.path.join(root, 'mods', 'livecutscene'))
    ap.add_argument('poses', nargs='*')
    a = ap.parse_args()
    iso = a.iso
    if not iso:
        found = [p for p in glob.glob(os.path.join(root, 'rom', '*')) if p.lower().endswith(('.iso', '.gcm'))]
        if len(found) != 1:
            raise SystemExit('pass --iso /path/to/GMSE01.iso (rom/ has %d images)' % len(found))
        iso = found[0]
    poses = a.poses or sorted(glob.glob(os.path.join(root, 'ext', 'livecutscene', 'anims', '*.json')))
    os.makedirs(a.out, exist_ok=True)
    cache = {}
    for path in poses:
        with open(path) as f:
            pose = json.load(f)
        out = os.path.join(a.out, os.path.splitext(os.path.basename(path))[0] + '.bck')
        data = make(pose, iso, cache)
        with open(out, 'wb') as f:
            f.write(data)
        print('%s: %d frames, %d bytes' % (out, pose['frames'], len(data)))


if __name__ == '__main__':
    main()
