#include "common_asm.inc"

// Clamping is only required if the encoder gives overflow warnings.
#define CLAMP_OUTPUT 0

// Unrolling saves 1.75 cycles per sample, but uses a lot more RAM.
#define UNROLL 0

state   .req r0
buffer  .req r1
data    .req r2
size    .req r3
zM1     .req r4
zM2     .req r5
tap     .req r6
quant   .req r7
n       .req r8
mask    .req r9 // also used for ceiling divide bias
adapt   .req r10
temp    .req r12

.macro adpcm4_decode zM1, zM2
    sub   tap, tap, tap, asr #3
    add   tap, \zM2
    asr   temp, tap, #8
#if CLAMP_OUTPUT
    teq   temp, temp, lsl #32-8
    eormi temp, mask, temp, asr #31
#endif
    strb  temp, [buffer], #1
    ror   n, #4
    asrs  temp, n, #32-4
    sub   \zM2, \zM1, \zM2
    mlane \zM2, quant, temp, \zM2
    // zM1 and zM2 now swapped
    lsls  temp, #1 + 2
    negmi temp, temp
    add   temp, #27 << 2
    mla   temp, quant, temp, mask
    lsr   quant, temp, #5 + 2
.endm

.global sndADPCM4_fill_asm
sndADPCM4_fill_asm:
    stmfd sp!, {r4-r10}

    ldmia state, {zM1,zM2,tap,quant}
    mov mask, #127

.loop:
    ldr   n, [data], #4
#if UNROLL
.rept 8/2
#endif
1:  adpcm4_decode zM1, zM2 // zM1 and zM2 get swapped...
    adpcm4_decode zM2, zM1 // ... and swapped back
#if UNROLL
.endr
#else
    adds  size, #1<<(32-3+1) // Count up the 8 samples, two per iter
    bcc   1b
#endif
    subs  size, #8/2 // size is provided as number of bytes
    bne   .loop

    stmia state, {zM1,zM2,tap,quant}

    ldmfd sp!, {r4-r10}
    bx lr
