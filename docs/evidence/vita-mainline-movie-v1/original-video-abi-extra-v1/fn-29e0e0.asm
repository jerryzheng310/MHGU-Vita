
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-29e0e0.bin:     file format binary


Disassembly of section .data:

0029e0e0 <.data>:
  29e0e0:	e92d4830 	push	{r4, r5, fp, lr}
  29e0e4:	e28db008 	add	fp, sp, #8
  29e0e8:	e24dd010 	sub	sp, sp, #16
  29e0ec:	e1a04000 	mov	r4, r0
  29e0f0:	e3a00f46 	mov	r0, #280	; 0x118
  29e0f4:	e1a05001 	mov	r5, r1
  29e0f8:	eb02d68f 	bl	0x353b3c
  29e0fc:	e5942008 	ldr	r2, [r4, #8]
  29e100:	e3061c4f 	movw	r1, #27727	; 0x6c4f
  29e104:	e3471265 	movt	r1, #29285	; 0x7265
  29e108:	eb02d68e 	bl	0x353b48
  29e10c:	e3500000 	cmp	r0, #0
  29e110:	e58d0008 	str	r0, [sp, #8]
  29e114:	0a000002 	beq	0x29e124
  29e118:	e28d1008 	add	r1, sp, #8
  29e11c:	eb02c7a1 	bl	0x34ffa8
  29e120:	e59d0008 	ldr	r0, [sp, #8]
  29e124:	e59f10a0 	ldr	r1, [pc, #160]	; 0x29e1cc
  29e128:	e1a02005 	mov	r2, r5
  29e12c:	e08f1001 	add	r1, pc, r1
  29e130:	eb02d981 	bl	0x35473c
  29e134:	e5d40049 	ldrb	r0, [r4, #73]	; 0x49
  29e138:	e28d1004 	add	r1, sp, #4
  29e13c:	e3500000 	cmp	r0, #0
  29e140:	159400d8 	ldrne	r0, [r4, #216]	; 0xd8
  29e144:	12800001 	addne	r0, r0, #1
  29e148:	158400d8 	strne	r0, [r4, #216]	; 0xd8
  29e14c:	e3a00000 	mov	r0, #0
  29e150:	e58d0004 	str	r0, [sp, #4]
  29e154:	e59d0008 	ldr	r0, [sp, #8]
  29e158:	eb02dcb6 	bl	0x355438
  29e15c:	e1a04000 	mov	r4, r0
  29e160:	e3540000 	cmp	r4, #0
  29e164:	e58d400c 	str	r4, [sp, #12]
  29e168:	1a00000a 	bne	0x29e198
  29e16c:	e59f105c 	ldr	r1, [pc, #92]	; 0x29e1d0
  29e170:	e59d0004 	ldr	r0, [sp, #4]
  29e174:	e28d200c 	add	r2, sp, #12
  29e178:	e08f1001 	add	r1, pc, r1
  29e17c:	eb02d983 	bl	0x354790
  29e180:	e3500001 	cmp	r0, #1
  29e184:	1a000001 	bne	0x29e190
  29e188:	e59d400c 	ldr	r4, [sp, #12]
  29e18c:	ea000001 	b	0x29e198
  29e190:	e3a04000 	mov	r4, #0
  29e194:	e58d400c 	str	r4, [sp, #12]
  29e198:	e59d0004 	ldr	r0, [sp, #4]
  29e19c:	e3500000 	cmp	r0, #0
  29e1a0:	0a000001 	beq	0x29e1ac
  29e1a4:	e28d1004 	add	r1, sp, #4
  29e1a8:	eb02c271 	bl	0x34eb74
  29e1ac:	e59d0008 	ldr	r0, [sp, #8]
  29e1b0:	e3500000 	cmp	r0, #0
  29e1b4:	0a000001 	beq	0x29e1c0
  29e1b8:	e28d1008 	add	r1, sp, #8
  29e1bc:	eb02c26c 	bl	0x34eb74
  29e1c0:	e1a00004 	mov	r0, r4
  29e1c4:	e24bd008 	sub	sp, fp, #8
  29e1c8:	e8bd8830 	pop	{r4, r5, fp, pc}
  29e1cc:	001dd861 	andseq	sp, sp, r1, ror #16
  29e1d0:	001e2ea5 	andseq	r2, lr, r5, lsr #29
