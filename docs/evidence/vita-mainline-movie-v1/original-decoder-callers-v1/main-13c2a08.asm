
docs/evidence/vita-mainline-movie-v1/original-decoder-callers-v1/main-13c2a08.bin:     file format binary


Disassembly of section .data:

013c29b8 <.data>:
 13c29b8:	e5911014 	ldr	r1, [r1, #20]
 13c29bc:	e8bd4010 	pop	{r4, lr}
 13c29c0:	e12fff11 	bx	r1
 13c29c4:	e5900010 	ldr	r0, [r0, #16]
 13c29c8:	e3500000 	cmp	r0, #0
 13c29cc:	012fff1e 	bxeq	lr
 13c29d0:	e5901000 	ldr	r1, [r0]
 13c29d4:	e5911014 	ldr	r1, [r1, #20]
 13c29d8:	e12fff11 	bx	r1
 13c29dc:	e92d48f0 	push	{r4, r5, r6, r7, fp, lr}
 13c29e0:	e24dd008 	sub	sp, sp, #8
 13c29e4:	e1a05000 	mov	r5, r0
 13c29e8:	e3a00008 	mov	r0, #8
 13c29ec:	e1a07003 	mov	r7, r3
 13c29f0:	e1a06002 	mov	r6, r2
 13c29f4:	e1a04001 	mov	r4, r1
 13c29f8:	ebcfb25f 	bl	0x7af37c
 13c29fc:	e59d2020 	ldr	r2, [sp, #32]
 13c2a00:	e1a01007 	mov	r1, r7
 13c2a04:	e3a03001 	mov	r3, #1
 13c2a08:	eb00bc13 	bl	0x13f1a5c
 13c2a0c:	e2851024 	add	r1, r5, #36	; 0x24
 13c2a10:	e2852060 	add	r2, r5, #96	; 0x60
 13c2a14:	e285309c 	add	r3, r5, #156	; 0x9c
 13c2a18:	e28570d8 	add	r7, r5, #216	; 0xd8
