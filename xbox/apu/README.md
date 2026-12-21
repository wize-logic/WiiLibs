# xbox/apu: the Xbox's audio hardware as device models

Target `wl_xboxapu` (alias `WiiLibs::xboxapu`) depends on `wl_audio_core` (the IMA step) and
`wl_base`. The MCPX's audio processing unit (`apu.h`) and AC'97 controller (`ac97.h`) as devices a
recompiled title's own DirectSound programs, so its sound plays without replacing a line of the
title's code. Guest memory through a callback, no platform calls, integer only: the same output on
little- and big-endian hosts (the tests run on ppc-be). `xbox/runtime` puts them behind 0xFE800000 and
0xFEC00000, ticks them and sends the sound to the platform's output (`xbox/runtime/README.md`).

A clean implementation, written from public descriptions of the hardware (xboxdevwiki's APU page,
XboxDev's xboxpy register list, Intel's AC'97 bus master interface) and from what a title's own
DirectSound does with it, logged on the host (`WL_XB_AUDIO_TRACE`); `apu_regs.h` lists the facts
and where they come from.

## The APU (`apu.h`)

`wl_xbox_apu_create(&cfg)` (`cfg.phys_ptr` gives the host address of guest-physical memory),
`wl_xbox_apu_read`/`write` for the 512 KB register window, `wl_xbox_apu_irq` for the interrupt
line, and `wl_xbox_apu_run(apu, frames, out)`, which runs frames of 32 samples at 48 kHz and writes
the stereo result (`cfg.on_frame` sees each frame's 32 mixbins and output: checksums, captures).

What the model does:

- **Registers**: interrupt status (write one to clear) and enables, the front end's control
  (running, halted, trapped and why), the setup engine's control and the sample counter (32 a
  frame while it counts), the addresses of the voice records, the buffer page table, the stream
  segment table, the notifiers and the GP/EP DSPs' page tables, the three voice lists. The fence
  (a write to FEMEMDATA stores its value at FEMEMADDR). The method FIFO always has room.
- **Front end methods** (0x20000 + method), run as they are written: the current and antecedent
  voice, every field of the current voice's record (formats, targets, volumes, envelopes, pitch,
  buffer base, loop start, position, end), VOICE_ON (links the voice into a list, starts its
  envelopes), VOICE_OFF, VOICE_RELEASE, VOICE_PAUSE, the buffer page table and the segment table
  entries, a stream voice's segment lists A and B, the HRTF submix bins, the front end's notifier.
- **The voice processor**, once a frame: walks the 2D, 3D and multipass lists in guest memory;
  for each active voice steps its two envelopes (delay, linear attack, hold, decay at the law
  xboxdevwiki gives, sustain, an exponential release to -60 dB; counts of 16 frames a unit),
  fetches samples (8-bit unsigned, 16-, 24- and 32-bit PCM through the 4 KB buffer pages, or a
  stream's segments; Xbox ADPCM, 36 bytes a channel and 64 samples a block, decoded with
  `wl/audio`'s IMA step, its difference kept in 16 bits), resamples them by its pitch (2^(p/4096) source samples a sample, linear
  interpolation; the pitch envelope adds its share), and adds them to its eight target bins at
  their volumes (12 bits of 1/64 dB; ramped over the frame). Stereo voices send even targets the
  left and odd ones the right; a 3D-list voice's first four targets go to the HRTF submix bins; a
  multipass voice plays a bin of the frame. Loops wrap at the end to the loop start; a buffer
  without one ends, its voice goes off. A stream plays list A's segments, then B's, notifying each
  list as it is done; with no segments left a persistent stream waits in silence, another ends.
  The play position goes back into the record (DirectSound's GetCurrentPosition reads it).
- **Notifiers and interrupts**: a voice's notifier (16 bytes at the notifier address, 4 a voice
  from index 2: status 1 in byte 15) when it ends or a segment list is done, with the voice and
  notify interrupt bits; an idle voice found in a list traps the front end (FECTL trapped,
  FEDECMETH 0x8000, FEDECPARAM the voice) when FETFORCE1 asks for it, which is how DirectSound
  takes finished voices out of its lists. The run stops after a frame that trapped or played out a
  stream's segment list, so the guest's interrupt handler answers (and gives the stream its next
  list) before the next frame; the caller runs the frames left after the interrupt.
