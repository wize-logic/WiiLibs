# ps2/host/audio

The PS2's sound on the Wii's speakers. The runtime's SPU2 (`recomp/runtime/src/iop/spu2.cpp`: 48 voices
of PS-ADPCM with ADSR envelopes, the cores' streamed input that games use for music; reverb is not
modelled) mixes 32 stereo frames at 48 kHz each tick of the IOP's clock (every 768 IOP cycles a frame,
upstream's timing) and hands them to `ps2::set_audio_sink`. Upstream's SDL host queues them to its
device; here they go into a ring that wl/platform's audio thread drains (AESND at 48 kHz: no resampling,
`wl_platform_audio_start`), as the Xbox side's output does.

- `wl_ps2_audio.c` (`wl_ps2_audio_ring`, C11): the ring (512 items of one tick, 341 ms). The emulation
  waits while more than 80 ms are queued, as upstream's SDL host does, so a title never runs ahead of
  its sound; slower than real time, the audio thread plays silence where the sound is late, and once
  dry plays again when 40 ms are queued (pieces of sound, not grains of a tick). A line in
  the log every 30 s of sound: mixed, played, silence, dropped, waited.
- `audio_attach.cpp` (`wl_ps2_audio`): `wl_ps2_audio_attach(title_dir)`, called by the Wii's runner
  (`ps2/host/wii/main_wii.cpp`) before the boot.
- **Off switch:** the empty file `noaudio` in the title's folder (on the host `PS2_NO_AUDIO=1`): no output;
  the SPU2 still mixes on the IOP's clock (its RAM rings and IRQ are the game's clock).
- `spu2_bench.cpp` (`ps2_spu2_bench`, host and ppc-be): the SPU2 alone on a trace window (below).

## Checking and measuring the mixer

Patch 0180 adds to the runtime (any host):
- `PS2_AUDIO_HASH=<file>`: FNV-1a of every output sample (byte-order neutral), a line each second of
  sound. Two builds, or x86 and ppc-be, compare line by line.
- `PS2_SPU2_TRACE=<prefix> PS2_SPU2_TRACE_FRAMES=<a>-<b>[,...]`: for each window `<prefix>.<a>.bin`, the
  SPU2's state at frame a and every call into it up to frame b, with the IOP RAM each reads. A trace holds
  the game's sound: it stays in a scratch folder.
- `PS2_DUMP_AUDIO=<file.wav>` (upstream's) writes the whole run's output.

`ps2_spu2_bench <trace> [frames]` replays a window and checks its output's hash against the run's;
`tools/qemu_icount.py --base "ps2_spu2_bench <trace> 0" ps2_spu2_bench <trace>` on ppc-be counts what
the SPU2 costs (patch 0181's measurements are in its message and below).

Tekken 5 (the boot press script, 60-frame windows), the SPU2's own instructions a frame on ppc-be, the
replay's reading and hashing left out:

| Window | Voices | Before (0180) | After (0181) |
|---|---|---|---|
| loading game, frame 900 | 3.5 | 445,443 | 261,631 |
| movie, frame 1800 | 2.0 | 395,735 | 240,983 |
| menus, frame 2500 | 3.0 | 460,724 | 278,542 |
| fight, frame 3800 | 6.6 | 718,904 | 437,245 |

Every window's output is the same before and after, on x86 and ppc-be.
