# Tekken 5 (USA) boot on the x86 host

What it took to bring Tekken 5 from its boot stall to its first images in
ps2-web-recomp on the x86 host (soft GS, `scripts/port.sh --native-only`), and
what still stands between it and the title screen. Every fix is generic, a
numbered patch in `ps2/recomp/patches/` (0050-0079); none names the game.

## How the game boots

The boot ELF is a small stub. Its program headers hold the usual text and data,
a third file-backed segment high in RAM (the stub's own loader code and data,
including the path of the IOP replacement image), and an executable segment
with no file contents whose memory size reaches over that third segment (a
code window). The stub reboots the IOP with the replacement image from the
disc, reads the compressed real program from the disc and unpacks it into RAM
above the stub's bss, then crt0 calls `main` inside the unpacked image.

## Fixes

1. **0050 runtime: load_elf clears every segment's zero tail before copying
   file contents.** The runtime loaded segments in order and zero-filled each
   one's `memsz - filesz` tail right after it. The code window's tail covered
   the third segment, so its data (the reboot path among it) was wiped. The
   reset packet then carried `"rom0:UDNL "` with an empty image name, the IOP
   came back without the replacement modules, and thread 1 polled forever on an
   alarm-signalled semaphore (the stall). The console's loader copies only file
   bytes; the loader now clears all tails first and copies every segment after.
   With it the reset names the replacement image, FILEIO/LOADFILE report
   version 3000, and the stub goes on to load the program.

2. **0051 scripts: capture code the game loads outside its ELF segments as a
   window image.** The unpacked program is not in the ELF, so its first call
   (`main`) is a miss outside every segment, which an entry point cannot fix.
   `windows.py capture` now treats such a miss like a code window: it saves the
   dumped image around it (bounded by the file-backed segments and the declared
   windows, so its base is stable) as `<base>_<crc>.bin`, and port.sh always
   passes the overlays folder.

3. **0052 scripts: a loaded image takes the program's data up to the next
   segment.** Some methods are reached only through virtual tables in the
   unpacked program's data, which sits past an empty stretch (its bss). With the
   data inside the image, eerecomp's data-word seeding finds them, instead of
   one exploring round per method.

4. **0053 eerecomp: direct calls between code window images seed the image
   called.** When a window ends up captured as more than one image, `jal` from
   one into the other was found one exploring round at a time.

5. **0054 scripts: a window image grows past its cap when the game runs code
   beyond it.** The declared window's capture stops at 256 KiB; this game
   unpacks about 2.7 MB of code into it, and the jump tables of the first part
   lay in the rest. A miss past the cap, in units the game wrote without a gap,
   now captures the whole run as one image.

6. **0055 eerecomp: pointers in code window images seed the program as
   candidates.** The unpacked program keeps pointers to functions of the ELF's
   own text in its data. They now reach the analysis as candidates, taken only
   where they decode as code (a new optional argument of `analyse`).

7. **0056 iop/sif: sceSifGetNextRequest and sceSifExecRequest; a call wakes a
   sleeping queue thread.** The game's own file server on the IOP registers a
   queue and sleeps, and serves requests with sifcmd #20/#21 when woken. The
   runtime only woke threads waiting in `sceSifRpcLoop`, so the first file
   request after the loading game was queued and never served. sifcmd now wakes
   the queue's thread as `iWakeupThread` does, and the two exports run one
   request and return to the caller. (The pending return address of an
   `sceSifExecRequest` in progress is not in save states.)

8. **0057 scripts: a window image grown once is captured whole again**, so a
   later dump does not add a smaller duplicate of the same window.

