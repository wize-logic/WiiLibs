/* SPDX-License-Identifier: MIT */
/* An x86 test program for the lifter, compiled freestanding with gcc -m32 and linked at 0x10000:
 * calls, the way a title's code makes them. Small methods called through ecx (thiscall), stdcall and
 * fastcall helpers, cdecl leaves called in loops, a recursive walk, callee-saved registers kept across
 * calls, a tail call, a 64-bit result in edx:eax. run(seed) fills out[] and returns a hash; the same
 * image runs natively (the oracle) and lifted (xbox/tests/recomp/e2e.py). No undefined behaviour, so
 * both must agree exactly. */
typedef unsigned int u32;
typedef unsigned long long u64;

u32 out[64];

struct obj { u32 hp, flags, kind; struct obj *next; u32 v[4]; };
static struct obj objs[24];

struct node { struct node *l, *r; u32 key, sum; };
static struct node nodes[63];

__attribute__((noinline, thiscall)) u32 obj_hp(const struct obj *o) { return o->hp; }
__attribute__((noinline, thiscall)) u32 obj_alive(const struct obj *o) { return o->hp != 0 && !(o->flags & 4); }
__attribute__((noinline, thiscall)) void obj_damage(struct obj *o, u32 d) {
    o->hp = d >= o->hp ? 0 : o->hp - d;
    if (!o->hp) o->flags |= 4;
}
__attribute__((noinline, thiscall)) u32 obj_dot(const struct obj *o, const u32 *w) {
    return o->v[0] * w[0] + o->v[1] * w[1] + o->v[2] * w[2] + o->v[3] * w[3];
}
__attribute__((noinline, stdcall)) u32 mix(u32 a, u32 b) { return (a ^ (b << 7) ^ (b >> 3)) + 0x9E3779B9u; }
__attribute__((noinline, fastcall)) u32 clamp(u32 x, u32 hi) { return x > hi ? hi : x; }
__attribute__((noinline)) u32 rotl(u32 x, u32 n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
__attribute__((noinline)) u64 wide(u32 a, u32 b) { return (u64)a * b + a; }

/* a tail call: the last call of a function that does nothing after it */
__attribute__((noinline)) u32 step2(u32 x) { return rotl(x * 5 + 1, x); }
__attribute__((noinline)) u32 step1(u32 x, u32 y) { return step2(mix(x, y)); }

__attribute__((noinline)) u32 tree_sum(struct node *n, u32 depth) {
    if (!n) return depth;
    u32 a = tree_sum(n->l, depth + 1);
    u32 b = tree_sum(n->r, depth + 1);
    n->sum = mix(a, b) ^ n->key;
    return n->sum + clamp(a, 1000) + clamp(b, 2000);
}

/* callee-saved registers busy across many calls */
__attribute__((noinline)) u32 update(struct obj *list, u32 seed) {
    static const u32 w[4] = {3, 5, 7, 11};
    u32 acc = seed, alive = 0, total = 0, n = 0;
    for (struct obj *o = list; o; o = o->next) {
        if (obj_alive(o)) {
            alive++;
            obj_damage(o, clamp(mix(acc, o->kind) & 63, 40));
            total += obj_hp(o);
        }
        acc = step1(acc, obj_dot(o, w));
        n++;
    }
    return acc ^ (alive << 24) ^ (total << 8) ^ n;
}

u32 run(u32 seed) {
    u32 s = seed;
    for (int i = 0; i < 24; i++) {
        s = s * 1664525u + 1013904223u;
        objs[i].hp = (s >> 8) & 255;
        objs[i].flags = s & 3;
        objs[i].kind = s >> 24;
        for (int k = 0; k < 4; k++) objs[i].v[k] = (s >> (k * 5)) & 1023;
        objs[i].next = i + 1 < 24 ? &objs[i + 1] : 0;
    }
    for (int i = 0; i < 63; i++) {
        nodes[i].key = s = s * 1664525u + 1013904223u;
        nodes[i].l = 2 * i + 1 < 63 ? &nodes[2 * i + 1] : 0;
        nodes[i].r = 2 * i + 2 < 63 ? &nodes[2 * i + 2] : 0;
    }
    u32 h = 0;
    for (int round = 0; round < 20; round++) {
        u32 u = update(objs, s + round);
        out[round] = u;
        h = mix(h, u);
    }
    for (int round = 0; round < 8; round++) {
        u32 t = tree_sum(&nodes[0], round);
        out[20 + round] = t;
        h = rotl(h, t) ^ t;
    }
    u64 w = wide(h, s);
    out[28] = (u32)w;
    out[29] = (u32)(w >> 32);
    for (int i = 0; i < 24; i++) h = mix(h, objs[i].hp ^ objs[i].flags);
    out[30] = h;
    return h;
}
