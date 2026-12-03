"""Reading the game's files for the live cutscene tools: a file off the disc
image, a file out of a RARC archive (Yaz0 or not), and BCK joint animations
(J3D1bck1: read, sample, write). Standard library only."""
import struct


def disc_file(iso_path, path):
    """The bytes of `path` (as on the disc, case-insensitive) in a GameCube image."""
    with open(iso_path, 'rb') as f:
        def rd(o, n):
            f.seek(o)
            return f.read(n)
        fst_off, fst_size = struct.unpack('>II', rd(0x424, 8))
        fst = rd(fst_off, fst_size)
        n = struct.unpack('>I', fst[8:12])[0]
        strs = fst[n * 12:]
        stack = [(n, '')]
        i = 1
        while i < n:
            while i >= stack[-1][0]:
                stack.pop()
            w, a, b = struct.unpack('>III', fst[i * 12:i * 12 + 12])
            o = w & 0xffffff
            name = strs[o:strs.index(b'\0', o)].decode('latin1')
            if w >> 24:
                stack.append((b, stack[-1][1] + '/' + name))
            elif (stack[-1][1] + '/' + name).lower() == path.lower():
                return rd(a, b)
            i += 1
    raise KeyError(path)


def yaz0(src):
    if src[:4] != b'Yaz0':
        return src
    total = struct.unpack('>I', src[4:8])[0]
    out = bytearray()
    p = 16
    while len(out) < total:
        code = src[p]
        p += 1
        for _ in range(8):
            if len(out) >= total:
                break
            if code & 0x80:
                out.append(src[p])
                p += 1
            else:
                b1, b2 = src[p], src[p + 1]
                p += 2
                dist = ((b1 & 0xf) << 8 | b2) + 1
                ln = b1 >> 4
                if ln == 0:
                    ln = src[p] + 0x12
                    p += 1
                else:
                    ln += 2
                for _ in range(ln):
                    out.append(out[-dist])
            code = (code << 1) & 0xff
    return bytes(out)


def rarc_files(arc):
    """{path in the archive, lower case: bytes} of a RARC archive (Yaz0 or not)."""
    d = yaz0(arc)
    data0 = struct.unpack('>I', d[0x0c:0x10])[0] + 0x20
    _, noff, _, eoff, _, soff = struct.unpack('>IIIIII', d[0x20:0x38])
    noff += 0x20
    eoff += 0x20
    soff += 0x20

    def s(o):
        return d[soff + o:d.index(b'\0', soff + o)].decode('latin1')
    files = {}

    def walk(ni, path):
        _, _, _, cnt, first = struct.unpack('>4sIHHI', d[noff + ni * 16:noff + ni * 16 + 16])
        for k in range(first, first + cnt):
            _, _, tn, do, sz = struct.unpack('>HHIII', d[eoff + k * 20:eoff + k * 20 + 16])
            name = s(tn & 0xffffff)
            if (tn >> 24) & 2:
                if name not in ('.', '..'):
                    walk(do, path + '/' + name)
            else:
                files[(path + '/' + name).lower()] = d[data0 + do:data0 + do + sz]
    walk(0, '')
    return files


def bmd_joint_names(bmd):
    p = 0x20
    while p < len(bmd):
        tag, size = bmd[p:p + 4], struct.unpack('>I', bmd[p + 4:p + 8])[0]
        if tag == b'JNT1':
            cnt = struct.unpack('>H', bmd[p + 8:p + 10])[0]
            t = p + struct.unpack('>I', bmd[p + 0x14:p + 0x18])[0]
            names = []
            for k in range(cnt):
                so = struct.unpack('>H', bmd[t + 4 + k * 4 + 2:t + 4 + k * 4 + 4])[0]
                names.append(bmd[t + so:bmd.index(b'\0', t + so)].decode('latin1'))
            return names
        p += size
    raise ValueError('no JNT1')


