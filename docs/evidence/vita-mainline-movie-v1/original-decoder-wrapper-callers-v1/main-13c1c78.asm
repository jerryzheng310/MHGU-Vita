
docs/evidence/vita-mainline-movie-v1/original-decoder-wrapper-callers-v1/main-13c1c78.bin:     file format binary


Disassembly of section .data:

013c1bf8 <.data>:
 13c1bf8:	05840328 	streq	r0, [r4, #808]	; 0x328
 13c1bfc:	e59f0054 	ldr	r0, [pc, #84]	; 0x13c1c58
 13c1c00:	e08f1000 	add	r1, pc, r0
 13c1c04:	e1a00005 	mov	r0, r5
 13c1c08:	eb00bf7b 	bl	0x13f19fc
 13c1c0c:	e3500001 	cmp	r0, #1
 13c1c10:	1a000004 	bne	0x13c1c28
 13c1c14:	e59d0008 	ldr	r0, [sp, #8]
 13c1c18:	e3500003 	cmp	r0, #3
 13c1c1c:	a3a00002 	movge	r0, #2
 13c1c20:	a58d0008 	strge	r0, [sp, #8]
 13c1c24:	e584032c 	str	r0, [r4, #812]	; 0x32c
 13c1c28:	e59f002c 	ldr	r0, [pc, #44]	; 0x13c1c5c
 13c1c2c:	e1a0200d 	mov	r2, sp
 13c1c30:	e08f1000 	add	r1, pc, r0
 13c1c34:	e1a00005 	mov	r0, r5
 13c1c38:	eb00bf72 	bl	0x13f1a08
 13c1c3c:	e3500001 	cmp	r0, #1
 13c1c40:	089d0003 	ldmeq	sp, {r0, r1}
 13c1c44:	05840330 	streq	r0, [r4, #816]	; 0x330
 13c1c48:	05841334 	streq	r1, [r4, #820]	; 0x334
 13c1c4c:	e28dd010 	add	sp, sp, #16
 13c1c50:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c1c54:	001cef4b 	andseq	lr, ip, fp, asr #30
 13c1c58:	001cef37 	andseq	lr, ip, r7, lsr pc
 13c1c5c:	001cdf89 	andseq	sp, ip, r9, lsl #31
 13c1c60:	e92d4010 	push	{r4, lr}
 13c1c64:	e24dd008 	sub	sp, sp, #8
 13c1c68:	e1a04000 	mov	r4, r0
 13c1c6c:	e59d0010 	ldr	r0, [sp, #16]
 13c1c70:	e58d0000 	str	r0, [sp]
 13c1c74:	e1a00004 	mov	r0, r4
 13c1c78:	eb000357 	bl	0x13c29dc
 13c1c7c:	e5942328 	ldr	r2, [r4, #808]	; 0x328
 13c1c80:	e594332c 	ldr	r3, [r4, #812]	; 0x32c
 13c1c84:	e5941010 	ldr	r1, [r4, #16]
 13c1c88:	e594000c 	ldr	r0, [r4, #12]
