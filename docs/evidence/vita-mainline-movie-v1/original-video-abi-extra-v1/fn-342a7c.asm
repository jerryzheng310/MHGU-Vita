
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-342a7c.bin:     file format binary


Disassembly of section .data:

00342a7c <.data>:
  342a7c:	e92d4c10 	push	{r4, sl, fp, lr}
  342a80:	e28db008 	add	fp, sp, #8
  342a84:	e24dd008 	sub	sp, sp, #8
  342a88:	e1a04001 	mov	r4, r1
  342a8c:	e3540000 	cmp	r4, #0
  342a90:	0a000017 	beq	0x342af4
  342a94:	e3a01a01 	mov	r1, #4096	; 0x1000
  342a98:	e58d1004 	str	r1, [sp, #4]
  342a9c:	e3a01000 	mov	r1, #0
  342aa0:	e58d1000 	str	r1, [sp]
  342aa4:	e5900004 	ldr	r0, [r0, #4]
  342aa8:	e3500000 	cmp	r0, #0
  342aac:	0a000008 	beq	0x342ad4
  342ab0:	e1a0100d 	mov	r1, sp
  342ab4:	eb004cb4 	bl	0x355d8c
  342ab8:	e1a01000 	mov	r1, r0
  342abc:	e3510000 	cmp	r1, #0
  342ac0:	1a000003 	bne	0x342ad4
  342ac4:	e1a0000d 	mov	r0, sp
  342ac8:	e1a01004 	mov	r1, r4
  342acc:	eb0070c6 	bl	0x35edec
  342ad0:	e3a01000 	mov	r1, #0
  342ad4:	e28d0004 	add	r0, sp, #4
  342ad8:	eb0070b1 	bl	0x35eda4
  342adc:	e89d0011 	ldm	sp, {r0, r4}
  342ae0:	e3500000 	cmp	r0, #0
  342ae4:	0a000003 	beq	0x342af8
  342ae8:	e1a0100d 	mov	r1, sp
  342aec:	eb003020 	bl	0x34eb74
  342af0:	ea000000 	b	0x342af8
  342af4:	e301400b 	movw	r4, #4107	; 0x100b
  342af8:	e1a00004 	mov	r0, r4
  342afc:	e24bd008 	sub	sp, fp, #8
  342b00:	e8bd8c10 	pop	{r4, sl, fp, pc}
