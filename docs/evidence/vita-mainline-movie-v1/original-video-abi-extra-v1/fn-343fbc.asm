
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-343fbc.bin:     file format binary


Disassembly of section .data:

00343fbc <.data>:
  343fbc:	e92d4830 	push	{r4, r5, fp, lr}
  343fc0:	e28db008 	add	fp, sp, #8
  343fc4:	e24dd028 	sub	sp, sp, #40	; 0x28
  343fc8:	e1a05001 	mov	r5, r1
  343fcc:	e1a04000 	mov	r4, r0
  343fd0:	e3a00000 	mov	r0, #0
  343fd4:	e3550000 	cmp	r5, #0
  343fd8:	e50b000c 	str	r0, [fp, #-12]
  343fdc:	e50b0010 	str	r0, [fp, #-16]
  343fe0:	e50b0014 	str	r0, [fp, #-20]	; 0xffffffec
  343fe4:	e58d0018 	str	r0, [sp, #24]
  343fe8:	e58d0014 	str	r0, [sp, #20]
  343fec:	e58d0010 	str	r0, [sp, #16]
  343ff0:	e58d000c 	str	r0, [sp, #12]
  343ff4:	e58d0008 	str	r0, [sp, #8]
  343ff8:	0a000033 	beq	0x3440cc
  343ffc:	e59f00d0 	ldr	r0, [pc, #208]	; 0x3440d4
  344000:	e24b200c 	sub	r2, fp, #12
  344004:	e08f1000 	add	r1, pc, r0
  344008:	e1a00005 	mov	r0, r5
  34400c:	eb006cd8 	bl	0x35f374
  344010:	e3500001 	cmp	r0, #1
  344014:	e24b2010 	sub	r2, fp, #16
  344018:	051b000c 	ldreq	r0, [fp, #-12]
  34401c:	0584003c 	streq	r0, [r4, #60]	; 0x3c
  344020:	e59f00b0 	ldr	r0, [pc, #176]	; 0x3440d8
  344024:	e08f1000 	add	r1, pc, r0
  344028:	e1a00005 	mov	r0, r5
  34402c:	eb006cd0 	bl	0x35f374
  344030:	e3500001 	cmp	r0, #1
  344034:	e24b2014 	sub	r2, fp, #20
  344038:	051b0010 	ldreq	r0, [fp, #-16]
  34403c:	0584001c 	streq	r0, [r4, #28]
  344040:	e59f0094 	ldr	r0, [pc, #148]	; 0x3440dc
  344044:	e08f1000 	add	r1, pc, r0
  344048:	e1a00005 	mov	r0, r5
  34404c:	eb006cc8 	bl	0x35f374
  344050:	e3500001 	cmp	r0, #1
  344054:	e28d2018 	add	r2, sp, #24
  344058:	051b0014 	ldreq	r0, [fp, #-20]	; 0xffffffec
  34405c:	05840020 	streq	r0, [r4, #32]
  344060:	e59f0078 	ldr	r0, [pc, #120]	; 0x3440e0
  344064:	e08f1000 	add	r1, pc, r0
  344068:	e1a00005 	mov	r0, r5
  34406c:	eb006cc0 	bl	0x35f374
  344070:	e3500001 	cmp	r0, #1
  344074:	e28d100c 	add	r1, sp, #12
  344078:	e28d2014 	add	r2, sp, #20
  34407c:	e28d3010 	add	r3, sp, #16
  344080:	059d0018 	ldreq	r0, [sp, #24]
  344084:	05840024 	streq	r0, [r4, #36]	; 0x24
  344088:	e28d0008 	add	r0, sp, #8
  34408c:	e58d1000 	str	r1, [sp]
  344090:	e58d0004 	str	r0, [sp, #4]
  344094:	e59f0048 	ldr	r0, [pc, #72]	; 0x3440e4
  344098:	e08f1000 	add	r1, pc, r0
  34409c:	e1a00005 	mov	r0, r5
  3440a0:	eb006e27 	bl	0x35f944
  3440a4:	e3500001 	cmp	r0, #1
  3440a8:	1a000007 	bne	0x3440cc
  3440ac:	e59d0014 	ldr	r0, [sp, #20]
  3440b0:	e584002c 	str	r0, [r4, #44]	; 0x2c
  3440b4:	e59d0010 	ldr	r0, [sp, #16]
  3440b8:	e5840030 	str	r0, [r4, #48]	; 0x30
  3440bc:	e59d000c 	ldr	r0, [sp, #12]
  3440c0:	e5840034 	str	r0, [r4, #52]	; 0x34
  3440c4:	e59d0008 	ldr	r0, [sp, #8]
  3440c8:	e5840038 	str	r0, [r4, #56]	; 0x38
  3440cc:	e24bd008 	sub	sp, fp, #8
  3440d0:	e8bd8830 	pop	{r4, r5, fp, pc}
  3440d4:	00145413 	andseq	r5, r4, r3, lsl r4
  3440d8:	0012d89c 	mulseq	r2, ip, r8
  3440dc:	0012d882 	andseq	sp, r2, r2, lsl #17
  3440e0:	001474de 			; <UNDEFINED> instruction: 0x001474de
  3440e4:	001416a5 	andseq	r1, r4, r5, lsr #13
