// SPDX-License-Identifier: MIT
// The translated pixel shaders, kept (psh_cache.c): a program is translated (wl_xbox_psh_translate)
// once for each set of combiners and textures, and once again only when its constants change in a
// way the translation could see. A device that draws an Xbox game's pixel shaders asks it for each
// draw's program.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xbox/gpu/psh.h"

enum {
    /* the constants a program can read: c0 and c1 of each combiner stage,
    the final combiner's two, and the fog's colour */
    WL_XBOX_PSH_CACHE_SLOTS = 19,
    /* 512 programs (about 1 KB each): a scene (Halo's) draws with up to 150
    structures and constant sets, and 32 sets of 4 pushed them out of each
    other (an evicted structure is translated three times again, its trials
    with it) */
    WL_XBOX_PSH_CACHE_SETS = 64,
    WL_XBOX_PSH_CACHE_WAYS = 8,
    /* the structures pushed out of the cache, remembered by their hash to
    count those translated again */
    WL_XBOX_PSH_CACHE_EVICTED_HASHES = 256,
    /* the recent calls remembered by the caller's own words for them
    (wl_xbox_psh_cache_recent), by a hash of the words */
    WL_XBOX_PSH_CACHE_RECENT = 32,
    /* the calls remembered by the structure of the caller's words, its
    constants left out (wl_xbox_psh_cache_set_memo): 32 sets of 8 (about 56 KB), a structure's
    variants (other textures, constants of other signatures) side by side;
    the words of a structure (all but the 18 constants) */
    WL_XBOX_PSH_CACHE_MEMO = 256,
    WL_XBOX_PSH_CACHE_MEMO_WAYS = 8,
    WL_XBOX_PSH_STRUCTURE_WORDS = 39,
    /* wl_xbox_psh_cache_set_fold_way's sets checked by a translation of every way: one in this many */
    WL_XBOX_PSH_CACHE_FOLD_AUDIT = 256
};

typedef struct WlXboxPshCacheCounts {
    /* programs translated (wl_xbox_psh_translate called for a draw), and of
    them those beyond GX */
    unsigned long translated, unusable;
    /* draws whose program was kept as it was, and those whose program was
    kept with its constants changed */
    unsigned long found, patched;
    /* of those found, the draws found by the caller's words for them
    (wl_xbox_psh_cache_recent) */
    unsigned long recent;
    /* the translations made to tell whether a program's constants can be
    changed in place (two a set of combiners), those that came out otherwise,
    and the sets found to be so */
    unsigned long tests, tests_differ, generic;
    /* changed programs translated again to check them, and those that came
    out otherwise (then translated for each set of constants) */
    unsigned long audited, audits_differ;
    /* structures pushed out of the cache by others, and structures
    translated that had been (by their hash, of the last 256 pushed out) */
    unsigned long evicted, again;
    /* programs translated for a set of constants of a structure that is not
    generic, those of them pushed out by others, and the structures found not
    generic because their combiners take a dot product of constants */
    unsigned long constant_sets, constant_sets_evicted, folded;
    /* of the constant sets, those of a folded structure translated its way alone
    (wl_xbox_psh_cache_set_fold_way); those translated every way to check that, and
    those that came out otherwise (the structure's sets then translated every way) */
    unsigned long fold_way, fold_audited, fold_audits_differ;
} WlXboxPshCacheCounts;

/* (the cache's own: a program's structure, hashed and compared whole) */
typedef struct WlXboxPshCacheKey {
    /* the combiner state, the constants and the stages past the count cleared */
    uint32_t state[WL_XBOX_PSH_WORDS];
    uint32_t extra;
    WlXboxPshTextures textures;
    /* each constant's signature (constant_signature) */
    uint32_t signatures[WL_XBOX_PSH_CACHE_SLOTS];
} WlXboxPshCacheKey;

