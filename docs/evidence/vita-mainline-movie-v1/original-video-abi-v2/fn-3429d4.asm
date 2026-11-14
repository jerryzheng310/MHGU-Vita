
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-3429d4.bin:     file format binary


Disassembly of section .data:

003429d4 <.data>:
  3429d4:	e92d4830 	push	{r4, r5, fp, lr}
  3429d8:	e28db008 	add	fp, sp, #8
  3429dc:	e24dd018 	sub	sp, sp, #24
  3429e0:	e3a0ca01 	mov	ip, #4096	; 0x1000
  3429e4:	e50bc00c 	str	ip, [fp, #-12]
  3429e8:	e5900004 	ldr	r0, [r0, #4]
  3429ec:	e3500000 	cmp	r0, #0
  3429f0:	0a00000a 	beq	0x342a20
  3429f4:	e59be008 	ldr	lr, [fp, #8]
  3429f8:	e59bc00c 	ldr	ip, [fp, #12]
  3429fc:	e59b4010 	ldr	r4, [fp, #16]
  342a00:	e3a05000 	mov	r5, #0
  342a04:	e58de000 	str	lr, [sp]
  342a08:	e58dc004 	str	ip, [sp, #4]
  342a0c:	e58d4008 	str	r4, [sp, #8]
  342a10:	e58d500c 	str	r5, [sp, #12]
  342a14:	eb004d36 	bl	0x355ef4
  342a18:	e1a01000 	mov	r1, r0
  342a1c:	ea000000 	b	0x342a24
  342a20:	e3a01000 	mov	r1, #0
  342a24:	e24b000c 	sub	r0, fp, #12
  342a28:	eb0070dd 	bl	0x35eda4
  342a2c:	e51b000c 	ldr	r0, [fp, #-12]
  342a30:	e24bd008 	sub	sp, fp, #8
  342a34:	e8bd8830 	pop	{r4, r5, fp, pc}