- **The DSPs**: their memories and registers keep what is written (a title reads effect
  parameters back). Their programs do not run. DirectSound's effects program takes commands from a
  word in the GP's scratch memory (byte 0x810 of the pages GPSADDR maps) and DirectSound waits for
  it to be cleared (Halo hangs in its init otherwise); the model clears it once a frame while the
  GP runs (`cfg.gp_command_word`, 0x810 for the XDK's DirectSound; Wreckless, another XDK, polls the
  same offset).
- **The output**: the GP and EP programs would mix the 32 bins into speakers, add the effects and
  encode for the AC'97. In their place a fixed stereo mix (`cfg.mix_left`/`mix_right`, Q15 weights):
  front left and right at 1.0, centre at 0.707 and LFE at 0.5 to both, rear left and right at 0.707
  to their side, the four 3D crosstalk bins (6..9) to theirs.

What it does not do:

- No effects: the GP's program (I3DL2 reverb, chorus, the effect chain DirectSound's image sets
  up, the effect sends in bins 10..31) and the EP's (Dolby Digital encoding, S/PDIF) are not run,
  so environmental reverb and every effect a title routes through the sends are missing; 3D voices
  get their volumes' panning but no HRTF filtering (the HRIR methods are ignored).
- No per-voice filters (DLS2 low-pass, parametric EQ), no LFOs, no voice or submix headroom (the
  GP's program would scale it back), no multipass output buffers.
- The voice processor runs only while the front end runs freely (as on the console while
  DirectSound edits its lists); the sample counter and the frame timing follow the caller's ticks.

## The AC'97 controller (`ac97.h`)

The primary codec's registers (ready: the powerdown register's low bits stay set), the global
control and status (the primary codec ready bit; `cfg.codec_ready`), the codec access semaphore
(always free), and the bus masters: PCM out (0x110) and S/PDIF out (0x170) run through their
buffer descriptor lists at 48 kHz stereo (`wl_xbox_ac97_advance`), setting buffer-complete and
last-valid-buffer status, stopping at the last valid buffer until a new one is given (an LVI write
that names the current buffer again leaves it halted), and raising
the interrupt line their control bits enable. What the descriptors point at is not read: the APU's
mix is the sound.

## Where the sound goes

Nothing here touches the Wii's audio hardware: `wl_xbox_apu_run` writes 32-sample frames of 48 kHz
stereo int16 (host byte order) and `xbox/runtime` queues them for the platform's output, whose AESND voice
plays 48 kHz as it is (the audio interface's sample-rate converter is off at 48 kHz: the RVL SDK's AI
reference, AISetDSPSampleRate). The SDK's AX rules for the DSP's voices (parameter blocks, DSP-ADPCM's
loop context, the DSP's cycle budget, AXFX) have no counterpart here: the Xbox's voices, its IMA ADPCM,
its submixes and effect sends are all mixed on the processor, and the effects' DSP program (the GP) is
not run (see "No effects" above). The output's own rules are in `wl/platform/README.md`, "Audio output".

## The XDK's DirectSound rules the model keeps

What a title's DirectSound (XDK 3911, the XboxSDK reference's DirectX Audio sections; the XDK has no
pages) expects of the hardware, and how the model keeps it. Paraphrase and citations only.

