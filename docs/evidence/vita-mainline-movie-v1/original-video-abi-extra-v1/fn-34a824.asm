
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-34a824.bin:     file format binary


Disassembly of section .data:

0034a824 <.data>:
  34a824:	e92d4df0 	push	{r4, r5, r6, r7, r8, sl, fp, lr}
  34a828:	e28db018 	add	fp, sp, #24
  34a82c:	e1a06001 	mov	r6, r1
  34a830:	e1a07003 	mov	r7, r3
  34a834:	e1a04002 	mov	r4, r2
  34a838:	e1a05000 	mov	r5, r0
  34a83c:	e3560000 	cmp	r6, #0
  34a840:	0a00001e 	beq	0x34a8c0
  34a844:	e3540000 	cmp	r4, #0
  34a848:	13570000 	cmpne	r7, #0
  34a84c:	0a00001b 	beq	0x34a8c0
  34a850:	e3a00000 	mov	r0, #0
  34a854:	e5860000 	str	r0, [r6]
  34a858:	e5840000 	str	r0, [r4]
  34a85c:	e5870000 	str	r0, [r7]
  34a860:	e3000424 	movw	r0, #1060	; 0x424
  34a864:	e0858000 	add	r8, r5, r0
  34a868:	e1a00008 	mov	r0, r8
  34a86c:	eb001b31 	bl	0x351538
  34a870:	e5d50588 	ldrb	r0, [r5, #1416]	; 0x588
  34a874:	e3500000 	cmp	r0, #0
  34a878:	0a000011 	beq	0x34a8c4
  34a87c:	e595059c 	ldr	r0, [r5, #1436]	; 0x59c
  34a880:	e3001111 	movw	r1, #273	; 0x111
  34a884:	e1500001 	cmp	r0, r1
  34a888:	13500001 	cmpne	r0, #1
  34a88c:	1a000015 	bne	0x34a8e8
  34a890:	e5950470 	ldr	r0, [r5, #1136]	; 0x470
  34a894:	e3500000 	cmp	r0, #0
  34a898:	ba00000b 	blt	0x34a8cc
  34a89c:	e0850100 	add	r0, r5, r0, lsl #2
  34a8a0:	e5900480 	ldr	r0, [r0, #1152]	; 0x480
  34a8a4:	e3500000 	cmp	r0, #0
  34a8a8:	0a000007 	beq	0x34a8cc
  34a8ac:	eb003cc3 	bl	0x359bc0
  34a8b0:	e590003c 	ldr	r0, [r0, #60]	; 0x3c
  34a8b4:	eb005830 	bl	0x36097c
  34a8b8:	e1a00100 	lsl	r0, r0, #2
  34a8bc:	ea000008 	b	0x34a8e4
  34a8c0:	e8bd8df0 	pop	{r4, r5, r6, r7, r8, sl, fp, pc}
  34a8c4:	e59505b4 	ldr	r0, [r5, #1460]	; 0x5b4
  34a8c8:	ea000005 	b	0x34a8e4
  34a8cc:	e5950594 	ldr	r0, [r5, #1428]	; 0x594
  34a8d0:	e3a010ff 	mov	r1, #255	; 0xff
  34a8d4:	e0810100 	add	r0, r1, r0, lsl #2
  34a8d8:	e1a01fc0 	asr	r1, r0, #31
  34a8dc:	e0800c21 	add	r0, r0, r1, lsr #24
  34a8e0:	e7c7001f 	bfc	r0, #0, #8
  34a8e4:	e5870000 	str	r0, [r7]
  34a8e8:	e5950470 	ldr	r0, [r5, #1136]	; 0x470
  34a8ec:	e3500000 	cmp	r0, #0
  34a8f0:	ba00000a 	blt	0x34a920
  34a8f4:	e0850100 	add	r0, r5, r0, lsl #2
  34a8f8:	e5900480 	ldr	r0, [r0, #1152]	; 0x480
  34a8fc:	e3500000 	cmp	r0, #0
  34a900:	0a000006 	beq	0x34a920
  34a904:	e5900028 	ldr	r0, [r0, #40]	; 0x28
  34a908:	e5860000 	str	r0, [r6]
  34a90c:	e5950470 	ldr	r0, [r5, #1136]	; 0x470
  34a910:	e0850100 	add	r0, r5, r0, lsl #2
  34a914:	e5900480 	ldr	r0, [r0, #1152]	; 0x480
  34a918:	e280002c 	add	r0, r0, #44	; 0x2c
  34a91c:	ea000003 	b	0x34a930
  34a920:	e5950594 	ldr	r0, [r5, #1428]	; 0x594
  34a924:	e5860000 	str	r0, [r6]
  34a928:	e3000598 	movw	r0, #1432	; 0x598
  34a92c:	e0850000 	add	r0, r5, r0
  34a930:	e5900000 	ldr	r0, [r0]
  34a934:	e5840000 	str	r0, [r4]
  34a938:	e1a00008 	mov	r0, r8
  34a93c:	e8bd4df0 	pop	{r4, r5, r6, r7, r8, sl, fp, lr}
  34a940:	ea001aff 	b	0x351544
