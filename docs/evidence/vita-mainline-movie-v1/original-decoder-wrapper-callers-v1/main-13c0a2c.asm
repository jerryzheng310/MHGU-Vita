
docs/evidence/vita-mainline-movie-v1/original-decoder-wrapper-callers-v1/main-13c0a2c.bin:     file format binary


Disassembly of section .data:

013c09ac <.data>:
 13c09ac:	05840334 	streq	r0, [r4, #820]	; 0x334
 13c09b0:	e28d0010 	add	r0, sp, #16
 13c09b4:	e58d1000 	str	r1, [sp]
 13c09b8:	e58d0004 	str	r0, [sp, #4]
 13c09bc:	e59f004c 	ldr	r0, [pc, #76]	; 0x13c0a10
 13c09c0:	e08f1000 	add	r1, pc, r0
 13c09c4:	e1a00005 	mov	r0, r5
 13c09c8:	eb00c411 	bl	0x13f1a14
 13c09cc:	e3500001 	cmp	r0, #1
 13c09d0:	1a000007 	bne	0x13c09f4
 13c09d4:	e59d001c 	ldr	r0, [sp, #28]
 13c09d8:	e5840348 	str	r0, [r4, #840]	; 0x348
 13c09dc:	e59d0018 	ldr	r0, [sp, #24]
 13c09e0:	e584034c 	str	r0, [r4, #844]	; 0x34c
 13c09e4:	e59d0014 	ldr	r0, [sp, #20]
 13c09e8:	e5840350 	str	r0, [r4, #848]	; 0x350
 13c09ec:	e59d0010 	ldr	r0, [sp, #16]
 13c09f0:	e5840354 	str	r0, [r4, #852]	; 0x354
 13c09f4:	e28dd038 	add	sp, sp, #56	; 0x38
 13c09f8:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c09fc:	001cf2b3 			; <UNDEFINED> instruction: 0x001cf2b3
 13c0a00:	001a7cc9 	andseq	r7, sl, r9, asr #25
 13c0a04:	001cf279 	andseq	pc, ip, r9, ror r2	; <UNPREDICTABLE>
 13c0a08:	001cf258 	andseq	pc, ip, r8, asr r2	; <UNPREDICTABLE>
 13c0a0c:	001cf243 	andseq	pc, ip, r3, asr #4
 13c0a10:	001cf216 	andseq	pc, ip, r6, lsl r2	; <UNPREDICTABLE>
 13c0a14:	e92d4010 	push	{r4, lr}
 13c0a18:	e24dd008 	sub	sp, sp, #8
 13c0a1c:	e1a04000 	mov	r4, r0
 13c0a20:	e59d0010 	ldr	r0, [sp, #16]
 13c0a24:	e58d0000 	str	r0, [sp]
 13c0a28:	e1a00004 	mov	r0, r4
 13c0a2c:	eb0007ea 	bl	0x13c29dc
 13c0a30:	e5942328 	ldr	r2, [r4, #808]	; 0x328
 13c0a34:	e594332c 	ldr	r3, [r4, #812]	; 0x32c
 13c0a38:	e5941010 	ldr	r1, [r4, #16]
 13c0a3c:	e594000c 	ldr	r0, [r4, #12]
