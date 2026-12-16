/* the SH-4's add, subtract, multiply and divide, rounding toward zero, by
 * the EE's FPU and a correction of its last bit. the EE's FPU isn't IEEE's:
 * it keeps one guard bit of a sum's smaller operand, so a sum of opposite
 * signs can come out a step larger in magnitude than the SH-4's; its
 * product is the SH-4's or a step smaller, and its quotient within a step
 * either way. play's C reaches these through engine/tools/eefloat.py, which
 * gives each of the game's add.s, sub.s, mul.s and div.s a call here, so
 * play gives the SH-4's bits on the console and in PCSX2 alike
 * (ENGINE.md#numbers).
 *
 * ee_fOP_N takes its operands in $f10 and $f11 and leaves the answer in
 * $fN, and in $f10, as it returns: a call is three instructions, the two
 * moves of the operands and the call, so the game's programs grow by two
 * words an operation. each changes $1, $13, $14, $24, HI1 and LO1 besides,
 * which the game's code holds none of (engine/tools/eecc.py's FIXED). $15
 * keeps a leaf's return address over the call, so none here writes it. the
 * EE waits for an FPU or multiplier result where an instruction reads it */
	.set	noreorder
	.set	noat
	.text

/* a sum: a difference where the signs part. where the operand of the
 * smaller exponent lost a set bit below its guard bit, the EE's difference
 * is the exact one's next magnitude up, unless the exact difference lies
 * between two of the answer's steps, as it does where the answer keeps the
 * larger operand's exponent and the guard bit was set. $24 holds a's word
 * and $13 the addend's */
	.macro	SUM_FIX	out
	xor	$1, $24, $13
	bgez	$1, \out		/* signs alike: exact */
	srl	$1, $24, 23
	andi	$1, $1, 0xff		/* a's exponent */
	srl	$14, $13, 23
	andi	$14, $14, 0xff		/* b's exponent */
	subu	$1, $1, $14		/* d, a's over b's */
	bgez	$1, 1f
	nop
	subu	$1, $0, $1		/* d, b's over a's */
	move	$13, $24		/* the smaller is a */
	srl	$14, $24, 23
	andi	$14, $14, 0xff
1:	/* $1 the difference of exponents, $13 the smaller's word, $14 its
	 * exponent */
	beqz	$14, \out		/* the smaller is a zero */
	sltiu	$24, $1, 2
	bnez	$24, \out		/* nothing below the guard bit */
	addu	$14, $14, $1		/* the larger's exponent */
	xori	$24, $14, 0xff
	beqz	$24, \out		/* past the SH-4's range: the EE's stands */
	sltiu	$24, $1, 25
	beqz	$24, 2f			/* all of it below the guard bit */
	addiu	$1, $1, -1
	sll	$13, $13, 9
	srl	$13, $13, 9
	lui	$24, 0x80
	or	$13, $13, $24		/* the smaller's mantissa */
	srlv	$24, $13, $1
	sllv	$24, $24, $1
	beq	$24, $13, \out		/* no set bit below the guard bit */
	srlv	$24, $13, $1
	andi	$24, $24, 1		/* the guard bit */
	beqz	$24, 2f
	mfc1	$13, $f10
	srl	$1, $13, 23
	andi	$1, $1, 0xff
	beq	$1, $14, \out		/* between two steps: the EE's is exact */
	nop
2:	mfc1	$13, $f10
	addiu	$13, $13, -1
	mtc1	$13, $f10
	.endm

/* a product: the EE's mantissa, or one more, is the exact product's top 24
 * bits, which the multiplier gives */
	.macro	MUL_FIX	out
	srl	$1, $24, 23
	andi	$1, $1, 0xff
	beqz	$1, \out		/* a zero */
	srl	$1, $13, 23
	andi	$1, $1, 0xff
	beqz	$1, \out
	lui	$1, 0x80
	sll	$24, $24, 9
	srl	$24, $24, 9
	or	$24, $24, $1
	sll	$13, $13, 9
	srl	$13, $13, 9
	or	$13, $13, $1
	multu1	$24, $13
	mflo1	$24
	mfhi1	$13			/* the product's top 16 of 48 bits */
	andi	$1, $13, 0x8000
	beqz	$1, 1f
	srl	$24, $24, 23
	srl	$24, $24, 1
	b	2f
	sll	$13, $13, 8
1:	sll	$13, $13, 9
2:	or	$24, $24, $13		/* the exact mantissa */
	mfc1	$13, $f10
	srl	$1, $13, 23
	andi	$1, $1, 0xff
	beqz	$1, \out		/* flushed to zero */
	addiu	$1, $1, -255
	beqz	$1, \out		/* saturated: the EE's largest has no next */
	xor	$1, $24, $13
	sll	$1, $1, 9
	beqz	$1, \out
	addiu	$13, $13, 1
	mtc1	$13, $f10
	.endm

