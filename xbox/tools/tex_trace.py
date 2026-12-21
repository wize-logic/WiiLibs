#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reads the texture event trace (wl/platform/tex_trace.h: the switch "textrace", WL_XB_TEXTRACE on the host).

  tex_trace.py TRACE [SHOT.bmp]       per frame, the draws and the textures bound with their history, and flags
  tex_trace.py --diff A B             the binds that differ between two traces (the Wii's and the host's of one
                                      script, deterministic), frame by frame from each one's shot frame

A trace is textrace-<N>.txt: '#' header lines, then one event a line: seq frame draw KIND a w0 w1 ... (hex; the
words left out are 0). The words of each kind are tex_trace.h's. Flags:
  WRITTEN   a draw reads a texture whose memory was written (made, a stand-in, an EFB copy) after GX's texture
            cache was last invalidated
  SHARED    a draw reads two maps whose texture memory regions overlap (or a TLUT inside one) (the Wii's)
  UNMADE    a texture bound whose image was freed or evicted, or never made in the trace while it covers the run
            (a render target's, serial bit 31, is written by EFB copies the hot ring may have lost: not counted);
            a partial trace ('since: 10 s') holds only the life events since the dump before it, so the run's
            earlier traces beside it (textrace-<k>.txt, k lower) are read for what was made before (--no-earlier)
  RGBA8     an RGBA8 texture whose even and odd halves differ in size (the Wii's)
  MAPIMAGE  a GX map read for a stage holds another image than the stage bound
  CHANGED   an image's bytes changed since it was made (option 2)
"""
import argparse
import os
import struct
import sys
from collections import defaultdict

GX_FORMATS = {0: "I4", 1: "I8", 2: "IA4", 3: "IA8", 4: "RGB565", 5: "RGB5A3", 6: "RGBA8", 8: "C4", 9: "C8",
              10: "C14X2", 14: "CMPR"}
# the host's registers are gx_shadow.c's model: image 0's format WlGxTexFormat, mode 1 the levels
WL_FORMATS = {0: "I4", 1: "I8", 2: "IA4", 3: "IA8", 4: "RGB565", 5: "RGB5A3", 6: "RGBA8", 7: "CMPR", 8: "C4", 9: "C8"}
FILTERS = {0: "near", 1: "near-mip-near", 2: "near-mip-lin", 4: "lin", 5: "lin-mip-near", 6: "lin-mip-lin"}
COPIES = {1: "park", 2: "park-z", 3: "resolve", 4: "kept-frame", 5: "restore"}
INVALS = {0: "direct", 1: "after-copy", 2: "restore", 3: "setup", 4: "tex-invalidate"}
SEEN = ["stood-in", "hidden", "put-off", "made", "made-again", "evicted", "in-use", "smaller", "tmem", "mip",
        "dropped", "screen", "white"]
LIFE = {"MADE", "EVICT", "FREE", "PUTOFF", "REFUSED", "STANDIN", "CLEAR", "REGIONS", "CHANGED"}


class Event:
    __slots__ = ("seq", "frame", "draw", "kind", "a", "w")

    def __init__(self, seq, frame, draw, kind, a, w):
        self.seq, self.frame, self.draw, self.kind, self.a, self.w = seq, frame, draw, kind, a, w


class Trace:
    def __init__(self, path):
        self.path = path
        self.header = {}
        self.events = []
        self.platform = "?"
        self.whole = False
        self.label = ""
        self.ended = False
        with open(path, encoding="ascii", errors="replace") as f:
            for line in f:
                if line.startswith("#"):
                    self._header(line[1:].strip())
                    continue
                p = line.split()
                if len(p) < 5:
                    continue
                try:
                    w = [int(x, 16) for x in p[5:]] + [0] * (7 - len(p[5:]))
                    self.events.append(Event(int(p[0]), int(p[1]), int(p[2]), p[3], int(p[4], 16), w))
                except ValueError:
                    continue

    def _header(self, h):
        p = h.split()
        if p[:1] == ["textrace"] and len(p) >= 4:
            self.platform = p[2]
            self.whole = p[3].startswith("whole")
            self.label = h.split(":", 1)[1].strip() if ":" in h else ""
        elif p[:1] == ["frame"]:
            for i in range(0, len(p) - 1, 2):
                self.header[p[i]] = p[i + 1]
        elif p[:1] == ["end"]:
            self.ended = True

    def asked(self):
        a = int(self.header.get("asked", "0"))
        return a

    def first_dump(self):
        """whether this is the run's first trace (textrace-0.txt): its life ring then covers the run from its start"""
        return os.path.basename(self.path) == "textrace-0.txt"

    def life_whole(self):
        """whether the life ring holds every life event since the trace began"""
        v = self.header.get("life", "0/0").split("/")
        return len(v) == 2 and v[0] == v[1]


def region(word):
    """an even/odd register: (base, bytes) in texture memory"""
    base = (word & 0x7FFF) << 5
    code = (word >> 15) & 7
    size = {3: 0x8000, 4: 0x20000, 5: 0x80000}.get(code, 0)
    return base, size


def tlut_region(word, fmt=9):
    """a TLUT register: (base, bytes) in texture memory; GX copies each entry 16 times as it loads a TLUT, so the
    table a texture of `fmt` indexes takes 16 entries x 32 bytes (C4), 256 (C8: 8K) or 16K entries (C14X2)
    (the RVL SDK's GX.pdf 8.6.3, p76)"""
    entries = {8: 16, 9: 256, 10: 16384}.get(fmt, 256)
    return 0x80000 + ((word & 0x3FF) << 9), entries * 32


def mipmapped(regs):
    """whether a map's registers filter between levels (mode 0's min filter a mip one, mode 1's max LOD above 0)"""
    return ((regs[0] >> 5) & 7) in (1, 2, 5, 6) and ((regs[1] >> 8) & 0xFF) != 0


def image_addr(regs):
    return ((regs[5] & 0xFFFFFF) << 5) & 0x1FFFFFFF


def regs_text(regs, platform):
    m0, m1, i0, ev, od, i3, tl = regs
    fmt = (i0 >> 20) & 15
    w, h = (i0 & 0x3FF) + 1, ((i0 >> 10) & 0x3FF) + 1
    minf, magf = (m0 >> 5) & 7, (m0 >> 4) & 1
    bias = ((m0 >> 9) & 0xFF)
    bias = (bias - 256 if bias & 0x80 else bias) / 32.0
    if platform == "wii":
        lod = "lod %.2f..%.2f bias %.2f" % ((m1 & 0xFF) / 16.0, ((m1 >> 8) & 0xFF) / 16.0, bias)
        name = GX_FORMATS.get(fmt, fmt)
    else:
        lod = "levels %d bias %.2f" % (m1, bias)
        name = WL_FORMATS.get(fmt, fmt)
    s = "%s %dx%d %s/%s %s img %08x" % (name, w, h, FILTERS.get(minf, minf),
                                       "lin" if magf else "near", lod, image_addr(regs))
    if platform == "wii":
        eb, es = region(ev)
        ob, os_ = region(od)
        s += " even %05x+%dK odd %05x+%dK" % (eb, es >> 10, ob, os_ >> 10)
        if tl:
            s += " tlut %05x" % tlut_region(tl)[0]
    else:
        s += " set %d tlut-slot %d" % (ev - 1, tl)
    return s


def causes_text(c):
    return "+".join(n for i, n in enumerate(SEEN) if c & (1 << i)) or "-"


class Walk:
    """the trace replayed: GX's maps, the logical maps, the images' last writes, the invalidates, per draw"""

    def __init__(self, t, prior=None):
        self.t = t
        # (life events of the run's earlier traces, before this one's first: a partial trace's life ring holds only
        # the events since the dump before it, so an image made before then is known from those)
        self.prior = prior or []
        self.map_regs = {}       # map -> regs as last loaded
        self.logical = {}        # logical map -> map
        # (a frame's first bind of a stage or a map is in the trace, the same again in the frame not: what is
        # bound stays until another bind)
        self.binds = {}          # stage -> its last BIND
        self.alpha = {}          # stage -> its alpha apart (logical map stage + 4) bound after it
        self.writes = {}         # image address -> (seq, what, bytes)
        self.life = defaultdict(list)  # image address -> life events
        self.by_phys = defaultdict(list)  # guest address -> life events
        self.last_inval = 0
        # (the first event of the hot ring: a write before it may have had an invalidate the ring lost)
        self.hot_start = min((e.seq for e in t.events if e.kind not in LIFE), default=0)
        self.draws = []          # (event, [(stage, bind, map, regs)], flags)

    def run(self):
        t = self.t
        for e in self.prior:
            if e.kind in ("MADE", "STANDIN"):
                self.life[e.w[3]].append(e)
                if e.kind == "MADE":
                    self.by_phys[e.w[0]].append(e)
            elif e.kind in ("EVICT", "FREE", "CHANGED"):
                self.life[e.w[3]].append(e)
            elif e.kind == "COPY":
                self.life[e.w[0]].append(e)
        for e in t.events:
            k = e.kind
            if k == "MADE":
                self.writes[e.w[3]] = (e.seq, "made", e.w[4] & 0xFFFFFF)
                self.life[e.w[3]].append(e)
                self.by_phys[e.w[0]].append(e)
            elif k == "STANDIN":
                self.writes[e.w[3]] = (e.seq, "stand-in", e.w[4])
                self.life[e.w[3]].append(e)
            elif k in ("EVICT", "FREE", "CHANGED"):
                self.life[e.w[3]].append(e)
                if e.w[0]:
                    self.by_phys[e.w[0]].append(e)
            elif k in ("PUTOFF", "REFUSED"):
                self.by_phys[e.w[0]].append(e)
            elif k == "COPY":
                self.writes[e.w[0]] = (e.seq, "copy " + COPIES.get(e.a, str(e.a)), e.w[3])
                self.life[e.w[0]].append(e)
            elif k == "INVAL":
                self.last_inval = e.seq
            elif k == "GXLOAD":
                self.map_regs[e.a & 15] = list(e.w)
            elif k == "GXMAP":
                lg, m, held = e.a & 7, (e.a >> 3) & 7, (e.a >> 6) & 1
                self.logical[lg] = m
                if held and any(e.w):
                    self.map_regs[m] = list(e.w)  # (what the map holds, as the trace knew it)
                if lg >= 4:
                    self.alpha[lg - 4] = True
            elif k == "FORGET":
                pass
            elif k == "BIND":
                if e.w[3] or e.w[5]:
                    self.binds[e.a] = e
                    self.alpha[e.a] = False
            elif k == "DRAW":
                self.draws.append(self.draw(e))

    def written_after_inval(self, addr):
        w = self.writes.get(addr)
        return w if w and w[0] > max(self.last_inval, self.hot_start) else None

    def draw(self, e):
        flags = []
        maps = []
        read = [s for s in range(4) if (e.w[6] >> s) & 1]
        read += [s + 4 for s in read if self.alpha.get(s)]
        for lg in read:
            m = self.logical.get(lg)
            regs = self.map_regs.get(m)
            maps.append((lg, m, regs))
        stages = []
        for s in range(4):
            b = self.binds.get(s)
            if b is None or not (e.w[6] >> s) & 1:
                continue
            m = self.logical.get(s)
            regs = self.map_regs.get(m)
            stages.append((s, b, m, regs))
            img = b.w[3]
            if img:
                if regs is not None and image_addr(regs) != img & 0x1FFFFFE0:
                    flags.append("MAPIMAGE stage %d map %d holds %08x, bound %08x" % (s, m, image_addr(regs), img))
                w = self.written_after_inval(img)
                if w:
                    flags.append("WRITTEN stage %d image %08x (%s at seq %d, last invalidate seq %d)" %
                                 (s, img, w[1], w[0], self.last_inval))
                life = self.life.get(img, [])
                last = life[-1] if life else None
                if last is not None and last.kind in ("FREE", "EVICT"):
                    flags.append("UNMADE stage %d image %08x: %s at seq %d" % (s, img, last.kind, last.seq))
                elif (last is None and self.t.life_whole() and (b.w[5] & 1) == 0 and not b.w[6] & 0x80000000 and
                      img not in self.writes and (self.t.whole or self.prior or self.t.first_dump())):
                    flags.append("UNMADE stage %d image %08x: never made in the trace" % (s, img))
                if last is not None and last.kind == "CHANGED":
                    flags.append("CHANGED stage %d image %08x: hash %08x made, %08x now" % (s, img, last.w[5], last.w[6]))
        if self.t.platform == "wii":
            spans = []
            for lg, m, regs in maps:
                if regs is None:
                    continue
                fmt = (regs[2] >> 20) & 15
                eb, es = region(regs[3])
                ob, os_ = region(regs[4])
                if fmt == 6 and es != os_:
                    flags.append("RGBA8 map %d even %dK odd %dK" % (m, es >> 10, os_ >> 10))
                if fmt == 6 and mipmapped(regs):
                    # (a mipmapped 32-bit texture takes even + odd bytes at each half: man GXInitTexCacheRegion's
                    # allocation table, GX.pdf 8.6.2 p76)
                    es = os_ = es + os_
                spans.append((m, "even", eb, es))
                spans.append((m, "odd", ob, os_))
                if regs[6]:
                    tb, ts = tlut_region(regs[6], fmt)
                    spans.append((m, "tlut", tb, ts))
            seen = set()
            for i, a in enumerate(spans):
                for b in spans[i + 1:]:
                    if a[0] == b[0] or not a[3] or not b[3]:
                        continue
                    if a[2] < b[2] + b[3] and b[2] < a[2] + a[3]:
                        key = (a[0], a[1], b[0], b[1])
                        if key not in seen:
                            seen.add(key)
                            flags.append("SHARED map %d %s %05x+%dK and map %d %s %05x+%dK" %
                                         (a[0], a[1], a[2], a[3] >> 10, b[0], b[1], b[2], b[3] >> 10))
        return e, stages, flags


def history(walk, img, phys, upto):
    out = []
    for e in walk.life.get(img, []) + walk.by_phys.get(phys, []):
        if e.seq <= upto:
            out.append(e)
    out.sort(key=lambda e: e.seq)
    seen = set()
    res = []
    for e in out:
        if e.seq not in seen:
            seen.add(e.seq)
            res.append(e)
    return res


def life_text(e):
    w = e.w
    if e.kind == "MADE":
        return "f%d MADE %dx%d gxc %d levels %d %d B at %08x texels %08x image %08x" % (
            e.frame, w[2] & 0xFFFF, w[2] >> 16, e.a, w[4] >> 24, w[4] & 0xFFFFFF, w[3], w[5], w[6])
    if e.kind == "EVICT":
        return "f%d EVICT %08x%s" % (e.frame, w[3], " (GPU may read)" if e.a else "")
    if e.kind == "FREE":
        return "f%d FREE %08x" % (e.frame, w[3])
    if e.kind == "STANDIN":
        return "f%d STANDIN rgba %08x at %08x" % (e.frame, w[5], w[3])
    if e.kind == "COPY":
        return "f%d COPY %s %dx%d -> %08x" % (e.frame, COPIES.get(e.a, e.a), w[1] & 0xFFFF, w[1] >> 16, w[0])
    if e.kind == "CHANGED":
        return "f%d CHANGED hash %08x -> %08x" % (e.frame, w[5], w[6])
    return "f%d %s %s" % (e.frame, e.kind, " ".join("%x" % x for x in w if x))


def bmp_size(path):
    try:
        with open(path, "rb") as f:
            head = f.read(26)
    except OSError:
        return None
    if len(head) < 26 or head[:2] != b"BM":
        return None
    return struct.unpack("<ii", head[18:26])


def earlier_life(t):
    """the life events of the same run's earlier traces (textrace-<k>.txt beside it, k below this one's number)
    that come before this trace's first event: a partial trace ('since: 10 s') holds only the life events since
    the dump before it"""
    name = os.path.basename(t.path)
    if not (name.startswith("textrace-") and name.endswith(".txt")):
        return []
    try:
        n = int(name[len("textrace-"):-len(".txt")])
    except ValueError:
        return []
    first = min((e.seq for e in t.events), default=0)
    out = []
    for k in range(n):
        p = os.path.join(os.path.dirname(t.path), "textrace-%d.txt" % k)
        if not os.path.exists(p):
            continue
        out += [e for e in Trace(p).events if e.kind in ("MADE", "STANDIN", "EVICT", "FREE", "CHANGED", "COPY") and
                e.seq < first]
    out.sort(key=lambda e: e.seq)
    dedup, seen = [], set()
    for e in out:
        if e.seq not in seen or e.kind == "MADE":
            seen.add(e.seq)
            dedup.append(e)
    return dedup


def report(args):
    t = Trace(args.trace)
    walk = Walk(t, [] if args.no_earlier else earlier_life(t))
    walk.run()
    frames = sorted({e.frame for e in t.events if e.kind == "DRAW"})
    asked = t.asked()
    print("%s: %s %s trace '%s', %d events, frames %s..%s, asked at frame %d%s" % (
        t.path, t.platform, "whole" if t.whole else "partial", t.label, len(t.events),
        frames[0] if frames else "-", frames[-1] if frames else "-", asked, "" if t.ended else " (TRUNCATED)"))
    hot = [e for e in t.events if e.kind not in LIFE]
    if hot and t.label.startswith("shot") and hot[0].frame >= asked:
        print("warning: the hot ring begins in frame %d: the picture's frame %d is not whole in it" %
              (hot[0].frame, asked))
    if args.shot:
        size = bmp_size(args.shot)
        print("picture %s: %s; it shows frame %d (the Wii's shot; the host's screenshot frame %d)" % (
            args.shot, "%dx%d" % size if size else "not a BMP", asked, asked + 1))
    if args.frames:
        want = set(int(x) for x in args.frames.split(","))
    elif t.label.startswith("shot"):
        want = {asked, asked + 1}
    else:
        want = set(frames[-2:])
    counts = defaultdict(int)
    flagged = 0
    for e, stages, flags in walk.draws:
        for f in flags:
            counts[f.split()[0]] += 1
        if e.frame not in want:
            continue
        if args.flagged and not flags:
            continue
        flagged += 1 if flags else 0
        if args.brief and not flags:
            continue
        print("f%d d%d prog %08x layout %x%s" % (e.frame, e.draw, e.w[0], e.w[1],
                                                 " HIDDEN" if e.a & 1 else "" + (" approx" if e.a & 2 else "")))
        for s, b, m, regs in stages:
            print("  stage %d: %08x fmt %08x %s serial %d causes %s" % (s, b.w[0], b.w[1], "%dx%d" % (
                b.w[2] & 0xFFFF, b.w[2] >> 16), b.w[6], causes_text(b.w[5])))
            print("    map %s: %s" % (m, regs_text(regs, t.platform) if regs else "?"))
            if not args.no_history:
                for h in history(walk, b.w[3], b.w[0], e.seq)[-args.history:]:
                    print("      " + life_text(h))
        for f in flags:
            print("  !! " + f)
    print("flags over the whole trace: " + (", ".join("%s %d" % kv for kv in sorted(counts.items())) or "none"))
    return 0


def bind_keys(t, frame0):
    walk = Walk(t)
    walk.run()
    out = defaultdict(list)
    for e, stages, flags in walk.draws:
        key = []
        for s, b, m, regs in stages:
            # (what the map holds decoded alike for both: the host's registers are a model, not GX's words)
            r = regs or [0] * 7
            names = GX_FORMATS if t.platform == "wii" else WL_FORMATS
            gx = (names.get((r[2] >> 20) & 15, "?"), (r[2] & 0x3FF) + 1, ((r[2] >> 10) & 0x3FF) + 1)
            key.append((s, "%08x" % b.w[0], "%08x" % b.w[1], b.w[2], b.w[4] & 0xFFFFFF, m) + gx)
        out[e.frame - frame0].append(("%08x" % e.w[0], e.w[1], tuple(key)))
    return out


def diff(args):
    a, b = Trace(args.diff[0]), Trace(args.diff[1])
    fa = a.asked() + args.offset_a
    fb = b.asked() + args.offset_b
    ka, kb = bind_keys(a, fa), bind_keys(b, fb)
    shown = 0
    total = 0
    for rel in sorted(set(ka) & set(kb)):
        da, db = ka[rel], kb[rel]
        n = max(len(da), len(db))
        diffs = 0
        for i in range(n):
            x = da[i] if i < len(da) else None
            y = db[i] if i < len(db) else None
            if x != y:
                diffs += 1
                if shown < args.limit:
                    print("frame %+d draw %d:\n  A %s\n  B %s" % (rel, i, x, y))
                    shown += 1
        total += diffs
        print("frame %+d (A f%d, B f%d): %d draws / %d draws, %d differ" % (rel, fa + rel, fb + rel, len(da), len(db),
                                                                          diffs))
    print("%d binds differ" % total)
    return 1 if total else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace", nargs="?")
    ap.add_argument("shot", nargs="?")
    ap.add_argument("--diff", nargs=2, metavar=("A", "B"))
    ap.add_argument("--offset-a", type=int, default=0, help="frames added to A's shot frame (diff)")
    ap.add_argument("--offset-b", type=int, default=0, help="frames added to B's shot frame (diff)")
    ap.add_argument("--limit", type=int, default=40, help="differing draws shown (diff)")
    ap.add_argument("--frames", help="frames listed, comma separated (default: the shot's two, else the last two)")
    ap.add_argument("--flagged", action="store_true", help="only the draws with a flag")
    ap.add_argument("--brief", action="store_true", help="only the draws with a flag (alias)")
    ap.add_argument("--no-history", action="store_true")
    ap.add_argument("--no-earlier", action="store_true",
                    help="not reading the run's earlier traces (textrace-<k>.txt, k lower) for the images made before")
    ap.add_argument("--history", type=int, default=6, help="life events listed for each texture")
    args = ap.parse_args()
    if args.diff:
        return diff(args)
    if not args.trace or not os.path.exists(args.trace):
        ap.error("a trace file")
    return report(args)


if __name__ == "__main__":
    sys.exit(main())
