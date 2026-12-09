/* RV32IMAC ChaCha20. Whole blocks with 4-byte-aligned input and output. */
.pushsection .text.bench_chacha_rv32_blocks,"ax",@progbits
.p2align 2
.global bench_chacha_rv32_blocks
.type bench_chacha_rv32_blocks,@function

.macro qr w0, w1, w2, w3
    add  \w0, \w0, \w1
    xor  \w3, \w3, \w0
    slli s6, \w3, 16
    srli \w3, \w3, 16
    or   \w3, \w3, s6
    add  \w2, \w2, \w3
    xor  \w1, \w1, \w2
    slli s6, \w1, 12
    srli \w1, \w1, 20
    or   \w1, \w1, s6
    add  \w0, \w0, \w1
    xor  \w3, \w3, \w0
    slli s6, \w3, 8
    srli \w3, \w3, 24
    or   \w3, \w3, s6
    add  \w2, \w2, \w3
    xor  \w1, \w1, \w2
    slli s6, \w1, 7
    srli \w1, \w1, 25
    or   \w1, \w1, s6
.endm

.macro double_round
    qr a4, t0, t4, s2
    qr a5, t1, t5, s3
    qr a6, t2, s0, s4
    qr a7, t3, s1, s5
    qr a4, t1, s0, s5
    qr a5, t2, s1, s2
    qr a6, t3, t4, s3
    qr a7, t0, t5, s4
.endm

.macro output word, offset
    lw  s6, \offset(a0)
    lw  t6, \offset(a2)
    add \word, \word, s6
    xor \word, \word, t6
    sw  \word, \offset(a1)
.endm

/* a0: state, a1: destination, a2: source, a3: full block count. */
bench_chacha_rv32_blocks:
    beqz a3, 3f
    addi sp, sp, -32
    sw s0, 0(sp)
    sw s1, 4(sp)
    sw s2, 8(sp)
    sw s3, 12(sp)
    sw s4, 16(sp)
    sw s5, 20(sp)
    sw s6, 24(sp)
    sw s7, 28(sp)
1:
    lw a4,  0(a0)
    lw a5,  4(a0)
    lw a6,  8(a0)
    lw a7, 12(a0)
    lw t0, 16(a0)
    lw t1, 20(a0)
    lw t2, 24(a0)
    lw t3, 28(a0)
    lw t4, 32(a0)
    lw t5, 36(a0)
    lw s0, 40(a0)
    lw s1, 44(a0)
    lw s2, 48(a0)
    lw s3, 52(a0)
    lw s4, 56(a0)
    lw s5, 60(a0)
    li s7, 5
2:
    double_round
    double_round
    addi s7, s7, -1
    bnez s7, 2b

    output a4, 0
    output a5, 4
    output a6, 8
    output a7, 12
    output t0, 16
    output t1, 20
    output t2, 24
    output t3, 28
    output t4, 32
    output t5, 36
    output s0, 40
    output s1, 44
    output s2, 48
    output s3, 52
    output s4, 56
    output s5, 60
    lw   t6, 48(a0)
    addi t6, t6, 1
    sw   t6, 48(a0)
    addi a1, a1, 64
    addi a2, a2, 64
    addi a3, a3, -1
    bnez a3, 1b

    lw s0, 0(sp)
    lw s1, 4(sp)
    lw s2, 8(sp)
    lw s3, 12(sp)
    lw s4, 16(sp)
    lw s5, 20(sp)
    lw s6, 24(sp)
    lw s7, 28(sp)
    addi sp, sp, 32
3:
    ret
.size bench_chacha_rv32_blocks, .-bench_chacha_rv32_blocks
.purgem qr
.purgem double_round
.purgem output
.popsection
