
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-34331c.bin:     file format binary


Disassembly of section .data:

0034331c <.data>:
  34331c:	e92d4c70 	push	{r4, r5, r6, sl, fp, lr}
  343320:	e28db010 	add	fp, sp, #16
  343324:	e24dd010 	sub	sp, sp, #16
  343328:	e1a04001 	mov	r4, r1
  34332c:	e1a05000 	mov	r5, r0
  343330:	e301000b 	movw	r0, #4107	; 0x100b
  343334:	e3540000 	cmp	r4, #0
  343338:	13520000 	cmpne	r2, #0
  34333c:	0a00005e 	beq	0x3434bc
  343340:	e5951090 	ldr	r1, [r5, #144]	; 0x90
  343344:	e3010006 	movw	r0, #4102	; 0x1006
  343348:	e3510001 	cmp	r1, #1
  34334c:	1a00005a 	bne	0x3434bc
  343350:	e3a00001 	mov	r0, #1
  343354:	e5820000 	str	r0, [r2]
  343358:	e28d0004 	add	r0, sp, #4
  34335c:	eb006f3b 	bl	0x35f050
  343360:	e3a00002 	mov	r0, #2
  343364:	e3a01000 	mov	r1, #0
  343368:	e58d0000 	str	r0, [sp]
  34336c:	e3a00a01 	mov	r0, #4096	; 0x1000
  343370:	e58d1008 	str	r1, [sp, #8]
  343374:	e58d000c 	str	r0, [sp, #12]
  343378:	e5950004 	ldr	r0, [r5, #4]
  34337c:	e3500000 	cmp	r0, #0
  343380:	0a000008 	beq	0x3433a8
  343384:	e28d1008 	add	r1, sp, #8
  343388:	eb004a7f 	bl	0x355d8c
  34338c:	e1a01000 	mov	r1, r0
  343390:	e3510000 	cmp	r1, #0
  343394:	1a000003 	bne	0x3433a8
  343398:	e28d0008 	add	r0, sp, #8
  34339c:	e28d1004 	add	r1, sp, #4
  3433a0:	eb006e91 	bl	0x35edec
  3433a4:	e3a01000 	mov	r1, #0
  3433a8:	e28d000c 	add	r0, sp, #12
  3433ac:	eb006e7c 	bl	0x35eda4
  3433b0:	e59d0008 	ldr	r0, [sp, #8]
  3433b4:	e59d600c 	ldr	r6, [sp, #12]
  3433b8:	e3500000 	cmp	r0, #0
  3433bc:	0a000001 	beq	0x3433c8
  3433c0:	e28d1008 	add	r1, sp, #8
  3433c4:	eb002dea 	bl	0x34eb74
  3433c8:	e3560000 	cmp	r6, #0
  3433cc:	1a000004 	bne	0x3433e4
  3433d0:	e59f00ec 	ldr	r0, [pc, #236]	; 0x3434c4
  3433d4:	e1a0200d 	mov	r2, sp
  3433d8:	e08f1000 	add	r1, pc, r0
  3433dc:	e28d0004 	add	r0, sp, #4
  3433e0:	eb006fe3 	bl	0x35f374
  3433e4:	e5951088 	ldr	r1, [r5, #136]	; 0x88
  3433e8:	e3510004 	cmp	r1, #4
  3433ec:	0a000008 	beq	0x343414
  3433f0:	e3090000 	movw	r0, #36864	; 0x9000
  3433f4:	e3510002 	cmp	r1, #2
  3433f8:	e340007e 	movt	r0, #126	; 0x7e
  3433fc:	0a000012 	beq	0x34344c
  343400:	e3510001 	cmp	r1, #1
  343404:	1a000018 	bne	0x34346c
  343408:	e59d0000 	ldr	r0, [sp]
  34340c:	e1a00600 	lsl	r0, r0, #12
  343410:	ea000025 	b	0x3434ac
  343414:	e595001c 	ldr	r0, [r5, #28]
  343418:	e5951020 	ldr	r1, [r5, #32]
  34341c:	e3500000 	cmp	r0, #0
  343420:	0a000017 	beq	0x343484
  343424:	e3510000 	cmp	r1, #0
  343428:	0a000018 	beq	0x343490
  34342c:	e0020091 	mul	r2, r1, r0
  343430:	e0811fa1 	add	r1, r1, r1, lsr #31
  343434:	e0800fa0 	add	r0, r0, r0, lsr #31
  343438:	e1a010a1 	lsr	r1, r1, #1
  34343c:	e1a000a0 	lsr	r0, r0, #1
  343440:	e0000190 	mul	r0, r0, r1
  343444:	e0820080 	add	r0, r2, r0, lsl #1
  343448:	ea000017 	b	0x3434ac
  34344c:	e595101c 	ldr	r1, [r5, #28]
  343450:	e3510000 	cmp	r1, #0
  343454:	0a000014 	beq	0x3434ac
  343458:	e5952020 	ldr	r2, [r5, #32]
  34345c:	e3520000 	cmp	r2, #0
  343460:	10000291 	mulne	r0, r1, r2
  343464:	11a00100 	lslne	r0, r0, #2
  343468:	ea00000f 	b	0x3434ac
  34346c:	e595108c 	ldr	r1, [r5, #140]	; 0x8c
  343470:	e2411001 	sub	r1, r1, #1
  343474:	e3510002 	cmp	r1, #2
  343478:	95840000 	strls	r0, [r4]
  34347c:	e3a00a02 	mov	r0, #8192	; 0x2000
  343480:	ea000009 	b	0x3434ac
  343484:	e0811fa1 	add	r1, r1, r1, lsr #31
  343488:	e1a010c1 	asr	r1, r1, #1
  34348c:	ea000000 	b	0x343494
  343490:	e3a01000 	mov	r1, #0
  343494:	e0800fa0 	add	r0, r0, r0, lsr #31
  343498:	e1a000a0 	lsr	r0, r0, #1
  34349c:	e0000190 	mul	r0, r0, r1
  3434a0:	e30a1400 	movw	r1, #41984	; 0xa400
  3434a4:	e340101f 	movt	r1, #31
  3434a8:	e0810080 	add	r0, r1, r0, lsl #1
  3434ac:	e5840000 	str	r0, [r4]
  3434b0:	e28d0004 	add	r0, sp, #4
  3434b4:	eb006eeb 	bl	0x35f068
  3434b8:	e3a00000 	mov	r0, #0
  3434bc:	e24bd010 	sub	sp, fp, #16
  3434c0:	e8bd8c70 	pop	{r4, r5, r6, sl, fp, pc}
  3434c4:	00142076 	andseq	r2, r4, r6, ror r0
