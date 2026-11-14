
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-217a18.bin:     file format binary


Disassembly of section .data:

00217a18 <.data>:
  217a18:	e92d4c70 	push	{r4, r5, r6, sl, fp, lr}
  217a1c:	e28db010 	add	fp, sp, #16
  217a20:	e3a0c000 	mov	ip, #0
  217a24:	e3510000 	cmp	r1, #0
  217a28:	e3a0e000 	mov	lr, #0
  217a2c:	0a00000b 	beq	0x217a60
  217a30:	e5d14000 	ldrb	r4, [r1]
  217a34:	e3a0e000 	mov	lr, #0
  217a38:	e3540000 	cmp	r4, #0
  217a3c:	0a000007 	beq	0x217a60
  217a40:	e2811001 	add	r1, r1, #1
  217a44:	e3a0e000 	mov	lr, #0
  217a48:	e3a06065 	mov	r6, #101	; 0x65
  217a4c:	e005069e 	mul	r5, lr, r6
  217a50:	e6e5e074 	uxtab	lr, r5, r4
  217a54:	e4d14001 	ldrb	r4, [r1], #1
  217a58:	e3540000 	cmp	r4, #0
  217a5c:	1afffffa 	bne	0x217a4c
  217a60:	e5904108 	ldr	r4, [r0, #264]	; 0x108
  217a64:	e3540000 	cmp	r4, #0
  217a68:	0a000007 	beq	0x217a8c
  217a6c:	e2801010 	add	r1, r0, #16
  217a70:	e3a0c000 	mov	ip, #0
  217a74:	e791520c 	ldr	r5, [r1, ip, lsl #4]
  217a78:	e155000e 	cmp	r5, lr
  217a7c:	0a000002 	beq	0x217a8c
  217a80:	e28cc001 	add	ip, ip, #1
  217a84:	e15c0004 	cmp	ip, r4
  217a88:	3afffff9 	bcc	0x217a74
  217a8c:	e3a01000 	mov	r1, #0
  217a90:	e15c0004 	cmp	ip, r4
  217a94:	2a00000f 	bcs	0x217ad8
  217a98:	e080020c 	add	r0, r0, ip, lsl #4
  217a9c:	e5906014 	ldr	r6, [r0, #20]
  217aa0:	e3560009 	cmp	r6, #9
  217aa4:	1a00000b 	bne	0x217ad8
  217aa8:	e2800008 	add	r0, r0, #8
  217aac:	e59b6008 	ldr	r6, [fp, #8]
  217ab0:	e59b100c 	ldr	r1, [fp, #12]
  217ab4:	e1d050f0 	ldrsh	r5, [r0]
  217ab8:	e5825000 	str	r5, [r2]
  217abc:	e1d020f2 	ldrsh	r2, [r0, #2]
  217ac0:	e5832000 	str	r2, [r3]
  217ac4:	e1d020f4 	ldrsh	r2, [r0, #4]
  217ac8:	e5862000 	str	r2, [r6]
  217acc:	e1d000f6 	ldrsh	r0, [r0, #6]
  217ad0:	e5810000 	str	r0, [r1]
  217ad4:	e3a01001 	mov	r1, #1
  217ad8:	e1a00001 	mov	r0, r1
  217adc:	e8bd8c70 	pop	{r4, r5, r6, sl, fp, pc}