/* a quotient c: exact where c times b doesn't pass a and c's next step
 * times b does. by integers, with t the shift that puts a's mantissa
 * against c's times b's, r = (ma << t) - mc * mb holds 0 <= r < mb. the
 * EE's is within a step, and two looks settle it. $8, $9 and $10 go to the
 * stack for the while */
	.macro	DIV_FIX	out, raw
	srl	$14, $13, 23
	andi	$14, $14, 0xff
	beqz	$14, \raw		/* by a zero, which the test before EDGE took */
	srl	$1, $24, 23
	andi	$1, $1, 0xff
	beqz	$1, \out		/* a zero */
	nop
	addiu	$sp, $sp, -48
	sq	$8, 0($sp)
	sq	$9, 16($sp)
	sq	$10, 32($sp)
	subu	$8, $1, $14
	addiu	$8, $8, 150		/* t, but for c's exponent */
	lui	$10, 0x80		/* the hidden bit */
	sll	$24, $24, 9
	srl	$24, $24, 9
	or	$24, $24, $10		/* ma */
	sll	$13, $13, 9
	srl	$13, $13, 9
	or	$13, $13, $10		/* mb */
	li	$14, 2
1:	mfc1	$9, $f10
	srl	$1, $9, 23
	andi	$1, $1, 0xff
	beqz	$1, 4f			/* flushed to zero */
	addiu	$9, $1, -255
	beqz	$9, 4f			/* saturated: the EE's largest has no next */
	subu	$1, $8, $1		/* t */
	addiu	$9, $1, -20
	sltiu	$9, $9, 8
	beqz	$9, 4f			/* no such shift: leave it */
	dsllv	$1, $24, $1		/* ma << t */
	mfc1	$9, $f10
	sll	$9, $9, 9
	srl	$9, $9, 9
	or	$9, $9, $10		/* mc */
	multu1	$9, $13
	mflo1	$9
	dsll32	$9, $9, 0
	dsrl32	$9, $9, 0
	dsubu	$1, $1, $9		/* less the product's low word */
	mfhi1	$9
	dsll32	$9, $9, 0
	dsubu	$1, $1, $9		/* r */
	bltz	$1, 2f
	dsubu	$9, $1, $13
	bltz	$9, 4f			/* r < mb: exact */
	mfc1	$9, $f10
	addiu	$9, $9, 1
	b	3f
	mtc1	$9, $f10
2:	mfc1	$9, $f10
	addiu	$9, $9, -1
	mtc1	$9, $f10
3:	addiu	$14, $14, -1
	bnez	$14, 1b
	nop
4:	lq	$8, 0($sp)
	lq	$9, 16($sp)
	lq	$10, 32($sp)
	addiu	$sp, $sp, 48
	.endm

/* past the SH-4's range: its rounding toward zero stops at the largest
 * float, where the EE's FPU, which has no infinity, goes on to its exponent
 * 255. every answer of two operands short of 255 passes here */
	.macro	CLAMP
	mfc1	$13, $f10
	srl	$1, $13, 23
	andi	$1, $1, 0xff
	xori	$1, $1, 0xff
	bnez	$1, 8f
	lui	$1, 0x8000
	and	$13, $13, $1
	lui	$1, 0x7f7f
	ori	$1, $1, 0xffff
	or	$13, $13, $1
	mtc1	$13, $f10
8:
	.endm

/* an operand of exponent 255, which the SH-4 holds an infinity or a NaN
 * and the EE a number past the largest. the answer is PCSX2's, by integers,
 * so the console and PCSX2 alike give it: IEEE's, of the operands as IEEE
 * reads them, then a NaN the largest float and an infinity the largest of
 * its sign. PCSX2's answers play every title demo through as the
 * Dreamcast does. the EE's own, past the largest, sent Sonic another way at
 * a landing's division by zero in the first demo's event; the SH-4's
 * infinities and NaNs sent him off Speed Highway; and the largest float
 * for an operand past it, short of IEEE, did as well. $24 holds a's word
 * and $13 b's */
	.macro	EDGE	out
	srl	$1, $24, 23
	andi	$1, $1, 0xff
	xori	$1, $1, 0xff
	beqz	$1, \out
	srl	$1, $13, 23
	andi	$1, $1, 0xff
	xori	$1, $1, 0xff
	beqz	$1, \out
	nop
	.endm

/* the largest float, a NaN's answer */
	.macro	LARGEST	out
	lui	$1, 0x7f7f
	ori	$1, $1, 0xffff
	b	\out
	mtc1	$1, $f10
	.endm

/* the largest float of the sign in $14's top bit, an infinity's answer */
	.macro	LARGEST_SIGNED	out
	lui	$1, 0x7f7f
	ori	$1, $1, 0xffff
	or	$14, $14, $1
	b	\out
	mtc1	$14, $f10
	.endm

/* to nan where x is a NaN: its exponent 255 and its mantissa not 0 */
	.macro	IF_NAN	x, nan
	sll	$1, \x, 1
	lui	$14, 0xff00
	sltu	$1, $14, $1
	bnez	$1, \nan
	nop
	.endm