typedef struct WlXboxPshCacheEntry {
    WlXboxPshCacheKey key;
    /* the constants the program holds */
    uint32_t constants[WL_XBOX_PSH_CACHE_SLOTS];
    uint32_t hash;
    /* when it was last used; 0: empty */
    unsigned long stamp;
    /* the structure's own entry (in the set of its structure's hash), else
    one for these constants (in the set of their hash too) */
    unsigned char structural;
    unsigned char generic;
    /* the constant each konst colour and preloaded register holds (its
    slot), -1 for a value of the translation's own */
    signed char konst_slots[WL_TEV_KONST_SLOTS];
    signed char preload_slots[WL_TEV_REG_COUNT];
    unsigned long changes;
    /* a folded structure's constant sets translated (wl_xbox_psh_cache_set_fold_way), and whether
    a translation of every way came out otherwise than its way alone */
    unsigned long fold_sets;
    bool fold_differed;
    /* counts each change of its key, constants or program (the recent calls
    that found it hold for it while it is as they found it) */
    uint32_t version;
    /* counts each change of its key, its program's translation or whether it
    is generic: not a patch of its constants (the memo's calls hold for it
    while it is as they found it) */
    uint32_t structure_version;
    /* the way its translation took (wl_xbox_psh_translate_by_way) */
    int way;
    bool usable;
    WlXboxPshProgram program;
} WlXboxPshCacheEntry;

/* A cache: the caller's (static: it is large), set up by wl_xbox_psh_cache_init. One thread at a
time. */
typedef struct WlXboxPshCache {
    WlXboxPshRecipe recipe;
    bool has_recipe;
    WlXboxPshCacheEntry entries[WL_XBOX_PSH_CACHE_SETS][WL_XBOX_PSH_CACHE_WAYS];
    uint32_t evicted_hashes[WL_XBOX_PSH_CACHE_EVICTED_HASHES];
    unsigned evicted_next;
    unsigned long stamp;
    WlXboxPshCacheCounts counts;
    uint32_t random_state;
    /* the last call's combiner state, extra word and textures, and its entry
    (unchanged since, as nothing else has been asked) */
    uint32_t last_state[WL_XBOX_PSH_WORDS], last_extra;
    WlXboxPshTextures last_textures;
    WlXboxPshCacheEntry *last_entry;
    /* the recent calls (wl_xbox_psh_cache_remember): the caller's words, the
    extra word and the textures, and the entry they found as it was then (its
    version); entry NULL: none */
    struct {
        uint32_t hash, version, extra;
        WlXboxPshCacheEntry *entry;
        uint32_t words[WL_XBOX_PSH_WORDS];
        WlXboxPshTextures textures;
    } recent[WL_XBOX_PSH_CACHE_RECENT];
    /* wl_xbox_psh_cache_recent and _remember by the structure of the
    caller's words (wl_xbox_psh_cache_set_memo): the words but the
    constants, the extra word, the textures but the fog's colour, and the
    structure's entry as it was then (its structure_version); entry NULL: none */
    bool memo;
    uint32_t memo_stamp;
    /* wl_xbox_psh_cache_set_fold_way */
    bool fold_way;
    /* wl_xbox_psh_cache_set_audit_way */
    bool audit_way;
    struct {
        uint32_t hash, structure_version, extra, stamp;
        WlXboxPshCacheEntry *entry;
        uint32_t words[WL_XBOX_PSH_STRUCTURE_WORDS];
        WlXboxPshTextures textures;
    } memo_calls[WL_XBOX_PSH_CACHE_MEMO];
    /* each constant slot's last value and its signature (the structure's
    signatures made again only where a constant changed) */
    uint32_t signature_values[WL_XBOX_PSH_CACHE_SLOTS], signatures[WL_XBOX_PSH_CACHE_SLOTS];
    /* (the calls' own: the key looked up, the programs compared) */
    WlXboxPshCacheKey key;
    WlXboxPshProgram expected, trial, audit;
    uint32_t trial_state[WL_XBOX_PSH_WORDS];
} WlXboxPshCache;

