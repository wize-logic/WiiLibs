# SPDX-License-Identifier: MIT
# A tiny synthetic EE program for ps2/tests (no game data): a loop, a call, 32- and 64-bit stores, a
# byte store, a 64-bit shift, then the Exit syscall. ps2_smoke.py checks the words it leaves at
# 0x00200000 (guest little-endian, read by the runtime: the same values on a big-endian host).
# Assembled with clang --target=mipsel-unknown-elf -march=mips3; position-independent (bal, no
# relocations) so ps2_smoke.py wraps .text into an executable without a linker.
        .set noreorder
        .text
        .globl _start
_start:
        li      $t0, 0                  # sum of 10..1
        li      $t1, 10
1:      addu    $t0, $t0, $t1
        addiu   $t1, $t1, -1
        bnez    $t1, 1b
        nop
        lui     $t2, 0x0020             # 0x00200000
        sw      $t0, 0($t2)             # 55
        bal     twice
        move    $a0, $t0                # (delay slot)
        sw      $v0, 4($t2)             # 110
        li      $t3, 0x1234
        dsll32  $t4, $t3, 0
        daddiu  $t4, $t4, 0x5678        # 0x0000123400005678
        sd      $t4, 8($t2)
        li      $t5, 0xAB
        sb      $t5, 16($t2)
        sb      $t5, 23($t2)            # the top byte of the word at 20
        dsrl32  $t6, $t4, 0             # 0x1234
        sw      $t6, 24($t2)
        li      $v1, 4                  # Exit
        syscall
        nop
twice:
        jr      $ra
        addu    $v0, $a0, $a0           # (delay slot)