| Rule (XDK section) | How the model keeps it | Checked by |
|---|---|---|
| The APU runs in frames of 32 samples at 48 kHz, 1500 a second, on its own whatever the processor does (DirectSound reference, DSENVELOPEDESC and DSLFODESC: counts in 32-sample frames, the LFO's rate from 1500 frames a second) | `wl_xbox_apu_run` makes whole frames and moves the sample counter 32 a frame; on the Wii the runtime keeps them queued ahead of the output with `WlXboxApuQueue` (below), so a service tick held off by the guest lock does not leave the output dry while the queue lasts | `the_output_queue_goes_deeper_when_dry_and_back_when_calm`, `a_deeper_queue_rides_out_the_ticks_held_off`; the console's `xbaudio` `queue:` line |
| ... and while the guest lock is held for longer than the queue lasts (the same rule: the hardware does not wait for the processor) | the runtime's pump makes the frames without the lock as guarded runs (`wl_xbox_apu_guard_ready`, `wl_xbox_apu_run_guarded`): the same frames as a plain run when nothing is refused; with a sample page refused, that voice's samples are silence and its position and notifiers are as they would be | `a_guarded_run_makes_the_frames_a_plain_run_makes`, `a_guarded_run_waits_for_its_records_and_plays_silence_for_missing_samples`; xbox/tests/runtime `test_xboxrt_audio` (200 ms holds: no block dry, the sample counter on) and `test_xboxrt_audio_pumpold`; the console's `xbaudio` `pump:` line |
| ... and an idle-voice trap stops the front end's methods while the guest's handler, which on the Xbox answers within the frame, takes the voice out of its list (the same rule; FETFORCE1) | with `run_trapped` (xbox/runtime, outside the deterministic mode) the voice processor goes on while the front end stands trapped: the active voices play, the idle one is passed by, the trap and its line stay until the guest answers (`frames_trapped`); without it the frames are silence until it answers. `wl_xbox_apu_marked_pages` names the first pages of the voices the guest started or gave data, for a caller that brings them in with the guest's own access | `a_trapped_front_end_runs_on_with_run_trapped`, `a_started_voice_is_marked_for_its_first_pages`, `the_pages_kept_ahead_leave_no_guarded_read_missed` (the misses seen on the console as a model: pass 6's look against this one's); xbox/tests/runtime `test_xboxrt_audio_game` (the game as the console played it: 4-8 fps, holds, a trap for every sound) and `test_xboxrt_audio_game_trapold`; the console's `xbaudio` `status:` and `pump:` lines |
| A stopped voice may play on (its release); the title frees its memory only once GetStatus reads stopped (Understanding DirectSound, "Freeing Buffers") | VOICE_RELEASE runs the release to its end before the voice goes off; a voice reads its memory only while it is active in a list, and an idle one in a list traps the front end so DirectSound takes it out | `the_amplitude_envelope_attacks_holds_decays_and_releases`, `an_idle_voice_traps_the_front_end_until_the_guest_answers` |
| Frequencies from 188 to 191,983 Hz; a pitch in 1/4096 octave relative to 48 kHz (IDirectSoundBuffer8::SetFrequency, SetPitch) | `pitch_step` covers 8 octaves down to 4 up (2^(p/4096), Q16) | `pitch_halves_and_doubles_the_rate` |
| Envelope delay, attack, hold, decay and release: 12-bit counts of 16 frames (DSENVELOPEDESC) | the envelopes count 16 frames a unit | `the_amplitude_envelope_attacks_holds_decays_and_releases` |
| Xbox ADPCM: 36 bytes a channel and 64 samples a block, 4 bits a sample, loops on 64-sample boundaries (DirectX Audio, Xbox ADPCM) | blocks decoded whole, the header's sample first; loops and positions in samples | `adpcm_voices_play_64_samples_a_block` |
| Streams take packets; their completion and position notifications are polled by DirectSoundDoWork, which a title calls (Using DirectSound with Xbox; IDirectSoundStream) | a segment list played out notifies and ends the run, so the guest's interrupt handler gives the next list before the next frame; a persistent stream out of data waits in silence (`stream_starved`) | `a_stream_plays_its_lists_in_turn_and_waits_for_more` |
| ... and DirectSound's interrupt DPC completes a played list's packets (to DoWork), maps waiting ones and, with both lists empty, pauses the voice or ends it at a discontinuity (the XDK 3911 dsound.lib's stream code): a stream starves on the Xbox too when the title's DoWork comes later than its attached packets last | the starved frames counted by what ended them: `stream_gaps` (data again: silence in a sound) and `stream_tails` (the voice off: after its end), with the lists' lengths and the guest's refill time (`stream_list_frames`, `stream_refill_frames`); `wl_xbox_apu_waits_for_isr` says when frames should wait for the handler (the line up with the front end trapped or a stream out of data); `wl_xbox_apu_ahead_pages` names the sample pages the next frames read | `a_starved_stream_is_a_gap_when_data_comes_and_a_tail_when_it_stops`, `a_trapped_front_end_waits_for_the_isr_and_a_fed_stream_does_not`, `the_pages_ahead_are_those_the_next_frames_read`; xbox/tests/runtime `test_xboxrt_audio` (a stream out of data through two holds) and `test_xboxrt_audio_isrold`; the console's `xbaudio` `streams:` and `pump:` lines |
| LFOs, DLS2 filters and effects (DSLFODESC, the DSP effects image) | not modelled ("What it does not do") | - |

`WlXboxApuQueue` (`apu.h`, `apu_queue.c`): the depth a caller keeps the frames queued ahead of an output on a
thread of its own. It starts at the caller's base (xbox/runtime: 48 frames, 32 ms), goes 24 frames deeper at each
tick that finds the output ran dry since the last one (to the caller's maximum: 120, 80 ms), and 8 frames back after
each 15000 frames made without (to the base); the output drains the extra, nothing is dropped. A base equal to the
maximum is a fixed depth (the runtime's switch `audioqueueold`).

## Cost

`xbox/tests/apu/bench_xboxapu.c` plays a scene shaped like what a title plays in a level (Halo's): 26 voices a
frame, most of them mono ADPCM streams near 22 kHz sent to three bins, stereo ADPCM loops at
44.1 kHz, 16-bit PCM voices with five or six targets, a few silent, some moving, and one of each
rarer case. Counted on ppc-be (-O3 -mcpu=750, `tools/qemu_icount.py`, `BENCH_NO_SUM=1`, (900 - 300
frames) / 600): about 43 700 instructions a frame playing (46 600 before the first cuts), 22 300 silent
and 1 540 paused (`BENCH_VOICES=mute` silences every target, `BENCH_VOICES=pause` pauses the voices; a
silent voice is not interpolated or mixed, but its samples are still fetched and its ADPCM decoded, to keep
its position, its stream's notifications and the two samples it resumes from exact); Halo's a10 shape
(`BENCH_VOICES=a10`) about 31 100 (36 400 before), d40's 27 200 (31 200). On the host (x86-64, -O2) about
4 us a frame. Its checksum over 3000 frames (a ctest) pins the bins and the output bit for bit. On the
console the a10 fight's profile puts audio at 4.3% of the frame (`xbox/docs/console-cycle-budget.md`,
section 3); in the d3d8 route's Dolphin profiles (the a10 fight, d40) the APU's frames took about 10% of the
guest thread's samples before the first cuts.

What makes it that cheap: ADPCM decoded a block at a time through one table whose entries point at
their next row, gains worked out only when they change, a voice whose volume, envelope, target and
format words are the last frame's queuing the additions kept from that frame (its plan), the waiting
additions of every bin made in one call, up to eight voices a pass with a multiply-high each, a paused
voice passed over in the list walk, a frame whose samples lie in one run (a decoded block, a page, a
segment of 16-bit PCM) taken without the fill loop. `WlXboxApuConfig.plain` (the runtime: a file
`apuplain` in the title folder, `WL_XB_APU_PLAIN=1` on the host; the bench: `BENCH_PLAIN=1`) runs the
plain paths instead, for an A/B: the same bins and output, bit for bit (`bench_xboxapu_plain`).

The first cuts (a10: 36 400 to 31 100 instructions a frame):
- **Bins no one reads are not made.** A bin outside the stereo mix and `WlXboxApuConfig.bins_read` (an
  effect send, 10..31, while the GP's program does not run: Halo sends every 3D voice to bin 10, a third
  of its additions) has its waiting additions dropped at the frame's end and reads 0; a multipass voice
  makes every bin before it reads its own. `bins_read` is all of them by default (tests, captures);
  xbox/runtime sets 0, all while `WL_XB_AUDIO_HASH` hashes them. The output is the same
  (`bench_xboxapu_a10_heard`, `unread_bins_are_not_made_and_the_output_is_the_same`).
- **A steady voice's frame on a short path** (`voice_steady`): playing, not new, no envelope, not
  multipass, where the last frame left it (CBO), at its pitch and with its plan's words, as nearly every
  voice frame of a level is; the general path's envelope, pitch, gain and plan work is not done again.
- **Interpolation where the source does not stop** in four-sample passes (`interp_whole`, both channels
  of a stereo voice at once), and a mono ADPCM voice whose two kept samples are the decoded block's
  before its run interpolated from the block itself, not copied (`interp_whole16`).

`WlXboxApuConfig.old` (the runtime: a file `apuold` in the title folder, `WL_XB_APU_OLD=1` on the host;
the bench: `BENCH_OLD=1`) puts the paths before them back (every bin made, every voice by
`voice_frame`), for an A/B on the console: the same bins and output (`bench_xboxapu_old`,
`bench_xboxapu_a10_old`), about as many instructions as before.

The apu2 cuts (ppc-be, instructions an audio frame: a10 31 100 to 29 400, d40 27 200 to
25 400; the decoder 4 470 to 3 540, the general path's fill and fetch at a block's end about 2 200 to 0):
- **An ADPCM voice's frame read from its decoded blocks** (`adpcm_steady`), mono and stereo: where the
  frame goes on into the stream segment's next block, that block is decoded there (as `fetch_stream`
  would) and the frame's samples are s0, s1, the first block's rest and the next block's first ones, side
  by side (`apu->cross`); a third of Halo's voice frames crossed a block and took the general path's fill
  and fetch loops before.
- **The IMA decoder in the processor's own instructions** on the Wii (and ppc-be): eight a nibble where
  GCC made ten (the entry's difference read by the load that moves to it, `lwzux`; the clamp off the
  common path), the same samples.
`WlXboxApuConfig.old2` (a file `apu2old`, `WL_XB_APU2_OLD=1`, the bench's `BENCH_OLD2=1`) puts the paths
before it back: the same bins and output (`adpcm_streams_play_the_same_with_and_without_apu2old`, random
ADPCM blocks at four pitches, their segments ending inside blocks; `bench_xboxapu_a10_old2`).
Tried and left: the interpolation and the additions made in one pass (a sample's additions as it is made,
no frame stored): no fewer instructions while Halo's effect send is not kept (its additions must still be
queued for a multipass voice); paired singles: not bit for bit (a sample times a gain needs 31 bits, a
single's mantissa has 24).

The apu3 cut (ppc-be, instructions an audio frame in runs of 6 frames, the runtime's
4 ms tick: a10 29 650 to 24 450, d40 25 630 to 21 260; the per-voice books, checks and calls about 10 000
to 4 900): **frames made at once, voice by voice** (`wl_apu_vp_window`). A run of 2 or more frames makes
up to 8 of them together where no voice can do anything in them but play on: none idle in a list (a
trap), none multipass (it reads a bin), every one steady (`steady_check`: its gains and pitch held, no
envelope) and its samples there (`window_fits`: within its stream segment and the list's next segments
that have samples, or before a buffer's end). Nothing one of those frames does is then seen by another
voice, or by the guest before the last one, so each voice makes its frames one after the other: its
checks once, its channels' frames as one row of 32 x frames samples, one addition to each of its bins for
all of them (the bins' integer sums do not care in which order), the output mixed frame by frame from the
window's rows. An ADPCM stream voice's frames are one interpolation over its block's rest and the next
blocks decoded in a row (`adpcm_window`), its books set as the last frame would leave them. Every frame's
bins (`on_frame`), output, positions and counts are the frames' made one at a time. In the bench's Halo
shapes about 9 frames in 10 go so; a run that stops for the guest (a trap, a list played out) or a voice
moved by the guest makes its next frames one at a time.
`WlXboxApuConfig.old3` (a file `apu3old`, `WL_XB_APU3_OLD=1`, the bench's `BENCH_OLD3=1`) makes every
frame alone: the same bins and output (`random_voices_play_the_same_with_and_without_apu3old`: ADPCM
streams fed list after list, 16-bit, 8-bit and ADPCM buffers looping and played out, moved between runs
of random lengths; the bench at runs of 50, 6 and 1 frames, `BENCH_RUN`). The window's memory: about
90 KB (`wl_apu_vp_window_new`, none with `old3`; 75 KB before apu4's quarter-rate bins).

The approx cut, the first that is **not exact** (ppc-be, runs of 6 frames: a10
24 450 to 20 160 instructions a frame, d40 21 260 to 18 320): **the 22 kHz voices at half the rate**.
In the frames made at once, an ADPCM stream voice whose step is 1/2 or less (pitch -4096 or below: a
source at 24 kHz or less, Halo's 3D voices near 22 kHz) is interpolated at twice its step, the
frames' even samples alone (the same samples as the exact path's), and mixed into half-rate bins;
each such bin is made whole once for the window: its even samples are those sums (the exact bins'
even samples, so the output's even samples are the exact output's), an odd one the 4-point cubic at
the midpoint, (9 (h[j] + h[j + 1]) - h[j - 1] - h[j + 2]) / 16 (the mean of the two at the window's
ends). Such a source has nothing above 12 kHz, so what changes is the top of its band: the cubic
takes -0.5 dB at 6 kHz, -1.5 dB at 8 kHz, -3 dB at 10 kHz (on top of the linear interpolation's own
-6 dB there), leaves an image of a tone at f at 24 kHz - f (-10 dB of a 10 kHz tone, -25 dB
of a 6 kHz one, where the exact path has the interpolation's images at 22 kHz - f), and the
interpolation's images of the source, at 22 kHz - f, fold back to f + 2 kHz (-22 dB of a 5 kHz tone,
-14 dB of an 8 kHz one). Halo's levels' 22 kHz voices
are about three quarters of the voice frames; the 44.1 kHz voices (the music), the buffers, the
frames made one at a time and every frame with an event in it stay exact. What the guest sees (the
positions, the notifications and interrupts, the runs' lengths, the voice records) is the exact
path's to the bit. `WlXboxApuConfig.exact` (a file `apuexact`, `WL_XB_APU_EXACT=1`, the bench's
`BENCH_EXACT=1`) gives the exact mix (`the_half_rate_mix_keeps_what_the_guest_sees_and_the_even_samples`;
the bench's Halo shapes' exact checksums, `bench_xboxapu_a10_half` and `_d40_half` the half-rate
mix's). Against the exact output: the bench's scenes about 60 dB SNR; Halo's a10 and d40 (deterministic
host runs, the same play) 30-32 dB, the difference -50 dB of the signal under 2 kHz, -31 dB at 2-6 kHz,
-15 dB at 6-10 kHz, and above 10 kHz about as loud as what is there (the exact path's own interpolation
images, now the cubic's); the menu's sound the same. The half-rate bins: 23 KB more
for the window.

The approx2 cuts, exact again: **fewer frames made alone**. In Halo (deterministic
host runs) 16% of a30's frames, 20% of a10's and 12% of d40's were made one at a time, at up to twice
a window frame's cost (the Wii's a30 profile: 40% of the APU's time). Two reasons made nearly all of
them: the guest's segment table writes (DirectSound feeds a stream through the methods about every
10 frames; each one bumps `sge_gen`, so every stream voice's cached segment looked stale until its
next fetch took it again: two thirds of the windows refused), and the voices whose gains, targets or
pitch the guest moved (a window refused for the frame with the ramp and the one after it, where the
plan is made). Now a window reads a stale stream segment again at once (the values fetch_stream would
read at its next fetch: nothing writes the table inside a run), takes a moved pitch as the voice's
next frame would, and plays a moved voice too: its first frame from a copy of its samples, each
changed gain ramping over it as `mix_targets` does, the frames after it by the plan the next frame
would make, queued with the others. Halo's frames made alone: a30 16% to 5%, a10 20% to 6%, d40 12%
to 3% (the rest: a stream's list ending inside the next two frames, runs of one frame, idle and new
voices); the same output, bins and voice records to the bit (exact mode: Halo's a10, a30 and d40 hash
files the same with and without `approx2_old`; `moved_voices_play_the_same_with_and_without_apuapprox2old`;
the bench with `BENCH_SEGW=1`, a segment table write before every other run). ppc-be, runs of 6
frames with `BENCH_SEGW=1`: a10 26 480 to 20 300 instructions a frame, d40 23 530 to 18 560, a30
22 900 to 18 010 (without the writes the bench's windows were already whole: about the same). With
the half-rate mix on, more frames go through it: Halo's output against the exact one 1 dB lower
(a30 38.1 to 37.0 dB SNR, a10 31.3 to 30.4, d40 29.8 to 28.9), the same bands as above.
`WlXboxApuConfig.approx2_old` (a file `apuapprox2old`, `WL_XB_APU_APPROX2_OLD=1`, the bench's
`BENCH_APPROX2_OLD=1`) puts the windows back as they were.

The approx3 cuts, smaller ones in the frames at once. Halo keeps two 16-bit loops of
silence playing all level long (every window has them): a 16-bit buffer voice whose samples in the
window are all 0 (and s0, s1) is now one scan of words, its position and books moved on as its frames
would move them, no frame made. An ADPCM stream voice's last block is copied back from s0 on, not
whole (`blk_from`: a sample before it is decoded again by `adpcm_sample`, which no steady path reads).
A stream's next segments are counted only as far as the window's frames read. The interpolation of a
window no longer ORs its samples to find silence (a row of 0s mixed adds nothing: the same output),
its second source pointer kept in a register of its own (GCC had made it two loads and a move a
sample), and the half-rate cubic runs two samples a pass. All of those leave the output, bins and
voice records the same to the bit. One approximation more: a moved voice (gains or targets moved, ~4%
of a10's window voices) at 24 kHz or below goes through the half-rate mix too, its first frame's ramp
taken at the even samples (the exact ramp's gains there). ppc-be, runs of 6 frames with
`BENCH_SEGW=1`: a10 20 290 to 19 110 instructions a frame, d40 18 550 to 17 470, a30 18 000 to 16 790
(runs of 1 frame unchanged). Halo's output against the exact mix (deterministic host runs): a30 37.0
dB SNR as before, a10 30.4 to 30.3, d40 29.1 as before; the menu the same. `WlXboxApuConfig.approx3_old`
(a file `apuapprox3old`, `WL_XB_APU_APPROX3_OLD=1`, the bench's `BENCH_APPROX3_OLD=1`) puts them back;
`voices_play_the_same_with_and_without_apuapprox3old` holds the exact cuts to the bit and the guest's
view of the approximate one.

The apu4 cuts. Exact: a window's output is mixed in one pass over all its frames (the
bins' rows and the output run on from frame to frame; nothing a frame's GP command does moves the
mix), both sides clipped in one loop. One approximation more, without exact: a quiet voice, its
loudest target below -20 dB (`plan_loud`, kept by `plan_make`; 41% of a30's window voice frames in a
deterministic host run), is mixed one rate lower: a 24 kHz one at 12 kHz, a 48 kHz one at 24; and a
voice at 12 kHz or below at 12 kHz (3% of them). The quarter-rate rows (every fourth sample and the
window's end twice) go to bins of their own, made whole into the half-rate bins by the same cubic
midpoints before those are made whole. Moved voices keep their rate. ppc-be, runs of 6 frames with
`BENCH_SEGW=1`: a10 19 110 to 18 880 instructions a frame, d40 17 470 to 17 230, a30 16 790 to 16 550
(the exact cuts; the bench's voices are all loud); with `BENCH_QUIET=1` (two mono voices in five 25 dB
down, as Halo plays) against `BENCH_APU4_OLD=1`: a10 19 060 to 18 020 (-5.5%), d40 17 400 to 16 730
(-3.8%), a30 16 690 to 15 990 (-4.2%). Halo's output against the exact mix (deterministic host runs of fps_a30 and
fps_a10): a30 37.1 dB SNR to 36.6, a10 31.2 to 30.8 (at -14 dB instead of -20: 32.6 and 29.6). A cache
of decoded ADPCM blocks was measured and dropped: 11% of a30's decodes repeat a block within the last
4096, 3% within 1024, and 2.4% find its bytes rewritten. `WlXboxApuConfig.apu4_old` (a file `apu4old`,
`WL_XB_APU4OLD=1`, the bench's `BENCH_APU4_OLD=1`) puts them back;
`voices_play_the_same_with_and_without_apu4old` holds the exact cuts to the bit and the guest's view of
the approximate one. The runtime's audio status logs a `windows:` line: the share of frames made at
once, frames a window and a tick's run, voice frames at half and a quarter of the rate.

In Halo's levels (deterministic host runs: a10's bridge, a30 and d40 from their checkpoints,
60-90 s of play each) a frame has 17-22 playing voices and 13-24 paused ones in the lists: 70-83%
mono ADPCM streams near 22 kHz into two 3D submixes and the effect send (3 additions each), 8-20%
stereo ADPCM streams at 44.1 kHz to front left and right, 10% silent 16-bit loops; no envelopes; 98% of
the voice frames repeat the last frame's additions (plan), 1% move a gain; 65-69% of the frames'
samples lie in one run; 40-55 additions a frame over 5 bins (the two submixes and the effect send
11-17 each). The bench's `BENCH_VOICES=a10`, `a30` and `d40` play those shapes.

In Halo (a deterministic host run of a10's menu and opening, 100 s of sound) a frame has 8.7 voices:
77% ADPCM, 70% streams, a fifth with a silent source; 1.8 ADPCM blocks are decoded a frame, and a
block's bytes come again in 9% of decodes within 64 blocks, 15% within 1024: too few for a decode
cache to pay for its lookups.

## Tests

`xbox/tests/apu/test_xboxapu.c` (host and ppc-be), DirectSound's method sequences in a synthetic
guest memory: 16-bit PCM through scattered pages reaching its bins exactly, volumes in 1/64 dB,
8/24/32-bit and stereo formats, pitch at half and double rate, a loop's wrap and a one-shot's end
(position, notifier, interrupt), the idle-voice trap and the guest's answer, Xbox ADPCM against
`wl_xbox_adpcm_decode_block` (64 samples a block, blocks across pages), a stream's two segment
lists (each run ending with the list it played out), its starvation and refill, the amplitude envelope's stages, a multipass voice, the GP's
command word and the fence, a 3D voice's submix bins, and the AC'97 bus master's descriptors,
status and interrupt, and its halt at the last valid buffer. `bench_xboxapu_checksum` (host and ppc-be): the benchmark's scene for 3000
frames, its checksum of every frame's bins and output against the one the voice processor made
before it was reworked for speed.