/* an empty cache whose programs are translated through the recipe (NULL:
none; copied) */
void wl_xbox_psh_cache_init(WlXboxPshCache *cache, const WlXboxPshRecipe *recipe);
/* the program for the combiner state and the textures (as wl_xbox_psh_translate takes them);
`extra` is anything else the caller tells programs apart by (its texture modes, say; 0 if
nothing), kept in the key. *usable false when it is beyond GX, *translated true when it was
translated for this call. The program is kept until the next call. */
const WlXboxPshProgram *wl_xbox_psh_cache_program(WlXboxPshCache *cache, const uint32_t *state,
                                                  uint32_t extra, const WlXboxPshTextures *textures,
                                                  bool *usable, bool *translated);
/* The program wl_xbox_psh_cache_program gave a recent call whose caller had the same `words` (its
own words for the combiner state, WL_XBOX_PSH_WORDS of them, as it had them before making `state`
of them: a function of them alone), `extra` and `textures`, when it was remembered for them
(wl_xbox_psh_cache_remember) and its entry has not changed since: what wl_xbox_psh_cache_program
would give for that `state` now. NULL otherwise. The program is kept until the next call. */
const WlXboxPshProgram *wl_xbox_psh_cache_recent(WlXboxPshCache *cache, const uint32_t *words, uint32_t extra,
                                                 const WlXboxPshTextures *textures, bool *usable);
/* the last wl_xbox_psh_cache_program's program remembered for the caller's words it made `state` of */
void wl_xbox_psh_cache_remember(WlXboxPshCache *cache, const uint32_t *words, uint32_t extra,
                                const WlXboxPshTextures *textures);
/* With `on` (off after wl_xbox_psh_cache_init), wl_xbox_psh_cache_recent and wl_xbox_psh_cache_remember
remember the calls by the structure of the caller's words: all of them but the constants (which the caller's
words must hold where `state` does: WL_XBOX_PSH_CONSTANT0_0 on, the final constants), the extra word and the
textures but the fog's colour. A recent call then finds the structure's entry while its structure is as it was:
its program as it is when the constants and the fog's colour are the entry's; else, when the entry is generic and
the constants keep its signatures, the entry patched for them (counted as wl_xbox_psh_cache_program counts it);
NULL otherwise (other signatures, an audit due, an entry not generic or for a set of constants). The program is
what wl_xbox_psh_cache_program would give, a program of other constants patched without a hash of the state. */
void wl_xbox_psh_cache_set_memo(WlXboxPshCache *cache, bool on);
/* With `on` (off after wl_xbox_psh_cache_init), a set of constants of a structure that is not generic
because its translation folds constants (fold: a constant's input mapping or a product worked out) is
translated the way the structure's translation took, alone (wl_xbox_psh_translate_way), instead of every
way: a program that tries every way before it takes an approximation (Halo's fading model shader, its
fade in c0's alpha: 216 tries) is then one. The first set of each structure and every
WL_XBOX_PSH_CACHE_FOLD_AUDIT-th after are translated every way and compared with the way alone; once
one differs, the structure's sets are translated every way. A program so made says it is folded (as
the structure's translation did: a fold in a way it tried), where a translation of every way may not;
nothing else of it differs from that translation in a10's fight, Halo's levels and the tests. */
void wl_xbox_psh_cache_set_fold_way(WlXboxPshCache *cache, bool on);
/* With `on` (off after wl_xbox_psh_cache_init), a generic structure's audit (its first change of
constants and every 256th after: the patched program compared with a translation) translates the way
the structure's translation took (wl_xbox_psh_translate_by_way: every way only when that way is not
usable or not as exact as before) instead of every way. A generic structure is not folded, so the way
a translation takes turns on what its key holds (psh.h), not on the constants patched: the audit then
checks the patch with one try where a translation of every way made ten to two hundred (a level's
first frames: every new structure's first change audited). */
void wl_xbox_psh_cache_set_audit_way(WlXboxPshCache *cache, bool on);
/* the counts since wl_xbox_psh_cache_init */
void wl_xbox_psh_cache_counts(const WlXboxPshCache *cache, WlXboxPshCacheCounts *counts);
