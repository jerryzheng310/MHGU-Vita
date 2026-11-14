
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-342a38.bin:     file format binary


Disassembly of section .data:

00342a38 <.data>:
  342a38:	e92d4800 	push	{fp, lr}
  342a3c:	e1a0b00d 	mov	fp, sp
  342a40:	e24dd008 	sub	sp, sp, #8
  342a44:	e3a02a01 	mov	r2, #4096	; 0x1000
  342a48:	e58d2004 	str	r2, [sp, #4]
  342a4c:	e5900004 	ldr	r0, [r0, #4]
  342a50:	e3500000 	cmp	r0, #0
  342a54:	0a000002 	beq	0x342a64
  342a58:	eb004ce3 	bl	0x355dec
  342a5c:	e1a01000 	mov	r1, r0
  342a60:	ea000000 	b	0x342a68
  342a64:	e3a01000 	mov	r1, #0
  342a68:	e28d0004 	add	r0, sp, #4
  342a6c:	eb0070cc 	bl	0x35eda4
  342a70:	e59d0004 	ldr	r0, [sp, #4]
  342a74:	e1a0d00b 	mov	sp, fp
  342a78:	e8bd8800 	pop	{fp, pc}
