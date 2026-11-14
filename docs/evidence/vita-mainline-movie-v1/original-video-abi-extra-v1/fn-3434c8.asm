
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-3434c8.bin:     file format binary


Disassembly of section .data:

003434c8 <.data>:
  3434c8:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
  3434cc:	e28db01c 	add	fp, sp, #28
  3434d0:	e24dd018 	sub	sp, sp, #24
  3434d4:	e3530001 	cmp	r3, #1
  3434d8:	e1a00003 	mov	r0, r3
  3434dc:	a3520001 	cmpge	r2, #1
  3434e0:	e58d000c 	str	r0, [sp, #12]
  3434e4:	ba000059 	blt	0x343650
  3434e8:	e59d000c 	ldr	r0, [sp, #12]
  3434ec:	e59b4008 	ldr	r4, [fp, #8]
  3434f0:	ed9f0a5d 	vldr	s0, [pc, #372]	; 0x34366c
  3434f4:	ed9f1a5d 	vldr	s2, [pc, #372]	; 0x343670
  3434f8:	ed9f2a5d 	vldr	s4, [pc, #372]	; 0x343674
  3434fc:	ed9f3a5d 	vldr	s6, [pc, #372]	; 0x343678
  343500:	e281a001 	add	sl, r1, #1
  343504:	e3a06000 	mov	r6, #0
  343508:	e3a0c0ff 	mov	ip, #255	; 0xff
  34350c:	e3a0e000 	mov	lr, #0
  343510:	e280000f 	add	r0, r0, #15
  343514:	e1a05004 	mov	r5, r4
  343518:	e1a03fc0 	asr	r3, r0, #31
  34351c:	e0800e23 	add	r0, r0, r3, lsr #28
  343520:	e7c3001f 	bfc	r0, #0, #4
  343524:	e58d0008 	str	r0, [sp, #8]
  343528:	e282000f 	add	r0, r2, #15
  34352c:	e1a03fc0 	asr	r3, r0, #31
  343530:	e0803e23 	add	r3, r0, r3, lsr #28
  343534:	e1a00102 	lsl	r0, r2, #2
  343538:	e58d0000 	str	r0, [sp]
  34353c:	e7c3301f 	bfc	r3, #0, #4
  343540:	e58d3004 	str	r3, [sp, #4]
  343544:	e59d0008 	ldr	r0, [sp, #8]
  343548:	e08e1fae 	add	r1, lr, lr, lsr #31
  34354c:	e3a08000 	mov	r8, #0
  343550:	e58d5010 	str	r5, [sp, #16]
  343554:	e58da014 	str	sl, [sp, #20]
  343558:	e08010c1 	add	r1, r0, r1, asr #1
  34355c:	e0010391 	mul	r1, r1, r3
  343560:	e0883fa8 	add	r3, r8, r8, lsr #31
  343564:	e4d57001 	ldrb	r7, [r5], #1
  343568:	e2888001 	add	r8, r8, #1
  34356c:	e7c0301f 	bfc	r3, #0, #1
  343570:	e0813003 	add	r3, r1, r3
  343574:	ee047a10 	vmov	s8, r7
  343578:	e7d49003 	ldrb	r9, [r4, r3]
  34357c:	e3833001 	orr	r3, r3, #1
  343580:	e7d43003 	ldrb	r3, [r4, r3]
  343584:	eeb84a44 	vcvt.f32.u32	s8, s8
  343588:	e2490080 	sub	r0, r9, #128	; 0x80
  34358c:	e2433080 	sub	r3, r3, #128	; 0x80
  343590:	ee060a10 	vmov	s12, r0
  343594:	ee053a10 	vmov	s10, r3
  343598:	e3a030ff 	mov	r3, #255	; 0xff
  34359c:	eeb07a44 	vmov.f32	s14, s8
  3435a0:	eef00a44 	vmov.f32	s1, s8
  3435a4:	eeb85ac5 	vcvt.f32.s32	s10, s10
  3435a8:	eeb86ac6 	vcvt.f32.s32	s12, s12
  3435ac:	ee057a00 	vmla.f32	s14, s10, s0
  3435b0:	ee460a01 	vmla.f32	s1, s12, s2
  3435b4:	ee064a03 	vmla.f32	s8, s12, s6
  3435b8:	ee450a02 	vmla.f32	s1, s10, s4
  3435bc:	eebd7ac7 	vcvt.s32.f32	s14, s14
  3435c0:	e54ac001 	strb	ip, [sl, #-1]
  3435c4:	ee170a10 	vmov	r0, s14
  3435c8:	eebd5ae0 	vcvt.s32.f32	s10, s1
  3435cc:	e35000ff 	cmp	r0, #255	; 0xff
  3435d0:	b1a03000 	movlt	r3, r0
  3435d4:	e3500000 	cmp	r0, #0
  3435d8:	ee150a10 	vmov	r0, s10
  3435dc:	d1a03006 	movle	r3, r6
  3435e0:	e5ca3000 	strb	r3, [sl]
  3435e4:	e3a030ff 	mov	r3, #255	; 0xff
  3435e8:	eebd4ac4 	vcvt.s32.f32	s8, s8
  3435ec:	e35000ff 	cmp	r0, #255	; 0xff
  3435f0:	b1a03000 	movlt	r3, r0
  3435f4:	e3500000 	cmp	r0, #0
  3435f8:	ee140a10 	vmov	r0, s8
  3435fc:	d1a03006 	movle	r3, r6
  343600:	e5ca3001 	strb	r3, [sl, #1]
  343604:	e3a030ff 	mov	r3, #255	; 0xff
  343608:	e35000ff 	cmp	r0, #255	; 0xff
  34360c:	b1a03000 	movlt	r3, r0
  343610:	e3500000 	cmp	r0, #0
  343614:	d1a03006 	movle	r3, r6
  343618:	e1520008 	cmp	r2, r8
  34361c:	e5ca3002 	strb	r3, [sl, #2]
  343620:	e28aa004 	add	sl, sl, #4
  343624:	1affffcd 	bne	0x343560
  343628:	e59d0000 	ldr	r0, [sp]
  34362c:	e59da014 	ldr	sl, [sp, #20]
  343630:	e59d3004 	ldr	r3, [sp, #4]
  343634:	e59d5010 	ldr	r5, [sp, #16]
  343638:	e28ee001 	add	lr, lr, #1
  34363c:	e08aa000 	add	sl, sl, r0
  343640:	e59d000c 	ldr	r0, [sp, #12]
  343644:	e0855003 	add	r5, r5, r3
  343648:	e15e0000 	cmp	lr, r0
  34364c:	1affffbc 	bne	0x343544
  343650:	e59d000c 	ldr	r0, [sp, #12]
  343654:	e59b1014 	ldr	r1, [fp, #20]
  343658:	e0000092 	mul	r0, r2, r0
  34365c:	e1a00100 	lsl	r0, r0, #2
  343660:	e5810000 	str	r0, [r1]
  343664:	e24bd01c 	sub	sp, fp, #28
  343668:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
  34366c:	3fa3e1b2 	svccc	0x00a3e1b2
  343670:	be5bfa25 	vnmlslt.f32	s31, s22, s11
  343674:	bec2dc8a 	cdplt	12, 12, cr13, cr2, cr10, {4}
  343678:	400830da 	ldrdmi	r3, [r8], -sl
