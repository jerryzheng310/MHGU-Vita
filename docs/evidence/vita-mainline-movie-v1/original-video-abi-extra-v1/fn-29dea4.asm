
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-29dea4.bin:     file format binary


Disassembly of section .data:

0029dea4 <.data>:
  29dea4:	e92d4830 	push	{r4, r5, fp, lr}
  29dea8:	e28db008 	add	fp, sp, #8
  29deac:	e24dd010 	sub	sp, sp, #16
  29deb0:	e1a04000 	mov	r4, r0
  29deb4:	e3a00f46 	mov	r0, #280	; 0x118
  29deb8:	e1a05001 	mov	r5, r1
  29debc:	eb02d71e 	bl	0x353b3c
  29dec0:	e5942008 	ldr	r2, [r4, #8]
  29dec4:	e3061c4f 	movw	r1, #27727	; 0x6c4f
  29dec8:	e3471265 	movt	r1, #29285	; 0x7265
  29decc:	eb02d71d 	bl	0x353b48
  29ded0:	e3500000 	cmp	r0, #0
  29ded4:	e58d0008 	str	r0, [sp, #8]
  29ded8:	0a000002 	beq	0x29dee8
  29dedc:	e28d1008 	add	r1, sp, #8
  29dee0:	eb02c830 	bl	0x34ffa8
  29dee4:	e59d0008 	ldr	r0, [sp, #8]
  29dee8:	e59f10b4 	ldr	r1, [pc, #180]	; 0x29dfa4
  29deec:	e1a02005 	mov	r2, r5
  29def0:	e08f1001 	add	r1, pc, r1
  29def4:	eb02da10 	bl	0x35473c
  29def8:	e59f10a8 	ldr	r1, [pc, #168]	; 0x29dfa8
  29defc:	e59d0008 	ldr	r0, [sp, #8]
  29df00:	e3a02001 	mov	r2, #1
  29df04:	e08f1001 	add	r1, pc, r1
  29df08:	eb02d72f 	bl	0x353bcc
  29df0c:	e5d40049 	ldrb	r0, [r4, #73]	; 0x49
  29df10:	e28d1004 	add	r1, sp, #4
  29df14:	e3500000 	cmp	r0, #0
  29df18:	159400d4 	ldrne	r0, [r4, #212]	; 0xd4
  29df1c:	12800001 	addne	r0, r0, #1
  29df20:	158400d4 	strne	r0, [r4, #212]	; 0xd4
  29df24:	e3a00000 	mov	r0, #0
  29df28:	e58d0004 	str	r0, [sp, #4]
  29df2c:	e59d0008 	ldr	r0, [sp, #8]
  29df30:	eb02dd40 	bl	0x355438
  29df34:	e1a04000 	mov	r4, r0
  29df38:	e3540000 	cmp	r4, #0
  29df3c:	e58d400c 	str	r4, [sp, #12]
  29df40:	1a00000a 	bne	0x29df70
  29df44:	e59f1060 	ldr	r1, [pc, #96]	; 0x29dfac
  29df48:	e59d0004 	ldr	r0, [sp, #4]
  29df4c:	e28d200c 	add	r2, sp, #12
  29df50:	e08f1001 	add	r1, pc, r1
  29df54:	eb02da0d 	bl	0x354790
  29df58:	e3500001 	cmp	r0, #1
  29df5c:	1a000001 	bne	0x29df68
  29df60:	e59d400c 	ldr	r4, [sp, #12]
  29df64:	ea000001 	b	0x29df70
  29df68:	e3a04000 	mov	r4, #0
  29df6c:	e58d400c 	str	r4, [sp, #12]
  29df70:	e59d0004 	ldr	r0, [sp, #4]
  29df74:	e3500000 	cmp	r0, #0
  29df78:	0a000001 	beq	0x29df84
  29df7c:	e28d1004 	add	r1, sp, #4
  29df80:	eb02c2fb 	bl	0x34eb74
  29df84:	e59d0008 	ldr	r0, [sp, #8]
  29df88:	e3500000 	cmp	r0, #0
  29df8c:	0a000001 	beq	0x29df98
  29df90:	e28d1008 	add	r1, sp, #8
  29df94:	eb02c2f6 	bl	0x34eb74
  29df98:	e1a00004 	mov	r0, r4
  29df9c:	e24bd008 	sub	sp, fp, #8
  29dfa0:	e8bd8830 	pop	{r4, r5, fp, pc}
  29dfa4:	001dda9d 	mulseq	sp, sp, sl
  29dfa8:	001ea381 	andseq	sl, lr, r1, lsl #7
  29dfac:	001e30cd 	andseq	r3, lr, sp, asr #1