class Bck:
    """A joint animation: per joint, nine tracks (scale x, rotation x in
    degrees, translation x, then y and z), each a list of keys (frame, value,
    tangent in, tangent out), tangents in units a frame."""
    TRACKS = ('sx', 'rx', 'tx', 'sy', 'ry', 'ty', 'sz', 'rz', 'tz')

    def __init__(self, frames, loop, joints):
        self.frames, self.loop, self.joints = frames, loop, joints

    @staticmethod
    def read(data):
        assert data[:8] == b'J3D1bck1', data[:8]
        p = 0x20
        assert data[p:p + 4] == b'ANK1'
        loop, shift, frames, njoint, nscale, nrot, ntrans = struct.unpack('>BBHHHHH', data[p + 8:p + 0x14])
        joff, soff, roff, toff = [p + o for o in struct.unpack('>IIII', data[p + 0x14:p + 0x24])]
        rscale = (1 << shift) * 180.0 / 32768.0
        scales = struct.unpack('>%df' % nscale, data[soff:soff + 4 * nscale])
        rots = struct.unpack('>%dh' % nrot, data[roff:roff + 2 * nrot])
        trans = struct.unpack('>%df' % ntrans, data[toff:toff + 4 * ntrans])

        def track(count, index, tan, table, unit):
            if count == 1:
                return [(0.0, table[index] * unit, 0.0, 0.0)]
            keys = []
            step = 4 if tan else 3
            for k in range(count):
                v = table[index + k * step:index + k * step + step]
                keys.append((float(v[0]), v[1] * unit, v[2] * unit, v[step - 1] * unit))
            return keys
        joints = []
        for j in range(njoint):
            e = struct.unpack('>27H', data[joff + j * 54:joff + j * 54 + 54])
            tracks = {}
            for k, name in enumerate(Bck.TRACKS):
                count, index, tan = e[k * 3:k * 3 + 3]
                kind = name[0]
                tracks[name] = track(count, index, tan, scales if kind == 's' else rots if kind == 'r' else trans,
                                     rscale if kind == 'r' else 1.0)
            joints.append(tracks)
        return Bck(frames, loop, joints)

    @staticmethod
    def sample(keys, frame):
        """The track's value at `frame` (cubic Hermite between keys, as J3D)."""
        if len(keys) == 1 or frame <= keys[0][0]:
            return keys[0][1]
        if frame >= keys[-1][0]:
            return keys[-1][1]
        for a, b in zip(keys, keys[1:]):
            if a[0] <= frame <= b[0]:
                length = b[0] - a[0]
                t = (frame - a[0]) / length
                t2, t3 = t * t, t * t * t
                return ((2 * t3 - 3 * t2 + 1) * a[1] + (-2 * t3 + 3 * t2) * b[1]
                        + (t3 - 2 * t2 + t) * length * a[3] + (t3 - t2) * length * b[2])
        return keys[-1][1]

    def write(self):
        scales, rots, trans = [], [], []
        shift = 0
        peak = max(abs(k[1]) for j in self.joints for n in ('rx', 'ry', 'rz') for k in j[n])
        while peak >= 180.0 * (1 << shift):
            shift += 1
        runit = 32768.0 / 180.0 / (1 << shift)

        def s16(x):
            return max(-32768, min(32767, int(round(x))))

        def put(keys, table, unit, integer):
            conv = (lambda x: s16(x * unit)) if integer else (lambda x: x * unit)
            if len(keys) == 1:
                vals = [conv(keys[0][1])]
            else:
                vals = []
                for f, v, tin, tout in keys:
                    # keys with both tangents: the frame is stored as the table's type
                    vals += [s16(f) if integer else f, conv(v), conv(tin), conv(tout)]
            # a single value already in the table is shared
            if len(vals) == 1 and vals[0] in table:
                return 1, table.index(vals[0]), 0
            index = len(table)
            table += vals
            return len(keys), index, 1 if len(keys) > 1 else 0
        entries = b''
        for j in self.joints:
            e = []
            for name in Bck.TRACKS:
                kind = name[0]
                e += put(j[name], scales if kind == 's' else rots if kind == 'r' else trans,
                         runit if kind == 'r' else 1.0, kind == 'r')
            entries += struct.pack('>27H', *e)

        def pad(b, n=4):
            return b + b'\0' * (-len(b) % n)
        joff = 0x40
        soff = joff + len(pad(entries))
        sdata = pad(struct.pack('>%df' % len(scales), *scales))
        roff = soff + len(sdata)
        rdata = pad(struct.pack('>%dh' % len(rots), *rots))
        toff = roff + len(rdata)
        tdata = struct.pack('>%df' % len(trans), *trans)
        body = pad(pad(entries) + sdata + rdata + tdata, 32)
        head = struct.pack('>4sIBBHHHHHIIII', b'ANK1', 0x40 + len(body), self.loop, shift, self.frames, len(self.joints),
                           len(scales), len(rots), len(trans), joff, soff, roff, toff)
        head = head + b'\0' * (0x40 - len(head))
        size = 0x20 + len(head) + len(body)
        return b'J3D1bck1' + struct.pack('>II', size, 1) + b'\xff' * 16 + head + body
