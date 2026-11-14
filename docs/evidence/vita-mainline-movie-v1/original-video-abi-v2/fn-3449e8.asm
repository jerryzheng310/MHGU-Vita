
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-3449e8.bin:     file format binary


Disassembly of section .data:

003449e8 <.data>:
  3449e8:	e92d4c70 	push	{r4, r5, r6, sl, fp, lr}
  3449ec:	e28db010 	add	fp, sp, #16
  3449f0:	e1a04002 	mov	r4, r2
  3449f4:	e1a05001 	mov	r5, r1
  3449f8:	e1a06000 	mov	r6, r0
  3449fc:	e3540000 	cmp	r4, #0
  344a00:	0301000b 	movweq	r0, #4107	; 0x100b
  344a04:	03530000 	cmpeq	r3, #0
  344a08:	0a00000a 	beq	0x344a38
  344a0c:	e1a00006 	mov	r0, r6
  344a10:	e1a01005 	mov	r1, r5
  344a14:	e1a02003 	mov	r2, r3
  344a18:	eb006e45 	bl	0x360334
  344a1c:	e3500000 	cmp	r0, #0
  344a20:	18bd8c70 	popne	{r4, r5, r6, sl, fp, pc}
  344a24:	e1a00006 	mov	r0, r6
  344a28:	e1a01005 	mov	r1, r5
  344a2c:	e1a02004 	mov	r2, r4
  344a30:	e8bd4c70 	pop	{r4, r5, r6, sl, fp, lr}
  344a34:	ea006e41 	b	0x360340
  344a38:	e8bd8c70 	pop	{r4, r5, r6, sl, fp, pc}
