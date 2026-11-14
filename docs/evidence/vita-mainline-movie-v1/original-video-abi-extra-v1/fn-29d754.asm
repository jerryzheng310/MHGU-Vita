
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-29d754.bin:     file format binary


Disassembly of section .data:

0029d754 <.data>:
  29d754:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
  29d758:	e28db01c 	add	fp, sp, #28
  29d75c:	e24dd00c 	sub	sp, sp, #12
  29d760:	e59b4014 	ldr	r4, [fp, #20]
  29d764:	e1a06003 	mov	r6, r3
  29d768:	e1a07002 	mov	r7, r2
  29d76c:	e1a05001 	mov	r5, r1
  29d770:	e1a08000 	mov	r8, r0
  29d774:	e3540000 	cmp	r4, #0
  29d778:	0a000001 	beq	0x29d784
  29d77c:	e1a00004 	mov	r0, r4
  29d780:	eb02dcb3 	bl	0x354a54
  29d784:	e59b900c 	ldr	r9, [fp, #12]
  29d788:	e59ba008 	ldr	sl, [fp, #8]
  29d78c:	e3a00f46 	mov	r0, #280	; 0x118
  29d790:	eb02d8e9 	bl	0x353b3c
  29d794:	e5982008 	ldr	r2, [r8, #8]
  29d798:	e3061549 	movw	r1, #25929	; 0x6549
  29d79c:	e3471175 	movt	r1, #29045	; 0x7175
  29d7a0:	eb02d8e8 	bl	0x353b48
  29d7a4:	e3500000 	cmp	r0, #0
  29d7a8:	e58d0004 	str	r0, [sp, #4]
  29d7ac:	0a000002 	beq	0x29d7bc
  29d7b0:	e28d1004 	add	r1, sp, #4
  29d7b4:	eb02c9fb 	bl	0x34ffa8
  29d7b8:	e59d0004 	ldr	r0, [sp, #4]
  29d7bc:	e59f10f4 	ldr	r1, [pc, #244]	; 0x29d8b8
  29d7c0:	e1a02005 	mov	r2, r5
  29d7c4:	e08f1001 	add	r1, pc, r1
  29d7c8:	eb02dbdb 	bl	0x35473c
  29d7cc:	e59f10e8 	ldr	r1, [pc, #232]	; 0x29d8bc
  29d7d0:	e59d0004 	ldr	r0, [sp, #4]
  29d7d4:	e1a02007 	mov	r2, r7
  29d7d8:	e08f1001 	add	r1, pc, r1
  29d7dc:	eb02dbd6 	bl	0x35473c
  29d7e0:	e59f10d8 	ldr	r1, [pc, #216]	; 0x29d8c0
  29d7e4:	e59d0004 	ldr	r0, [sp, #4]
  29d7e8:	e1a02006 	mov	r2, r6
  29d7ec:	e08f1001 	add	r1, pc, r1
  29d7f0:	eb02dbd1 	bl	0x35473c
  29d7f4:	e59f10c8 	ldr	r1, [pc, #200]	; 0x29d8c4
  29d7f8:	e59d0004 	ldr	r0, [sp, #4]
  29d7fc:	e1a0200a 	mov	r2, sl
  29d800:	e1a03009 	mov	r3, r9
  29d804:	e08f1001 	add	r1, pc, r1
  29d808:	eb02dc82 	bl	0x354a18
  29d80c:	e59f10b4 	ldr	r1, [pc, #180]	; 0x29d8c8
  29d810:	e59d0004 	ldr	r0, [sp, #4]
  29d814:	e59b2010 	ldr	r2, [fp, #16]
  29d818:	e08f1001 	add	r1, pc, r1
  29d81c:	eb02d8ea 	bl	0x353bcc
  29d820:	e59f10a4 	ldr	r1, [pc, #164]	; 0x29d8cc
  29d824:	e59d0004 	ldr	r0, [sp, #4]
  29d828:	e1a02004 	mov	r2, r4
  29d82c:	e08f1001 	add	r1, pc, r1
  29d830:	eb02dda4 	bl	0x354ec8
  29d834:	e3a00000 	mov	r0, #0
  29d838:	e1a0100d 	mov	r1, sp
  29d83c:	e58d0000 	str	r0, [sp]
  29d840:	e59d0004 	ldr	r0, [sp, #4]
  29d844:	eb02defb 	bl	0x355438
  29d848:	e1a04000 	mov	r4, r0
  29d84c:	e3540000 	cmp	r4, #0
  29d850:	e58d4008 	str	r4, [sp, #8]
  29d854:	1a00000a 	bne	0x29d884
  29d858:	e59f1070 	ldr	r1, [pc, #112]	; 0x29d8d0
  29d85c:	e59d0000 	ldr	r0, [sp]
  29d860:	e28d2008 	add	r2, sp, #8
  29d864:	e08f1001 	add	r1, pc, r1
  29d868:	eb02dbc8 	bl	0x354790
  29d86c:	e3500001 	cmp	r0, #1
  29d870:	1a000001 	bne	0x29d87c
  29d874:	e59d4008 	ldr	r4, [sp, #8]
  29d878:	ea000001 	b	0x29d884
  29d87c:	e3a04000 	mov	r4, #0
  29d880:	e58d4008 	str	r4, [sp, #8]
  29d884:	e59d0000 	ldr	r0, [sp]
  29d888:	e3500000 	cmp	r0, #0
  29d88c:	0a000001 	beq	0x29d898
  29d890:	e1a0100d 	mov	r1, sp
  29d894:	eb02c4b6 	bl	0x34eb74
  29d898:	e59d0004 	ldr	r0, [sp, #4]
  29d89c:	e3500000 	cmp	r0, #0
  29d8a0:	0a000001 	beq	0x29d8ac
  29d8a4:	e28d1004 	add	r1, sp, #4
  29d8a8:	eb02c4b1 	bl	0x34eb74
  29d8ac:	e1a00004 	mov	r0, r4
  29d8b0:	e24bd01c 	sub	sp, fp, #28
  29d8b4:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
  29d8b8:	001de1c9 	andseq	lr, sp, r9, asr #3
  29d8bc:	001ef50b 	andseq	pc, lr, fp, lsl #10
  29d8c0:	001eb4c7 	andseq	fp, lr, r7, asr #9
  29d8c4:	001e352d 	andseq	r3, lr, sp, lsr #10
  29d8c8:	001e8683 	andseq	r8, lr, r3, lsl #13
  29d8cc:	001ef39b 	mulseq	lr, fp, r3
  29d8d0:	001e37b9 			; <UNDEFINED> instruction: 0x001e37b9
