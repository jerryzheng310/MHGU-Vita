
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-3445b0.bin:     file format binary


Disassembly of section .data:

003445b0 <.data>:
  3445b0:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
  3445b4:	e28db01c 	add	fp, sp, #28
  3445b8:	e24dd024 	sub	sp, sp, #36	; 0x24
  3445bc:	e1a04002 	mov	r4, r2
  3445c0:	e1a05001 	mov	r5, r1
  3445c4:	e1a06000 	mov	r6, r0
  3445c8:	e3540000 	cmp	r4, #0
  3445cc:	0a00000a 	beq	0x3445fc
  3445d0:	e5960090 	ldr	r0, [r6, #144]	; 0x90
  3445d4:	e3500002 	cmp	r0, #2
  3445d8:	05d60028 	ldrbeq	r0, [r6, #40]	; 0x28
  3445dc:	03500000 	cmpeq	r0, #0
  3445e0:	0a000008 	beq	0x344608
  3445e4:	e1a00006 	mov	r0, r6
  3445e8:	e1a01005 	mov	r1, r5
  3445ec:	e1a02004 	mov	r2, r4
  3445f0:	e24bd01c 	sub	sp, fp, #28
  3445f4:	e8bd4ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
  3445f8:	ea006f41 	b	0x360304
  3445fc:	e301000b 	movw	r0, #4107	; 0x100b
  344600:	e24bd01c 	sub	sp, fp, #28
  344604:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
  344608:	e59630a0 	ldr	r3, [r6, #160]	; 0xa0
  34460c:	e59610a4 	ldr	r1, [r6, #164]	; 0xa4
  344610:	e3a00a01 	mov	r0, #4096	; 0x1000
  344614:	e1510003 	cmp	r1, r3
  344618:	0a00004c 	beq	0x344750
  34461c:	e59f2134 	ldr	r2, [pc, #308]	; 0x344758
  344620:	e30a8aab 	movw	r8, #43691	; 0xaaab
  344624:	e3a00a01 	mov	r0, #4096	; 0x1000
  344628:	e3a09000 	mov	r9, #0
  34462c:	e3a0a000 	mov	sl, #0
  344630:	e34a8aaa 	movt	r8, #43690	; 0xaaaa
  344634:	e08f2002 	add	r2, pc, r2
  344638:	e58d2020 	str	r2, [sp, #32]
  34463c:	e59f2118 	ldr	r2, [pc, #280]	; 0x34475c
  344640:	e08f2002 	add	r2, pc, r2
  344644:	e58d201c 	str	r2, [sp, #28]
  344648:	e59f2110 	ldr	r2, [pc, #272]	; 0x344760
  34464c:	e08f2002 	add	r2, pc, r2
  344650:	e58d2018 	str	r2, [sp, #24]
  344654:	e59f2108 	ldr	r2, [pc, #264]	; 0x344764
  344658:	e08f2002 	add	r2, pc, r2
  34465c:	e58d2014 	str	r2, [sp, #20]
  344660:	e59f2100 	ldr	r2, [pc, #256]	; 0x344768
  344664:	e08f2002 	add	r2, pc, r2
  344668:	e58d2010 	str	r2, [sp, #16]
  34466c:	e59f20f8 	ldr	r2, [pc, #248]	; 0x34476c
  344670:	e08f2002 	add	r2, pc, r2
  344674:	e58d200c 	str	r2, [sp, #12]
  344678:	e59f20f0 	ldr	r2, [pc, #240]	; 0x344770
  34467c:	e08f2002 	add	r2, pc, r2
  344680:	e58d2008 	str	r2, [sp, #8]
  344684:	e59f20e8 	ldr	r2, [pc, #232]	; 0x344774
  344688:	e08f2002 	add	r2, pc, r2
  34468c:	e58d2004 	str	r2, [sp, #4]
  344690:	e7932009 	ldr	r2, [r3, r9]
  344694:	e1520005 	cmp	r2, r5
  344698:	1a000025 	bne	0x344734
  34469c:	e0837009 	add	r7, r3, r9
  3446a0:	e59d1020 	ldr	r1, [sp, #32]
  3446a4:	e1a00004 	mov	r0, r4
  3446a8:	e5972004 	ldr	r2, [r7, #4]
  3446ac:	eb006ac4 	bl	0x35f1c4
  3446b0:	e5972008 	ldr	r2, [r7, #8]
  3446b4:	e59d101c 	ldr	r1, [sp, #28]
  3446b8:	e1a00004 	mov	r0, r4
  3446bc:	eb006ac0 	bl	0x35f1c4
  3446c0:	e5972010 	ldr	r2, [r7, #16]
  3446c4:	e59d1018 	ldr	r1, [sp, #24]
  3446c8:	e1a00004 	mov	r0, r4
  3446cc:	eb006abc 	bl	0x35f1c4
  3446d0:	e5972014 	ldr	r2, [r7, #20]
  3446d4:	e59d1014 	ldr	r1, [sp, #20]
  3446d8:	e1a00004 	mov	r0, r4
  3446dc:	eb006ab8 	bl	0x35f1c4
  3446e0:	e597200c 	ldr	r2, [r7, #12]
  3446e4:	e59d1010 	ldr	r1, [sp, #16]
  3446e8:	e1a00004 	mov	r0, r4
  3446ec:	eb006ab4 	bl	0x35f1c4
  3446f0:	e597200c 	ldr	r2, [r7, #12]
  3446f4:	e59d100c 	ldr	r1, [sp, #12]
  3446f8:	e1a00004 	mov	r0, r4
  3446fc:	eb006ab0 	bl	0x35f1c4
  344700:	e59d1008 	ldr	r1, [sp, #8]
  344704:	e1a00004 	mov	r0, r4
  344708:	e3a02000 	mov	r2, #0
  34470c:	eb006aac 	bl	0x35f1c4
  344710:	e5970008 	ldr	r0, [r7, #8]
  344714:	e597100c 	ldr	r1, [r7, #12]
  344718:	e0020091 	mul	r2, r1, r0
  34471c:	e59d1004 	ldr	r1, [sp, #4]
  344720:	e1a00004 	mov	r0, r4
  344724:	eb006aa6 	bl	0x35f1c4
  344728:	e59630a0 	ldr	r3, [r6, #160]	; 0xa0
  34472c:	e59610a4 	ldr	r1, [r6, #164]	; 0xa4
  344730:	e3a00000 	mov	r0, #0
  344734:	e0412003 	sub	r2, r1, r3
  344738:	e28aa001 	add	sl, sl, #1
  34473c:	e2899018 	add	r9, r9, #24
  344740:	e1a021c2 	asr	r2, r2, #3
  344744:	e0020892 	mul	r2, r2, r8
  344748:	e15a0002 	cmp	sl, r2
  34474c:	3affffcf 	bcc	0x344690
  344750:	e24bd01c 	sub	sp, fp, #28
  344754:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
  344758:	0012d28c 	andseq	sp, r2, ip, lsl #5
  34475c:	0012d286 	andseq	sp, r2, r6, lsl #5
  344760:	0014854c 	andseq	r8, r4, ip, asr #10
  344764:	0014852a 	andseq	r8, r4, sl, lsr #10
  344768:	00148659 	andseq	r8, r4, r9, asr r6
  34476c:	001485fb 			; <UNDEFINED> instruction: 0x001485fb
  344770:	00148633 	andseq	r8, r4, r3, lsr r6
  344774:	001485d4 			; <UNDEFINED> instruction: 0x001485d4
