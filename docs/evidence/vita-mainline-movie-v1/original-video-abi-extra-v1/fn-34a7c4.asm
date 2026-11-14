
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-34a7c4.bin:     file format binary


Disassembly of section .data:

0034a7c4 <.data>:
  34a7c4:	e92d4df0 	push	{r4, r5, r6, r7, r8, sl, fp, lr}
  34a7c8:	e28db018 	add	fp, sp, #24
  34a7cc:	e24dd008 	sub	sp, sp, #8
  34a7d0:	e1a04000 	mov	r4, r0
  34a7d4:	e3000424 	movw	r0, #1060	; 0x424
  34a7d8:	e1a08003 	mov	r8, r3
  34a7dc:	e1a06002 	mov	r6, r2
  34a7e0:	e1a07001 	mov	r7, r1
  34a7e4:	e0845000 	add	r5, r4, r0
  34a7e8:	e1a00005 	mov	r0, r5
  34a7ec:	eb001b51 	bl	0x351538
  34a7f0:	e594058c 	ldr	r0, [r4, #1420]	; 0x58c
  34a7f4:	e3500000 	cmp	r0, #0
  34a7f8:	0a000005 	beq	0x34a814
  34a7fc:	e59b1008 	ldr	r1, [fp, #8]
  34a800:	e1a02006 	mov	r2, r6
  34a804:	e1a03008 	mov	r3, r8
  34a808:	e58d1000 	str	r1, [sp]
  34a80c:	e1a01007 	mov	r1, r7
  34a810:	eb005856 	bl	0x360970
  34a814:	e1a00005 	mov	r0, r5
  34a818:	e24bd018 	sub	sp, fp, #24
  34a81c:	e8bd4df0 	pop	{r4, r5, r6, r7, r8, sl, fp, lr}
  34a820:	ea001b47 	b	0x351544
