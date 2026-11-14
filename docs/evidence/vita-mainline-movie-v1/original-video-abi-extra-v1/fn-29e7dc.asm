
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-29e7dc.bin:     file format binary


Disassembly of section .data:

0029e7dc <.data>:
  29e7dc:	e92d4c10 	push	{r4, sl, fp, lr}
  29e7e0:	e28db008 	add	fp, sp, #8
  29e7e4:	e24dd008 	sub	sp, sp, #8
  29e7e8:	e1a03002 	mov	r3, r2
  29e7ec:	e1a02001 	mov	r2, r1
  29e7f0:	e3a01000 	mov	r1, #0
  29e7f4:	e58d1004 	str	r1, [sp, #4]
  29e7f8:	e28d1004 	add	r1, sp, #4
  29e7fc:	e58d1000 	str	r1, [sp]
  29e800:	e3a01001 	mov	r1, #1
  29e804:	eb02f1f1 	bl	0x35afd0
  29e808:	e1a04000 	mov	r4, r0
  29e80c:	e59d0004 	ldr	r0, [sp, #4]
  29e810:	e3500000 	cmp	r0, #0
  29e814:	0a000001 	beq	0x29e820
  29e818:	e28d1004 	add	r1, sp, #4
  29e81c:	eb02c0d4 	bl	0x34eb74
  29e820:	e1a00004 	mov	r0, r4
  29e824:	e24bd008 	sub	sp, fp, #8
  29e828:	e8bd8c10 	pop	{r4, sl, fp, pc}
