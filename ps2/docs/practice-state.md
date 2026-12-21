# Starting Tekken 5 in Practice mode from a save state

A run that measures or checks the fight does not need the 3200 frames of boot, movies and menus before it:
the Wii runner loads a save state made on the host and starts in Practice mode, the way Halo's level runner
starts from a checkpoint snapshot. The state lives in the title project (`<title folder>/states/`), never
in the repository (it holds the game's memory).

## The state file is the same on every host (patch 0190)

Upstream's state (`runtime/include/ps2/state.hpp`'s `Stream`, `system.cpp`'s `save_state`/`load_state`) wrote
each value and struct as the saving host's memory: a state from x86 did not load on the Wii (byte order, and
structs laid out with 64-bit padding). Patch 0190 makes the file the same bytes on every host, version 7:

- a scalar is written little-endian, an array element by element, a struct field by field (no padding)
  through a `state_fields(Stream &, T &)` beside the struct (22 structs, the `Reg128` as its 16 guest bytes);
- the guest memories (EE RAM, scratchpad, IOP RAM, GS memory, VU memories), already little-endian, are
  still written whole;
- `size_t` stays 64-bit (`Stream::size`), counts 32-bit;
- a file of another version is refused with both numbers (`state file version 6, this runtime reads version
  7`): a version 6 file was a host's memory layout and cannot be read field by field;
- `load_state(path)` reads the file as it goes (`FileReader`): the Wii never holds the 40 MB file;
- a load logs `[state] loaded frame N from <file> (version 7, K KB)`.

`test_ps2_state` (host and ppc-be) checks a synthetic struct and the containers against a fixed byte image
(the same on both hosts) and a booted machine's save, load and save again.

## Making the state (x86 host)

The press script from boot to Practice (`PS2_ONE_THREAD=1`, NTSC; the frames are the runtime's vblanks):

    ps2run <title folder>/disc/SLUS_210.59 --disc <title folder>/disc.iso --memcard card.ps2 \
      --frames 3201 --press 1500:start --press 1900:start --press 2200:start \
      --press 2260:down --press 2275:down --press 2290:down --press 2305:down --press 2320:down \
      --press 2350:cross --press 2500:cross --press 2650:cross --press 2800:cross --press 2950:cross \
      --press 3100:cross --save-state 3200:practice.state

| frames | screen |
|---|---|
| 1950-2200 | Set Game Difficulty (Medium) |
| 2250 | Mode Select, Story Battle lit (VS Battle is greyed and skipped by the cursor) |
| 2260-2320 | five downs: Arcade, Time Attack, Team Battle, Survival, Practice |
| 2350 | cross: Choose Your Fighter, the cursor on Raven |
| 2500, 2650 | cross: Raven for player 1, then Raven as the dummy |
| 2650-2800 | the stage roulette; 2800's cross takes the stage |
| 2850-3000 | "Get ready for the next battle!", the VS screen (Raven vs Raven) |
| 3100 | the fight fades in |
| 3150- | Practice is live: Raven vs Raven in a garden courtyard (red flower beds, stone balustrade), the health bars, the infinity timer and the DAMAGE counter |

The state is saved at frame 3200 (Practice live, both fighters standing): 41236 KB. `--frames` must pass the
save frame: the frame limit halts the run before a save asked for at the same frame is made.

## The portability check

From `practice.state` (saved on x86), 100 frames on x86 and on ppc-be (qemu-ppc), each with
`--load-state practice.state --run 100 --trace-syscalls --frame-every 10`: the logs (3358 lines, 2808 of them
syscalls) are identical, the 10 frames byte for byte, and the disc traces. Both stop at frame 3300 after the
same 16221151966 EE cycles. The other way: ppc-be loaded the x86 state, ran to frame 3220 and saved; x86 loaded that ppc-be state and ran to
3300: its 8 frames (3230-3300) are byte for byte the frames of the x86-only run.

## On the Wii

`--load-state <file>` (relative to `sd:/ps2/tekken5/`) in `config.txt` or the loader's arguments. The runner
opens the disc, reads SYSTEM.CNF and the program from it, boots, then loads the state; a state it cannot read
stops the runner (the stop screen and the log say why). The log shows `loading the state ...`, the runtime's
`[state] loaded frame 3200 ... (version 7, 41236 KB)` and `the state is loaded: frame 3200`.

    --load-state states/practice.state

Staging: `sd:/ps2/tekken5/states/practice.state` (41 MB) beside the whole `disc.iso`: the runner reads
SYSTEM.CNF and the program from the disc before the state. What a run from the state reads from the disc
(`PS2_DISC_TRACE` on the host, 1800 frames of Practice from the state): sector 16 (the volume descriptor), 261
(the root directory), and one stream of 768 sectors from 1511174 (1.5 MB, read 64 sectors at a time as the
fight plays: a streamed file, most likely the stage's music). Nothing else of the 3 GB disc is touched in that time.

What the first frames show (Dolphin, the main session): the log's state lines with frame 3200 and version 7,
then the fight at once, without the boot movies or menus: Raven vs Raven in the garden courtyard, the
Practice HUD (both health bars, the infinity timer, the DAMAGE counter), the fighters in their stances.