/* a sum where a or b has exponent 255: a NaN, infinities of two signs a
 * NaN, else the infinity */
	.macro	SUM_EDGE	out
	IF_NAN	$24, 20f
	IF_NAN	$13, 20f
	srl	$1, $24, 23
	andi	$1, $1, 0xff
	xori	$1, $1, 0xff
	bnez	$1, 21f			/* a finite: b's infinity */
	srl	$14, $13, 23
	andi	$14, $14, 0xff
	xori	$14, $14, 0xff
	bnez	$14, 22f		/* b finite: a's infinity */
	xor	$1, $24, $13
	bltz	$1, 20f			/* infinities of two signs */
	nop
22:	srl	$14, $24, 31
	b	23f
	sll	$14, $14, 31
21:	srl	$14, $13, 31
	sll	$14, $14, 31
23:	LARGEST_SIGNED	\out
20:	LARGEST	\out
	.endm

/* a product where a or b has exponent 255: a NaN, an infinity by a zero a
 * NaN, else an infinity of the two signs */
	.macro	PRODUCT_EDGE	out
	IF_NAN	$24, 20f
	IF_NAN	$13, 20f
	srl	$1, $24, 23
	andi	$1, $1, 0xff
	beqz	$1, 20f			/* a zero */
	srl	$1, $13, 23
	andi	$1, $1, 0xff
	beqz	$1, 20f			/* b zero */
	xor	$14, $24, $13
	srl	$14, $14, 31
	sll	$14, $14, 31		/* the sign */
	LARGEST_SIGNED	\out
20:	LARGEST	\out
	.endm

/* a quotient where a or b has exponent 255, b not zero: a NaN, infinity by
 * infinity a NaN, an infinity over anything an infinity, else a zero, each
 * of the two signs */
	.macro	QUOTIENT_EDGE	out
	IF_NAN	$24, 20f
	IF_NAN	$13, 20f
	xor	$14, $24, $13
	srl	$14, $14, 31
	sll	$14, $14, 31		/* the sign */
	srl	$24, $24, 23
	andi	$24, $24, 0xff		/* a's exponent */
	srl	$13, $13, 23
	andi	$13, $13, 0xff		/* b's */
	and	$1, $24, $13
	xori	$1, $1, 0xff
	beqz	$1, 20f			/* infinity by infinity */
	xori	$1, $24, 0xff
	bnez	$1, 21f			/* a finite: over an infinity, a zero */
	nop
	LARGEST_SIGNED	\out
21:	b	\out
	mtc1	$14, $f10
20:	LARGEST	\out
	.endm

/* by a zero, or a number too small for the FPU: the largest float of the
 * two signs, whatever a is, as PCSX2 gives it first */
	.macro	BY_ZERO	out
	xor	$14, $24, $13
	srl	$14, $14, 31
	sll	$14, $14, 31
	LARGEST_SIGNED	\out
	.endm

/* the four for an answer in $fN */
	.macro	FOUR	n
	.globl	ee_fadd_\n
	.ent	ee_fadd_\n
ee_fadd_\n:
	mfc1	$24, $f10
	mfc1	$13, $f11
	add.s	$f10, $f10, $f11
	EDGE	6f
	SUM_FIX	9f
9:	CLAMP
7:	jr	$31
	mov.s	$f\n, $f10
6:
	SUM_EDGE	7b
	.end	ee_fadd_\n

	.globl	ee_fsub_\n
	.ent	ee_fsub_\n
ee_fsub_\n:
	mfc1	$24, $f10
	mfc1	$13, $f11
	sub.s	$f10, $f10, $f11
	EDGE	6f
	lui	$1, 0x8000
	xor	$13, $13, $1		/* the addend's sign */
	SUM_FIX	9f
9:	CLAMP
7:	jr	$31
	mov.s	$f\n, $f10
6:
	lui	$1, 0x8000
	xor	$13, $13, $1		/* the subtrahend's sign */
	SUM_EDGE	7b
	.end	ee_fsub_\n

	.globl	ee_fmul_\n
	.ent	ee_fmul_\n
ee_fmul_\n:
	mfc1	$24, $f10
	mfc1	$13, $f11
	mul.s	$f10, $f10, $f11
	EDGE	6f
	MUL_FIX	9f
9:	CLAMP
7:	jr	$31
	mov.s	$f\n, $f10
6:
	PRODUCT_EDGE	7b
	.end	ee_fmul_\n

	.globl	ee_fdiv_\n
	.ent	ee_fdiv_\n
ee_fdiv_\n:
	mfc1	$24, $f10
	mfc1	$13, $f11
	div.s	$f10, $f10, $f11
	srl	$1, $13, 23
	andi	$1, $1, 0xff
	beqz	$1, 5f			/* by a zero, first */
	nop
	EDGE	6f
	DIV_FIX	9f, 7f
9:	CLAMP
7:	jr	$31
	mov.s	$f\n, $f10
6:
	QUOTIENT_EDGE	7b
5:	BY_ZERO	7b
	.end	ee_fdiv_\n
	.endm

	.irp	n, 0,1,2,3,4,5,6,7,8,9,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	FOUR	\n
	.endr