9. **0058 iop/modload: SetModuleFlags (#30)** answers success (`[iop] missing
   modload #30` from the sound driver).

10. **0059 iop/sif: LOADFILE's SearchModuleByName finds resident modules.**
    The HLE LOADFILE server answered every SearchModuleByName (#9) with -202.
    The game asks for the memory card server's module before it calls
    `sceMcInit`; told it is missing, it skipped the init, and a thread of
    priority 3 then polled `sceMcGetInfo`, which answers -100 ("not
    initialised") at once, in a delay loop forever. That thread never blocked,
    so the RPC server thread of the same priority never ran (the "busy-wait"
    of the previous diagnosis: no semaphore was held, and the kernel's
    equal-priority rule was right). The search now looks the name up among
    the IOP's modules.

11. **0060 dmac/vif: a DMA tag sent with TTE gives the VIF its upper two words
    only.** With CHCR.TTE the runtime sent the whole tag quadword, its lower
    half zeroed, to the VIF. Two zero words are harmless NOPs between commands
    but are counted as data by an UNPACK whose data runs across the next tag:
    the stream fell two words behind, data was read as a command with the I
    bit (`[vif1] unknown command`), VIF1 stalled, and the main thread waited
    for that DMA for good. `vif::transfer_words` takes a word count.

12. **0061 vu: MAX and MINI compare bits as sign-magnitude integers and pass
    denormals through.** A VU1 program built a GIF tag in a register the usual
    VU way: LOI loads an integer into I, and `MAXi.x vf1, vf0, I` copies it
    into a lane (NLOOP|EOP 0x8009, REGS 0xE, NREG 0x10000000). The runtime's
    MAX/MINI went through the EE FPU's compare key, which flushes denormals to
    zero, so every small integer came out as 0 while NREG (a normal float)
    survived: the kicked tag was `{0, 0x10000000, 0, 0}` (NLOOP 0, no EOP,
    REGS 0) and PATH1 read the whole of VU1 memory as one packet, eating every
    later kick as PRIM writes (every frame one colour). The VU orders the raw
    bits as PCSX2's `fp_max` does (both negative: the smaller as s32, else the
    larger), so nothing is flushed and -0 < +0; the interpreter, the VU0 macro
    forms, the compiled forms (`vmax`/`vmin`) and the web JIT all use it. The
    EE FPU's MAX.S/MIN.S and compares still flush. The GIF itself was right:
    a real XGKICK whose packet has no EOP goes on reading VU memory (wrapping)
    until it meets one, so a bad packet there is the program's or the VU's
    fault, not something the GIF should end.

13. **0062 eerecomp: pointers in the executable's data seed code window
    images as candidates.** The classes of the unpacked program keep their
    virtual tables in the boot ELF's initialised data, so methods reached only
    through them were found one exploring round at a time (each a miss at a
    virtual call). The ELF's data words that point into a window image now
    reach that image's analysis as candidates, taken where they decode.

## Where it stands

- Past the stall; the IOP reboots with the replacement modules and the game's
  own IOP modules (file manager, sound, stream) load.
- First real images: the loading mini-game draws from about frame 250, shows
  "NOW LOADING..." and then "PRESS START BUTTON".
- After START (0059, 0060) the IOP's stream module and the IPU decode the
  opening movie. With 0061 every image is drawn: the movie fades in from about
  frame 1750 (START at 1500). START during it leads through "NOW LOADING" to
  the first-boot difficulty prompt, then the mode menu, then the fighter
  select with its 3D models. Choosing a fighter in the story mode plays its
  intro, the versus screen and the fighters' entrances, and a fight starts:
  HUD, timer, "READY? FIGHT!", both fighters moving (frame 3400 on).
- Choosing a fighter first stopped at virtual calls into the unpacked
  program (missing code twice, one exploring round each): their virtual
  tables lie in the executable's own .data. 0062 seeds those pointers, and a
  run to frame 4200 records no miss.
- No blocker known to frame 4200. Untested: a whole fight, the movie left to
  end by itself (the title screen after it), sound, the memory card's save.
- Exploring needed 12 entry points (all inside the captured images) and three
  images: the unpacked program with its data, and two contents of the code
  window.

## Reproducing

    d=<dir>   # pristine ps2/recomp plus the patches
    scripts/port.sh tekken5 <iso> --native-only --frames 1500 --rounds 12
    build/native-tekken5/ps2run games/tekken5/disc/SLUS_210.59 --disc games/tekken5/disc.iso \
      --frames 4200 --press 1500:start --press 1900:start --press 2200:start --press 2350:start \
      --press 2600:cross --press 2800:start --press 3000:start --press 3200:start --press 3400:start \
      --frames-dir <dir> --frame-every 100    # PS2_ONE_THREAD=1 for one thread

That script skips the movie (1900), takes the difficulty (2200) and the story
mode (2350), picks the first fighter (2600) and skips the intros into a fight.
