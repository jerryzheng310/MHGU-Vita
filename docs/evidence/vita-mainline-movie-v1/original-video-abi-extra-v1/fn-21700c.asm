
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-21700c.bin:     file format binary


Disassembly of section .data:

0021700c <.data>:
  21700c:	e92d4830 	push	{r4, r5, fp, lr}
  217010:	e28db008 	add	fp, sp, #8
  217014:	e3a0e000 	mov	lr, #0
  217018:	e3510000 	cmp	r1, #0
  21701c:	e3a0c000 	mov	ip, #0
  217020:	0a00000b 	beq	0x217054
  217024:	e5d13000 	ldrb	r3, [r1]
  217028:	e3a0c000 	mov	ip, #0
  21702c:	e3530000 	cmp	r3, #0
  217030:	0a000007 	beq	0x217054
  217034:	e2811001 	add	r1, r1, #1
  217038:	e3a0c000 	mov	ip, #0
  21703c:	e3a05065 	mov	r5, #101	; 0x65
  217040:	e004059c 	mul	r4, ip, r5
  217044:	e6e4c073 	uxtab	ip, r4, r3
  217048:	e4d13001 	ldrb	r3, [r1], #1
  21704c:	e3530000 	cmp	r3, #0
  217050:	1afffffa 	bne	0x217040
  217054:	e5901108 	ldr	r1, [r0, #264]	; 0x108
  217058:	e3510000 	cmp	r1, #0
  21705c:	0a000007 	beq	0x217080
  217060:	e2803010 	add	r3, r0, #16
  217064:	e3a0e000 	mov	lr, #0
  217068:	e793420e 	ldr	r4, [r3, lr, lsl #4]
  21706c:	e154000c 	cmp	r4, ip
  217070:	0a000002 	beq	0x217080
  217074:	e28ee001 	add	lr, lr, #1
  217078:	e15e0001 	cmp	lr, r1
  21707c:	3afffff9 	bcc	0x217068
  217080:	e3a0c000 	mov	ip, #0
  217084:	e15e0001 	cmp	lr, r1
  217088:	2a000006 	bcs	0x2170a8
  21708c:	e080020e 	add	r0, r0, lr, lsl #4
  217090:	e5901014 	ldr	r1, [r0, #20]
  217094:	e3510000 	cmp	r1, #0
  217098:	1a000002 	bne	0x2170a8
  21709c:	e5900008 	ldr	r0, [r0, #8]
  2170a0:	e3a0c001 	mov	ip, #1
  2170a4:	e5820000 	str	r0, [r2]
  2170a8:	e1a0000c 	mov	r0, ip
  2170ac:	e8bd8830 	pop	{r4, r5, fp, pc}
