
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-34ade0.bin:     file format binary


Disassembly of section .data:

0034ade0 <.data>:
  34ade0:	e92d4830 	push	{r4, r5, fp, lr}
  34ade4:	e28db008 	add	fp, sp, #8
  34ade8:	e24dd010 	sub	sp, sp, #16
  34adec:	e1a04000 	mov	r4, r0
  34adf0:	e3000424 	movw	r0, #1060	; 0x424
  34adf4:	e0845000 	add	r5, r4, r0
  34adf8:	e1a00005 	mov	r0, r5
  34adfc:	eb0019cd 	bl	0x351538
  34ae00:	e300043c 	movw	r0, #1084	; 0x43c
  34ae04:	e5942468 	ldr	r2, [r4, #1128]	; 0x468
  34ae08:	e594346c 	ldr	r3, [r4, #1132]	; 0x46c
  34ae0c:	e5941470 	ldr	r1, [r4, #1136]	; 0x470
  34ae10:	e3a0e000 	mov	lr, #0
  34ae14:	e084c000 	add	ip, r4, r0
  34ae18:	e5940420 	ldr	r0, [r4, #1056]	; 0x420
  34ae1c:	e5904000 	ldr	r4, [r0]
  34ae20:	e5944018 	ldr	r4, [r4, #24]
  34ae24:	e58de000 	str	lr, [sp]
  34ae28:	e58de004 	str	lr, [sp, #4]
  34ae2c:	e58dc008 	str	ip, [sp, #8]
  34ae30:	e12fff34 	blx	r4
  34ae34:	e1a00005 	mov	r0, r5
  34ae38:	e24bd008 	sub	sp, fp, #8
  34ae3c:	e8bd4830 	pop	{r4, r5, fp, lr}
  34ae40:	ea0019bf 	b	0x351544
