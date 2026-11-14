
docs/evidence/vita-mainline-movie-v1/original-decoder-factory-v2/main-13c0190-13c03b0.bin:     file format binary


Disassembly of section .data:

013c0190 <.data>:
 13c0190:	e2840078 	add	r0, r4, #120	; 0x78
 13c0194:	e58d000c 	str	r0, [sp, #12]
 13c0198:	eb000892 	bl	0x13c23e8
 13c019c:	e28d0038 	add	r0, sp, #56	; 0x38
 13c01a0:	eb00c606 	bl	0x13f19c0
 13c01a4:	e5940004 	ldr	r0, [r4, #4]
 13c01a8:	e3500000 	cmp	r0, #0
 13c01ac:	0a000079 	beq	0x13c0398
 13c01b0:	e59f0200 	ldr	r0, [pc, #512]	; 0x13c03b8
 13c01b4:	e3a06000 	mov	r6, #0
 13c01b8:	e28d7038 	add	r7, sp, #56	; 0x38
 13c01bc:	e28d5034 	add	r5, sp, #52	; 0x34
 13c01c0:	e3a09000 	mov	r9, #0
 13c01c4:	e58d402c 	str	r4, [sp, #44]	; 0x2c
 13c01c8:	e58db028 	str	fp, [sp, #40]	; 0x28
 13c01cc:	e08f8000 	add	r8, pc, r0
 13c01d0:	e59f01e4 	ldr	r0, [pc, #484]	; 0x13c03bc
 13c01d4:	e08f0000 	add	r0, pc, r0
 13c01d8:	e58d0030 	str	r0, [sp, #48]	; 0x30
 13c01dc:	e59f01ec 	ldr	r0, [pc, #492]	; 0x13c03d0
 13c01e0:	e08f0000 	add	r0, pc, r0
 13c01e4:	e58d0024 	str	r0, [sp, #36]	; 0x24
 13c01e8:	e59f01e4 	ldr	r0, [pc, #484]	; 0x13c03d4
 13c01ec:	e08f0000 	add	r0, pc, r0
 13c01f0:	e58d0020 	str	r0, [sp, #32]
 13c01f4:	e59f01dc 	ldr	r0, [pc, #476]	; 0x13c03d8
 13c01f8:	e08f0000 	add	r0, pc, r0
 13c01fc:	e58d0018 	str	r0, [sp, #24]
 13c0200:	e59f01b8 	ldr	r0, [pc, #440]	; 0x13c03c0
 13c0204:	e08f0000 	add	r0, pc, r0
 13c0208:	e58d001c 	str	r0, [sp, #28]
 13c020c:	e59f01b0 	ldr	r0, [pc, #432]	; 0x13c03c4
 13c0210:	e08f0000 	add	r0, pc, r0
 13c0214:	e58d0010 	str	r0, [sp, #16]
 13c0218:	e59f01a8 	ldr	r0, [pc, #424]	; 0x13c03c8
 13c021c:	e08f0000 	add	r0, pc, r0
 13c0220:	e58d0008 	str	r0, [sp, #8]
 13c0224:	e59f01a0 	ldr	r0, [pc, #416]	; 0x13c03cc
 13c0228:	e08f0000 	add	r0, pc, r0
 13c022c:	e58d0004 	str	r0, [sp, #4]
 13c0230:	e5940008 	ldr	r0, [r4, #8]
 13c0234:	e1a02007 	mov	r2, r7
 13c0238:	e5901000 	ldr	r1, [r0]
 13c023c:	e5913014 	ldr	r3, [r1, #20]
 13c0240:	e1a01009 	mov	r1, r9
 13c0244:	e12fff33 	blx	r3
 13c0248:	e1a00007 	mov	r0, r7
 13c024c:	e1a01008 	mov	r1, r8
 13c0250:	e1a02005 	mov	r2, r5
 13c0254:	e58d6034 	str	r6, [sp, #52]	; 0x34
 13c0258:	eb00c5db 	bl	0x13f19cc
 13c025c:	e3500001 	cmp	r0, #1
 13c0260:	1a00001b 	bne	0x13c02d4
 13c0264:	e59da034 	ldr	sl, [sp, #52]	; 0x34
 13c0268:	e59d0030 	ldr	r0, [sp, #48]	; 0x30
 13c026c:	e1a0100a 	mov	r1, sl
 13c0270:	eb00bf4b 	bl	0x13effa4
 13c0274:	e3500000 	cmp	r0, #0
 13c0278:	0a000018 	beq	0x13c02e0
 13c027c:	e59d001c 	ldr	r0, [sp, #28]
 13c0280:	e1a0100a 	mov	r1, sl
 13c0284:	eb00bf46 	bl	0x13effa4
 13c0288:	e3500000 	cmp	r0, #0
 13c028c:	0a000015 	beq	0x13c02e8
 13c0290:	e59d0010 	ldr	r0, [sp, #16]
 13c0294:	e1a0100a 	mov	r1, sl
 13c0298:	eb00bf41 	bl	0x13effa4
 13c029c:	e3500000 	cmp	r0, #0
 13c02a0:	0a000012 	beq	0x13c02f0
 13c02a4:	e59d0008 	ldr	r0, [sp, #8]
 13c02a8:	e1a0100a 	mov	r1, sl
 13c02ac:	eb00bf3c 	bl	0x13effa4
 13c02b0:	e3500000 	cmp	r0, #0
 13c02b4:	0a00000f 	beq	0x13c02f8
 13c02b8:	e59d0004 	ldr	r0, [sp, #4]
 13c02bc:	e1a0100a 	mov	r1, sl
 13c02c0:	eb00bf37 	bl	0x13effa4
 13c02c4:	e3a06004 	mov	r6, #4
 13c02c8:	e3500000 	cmp	r0, #0
 13c02cc:	0a00000a 	beq	0x13c02fc
 13c02d0:	ea000036 	b	0x13c03b0
 13c02d4:	e1a00007 	mov	r0, r7
 13c02d8:	eb00c5be 	bl	0x13f19d8
 13c02dc:	ea000029 	b	0x13c0388
 13c02e0:	e3a06000 	mov	r6, #0
 13c02e4:	ea000004 	b	0x13c02fc
 13c02e8:	e3a06001 	mov	r6, #1
 13c02ec:	ea000002 	b	0x13c02fc
 13c02f0:	e3a06002 	mov	r6, #2
 13c02f4:	ea000000 	b	0x13c02fc
 13c02f8:	e3a06003 	mov	r6, #3
 13c02fc:	e59d0024 	ldr	r0, [sp, #36]	; 0x24
 13c0300:	e1a0100a 	mov	r1, sl
 13c0304:	e3a02006 	mov	r2, #6
 13c0308:	eb00c03c 	bl	0x13f0400
 13c030c:	e59d1020 	ldr	r1, [sp, #32]
 13c0310:	e3500000 	cmp	r0, #0
 13c0314:	e0811186 	add	r1, r1, r6, lsl #3
 13c0318:	e591b004 	ldr	fp, [r1, #4]
 13c031c:	0a00000d 	beq	0x13c0358
 13c0320:	e59d0018 	ldr	r0, [sp, #24]
 13c0324:	e1a0100a 	mov	r1, sl
 13c0328:	e3a02006 	mov	r2, #6
 13c032c:	eb00c033 	bl	0x13f0400
 13c0330:	e3500000 	cmp	r0, #0
 13c0334:	1a00000e 	bne	0x13c0374
 13c0338:	e3a00001 	mov	r0, #1
 13c033c:	e1a01009 	mov	r1, r9
 13c0340:	e1a02007 	mov	r2, r7
 13c0344:	e1a0300b 	mov	r3, fp
 13c0348:	e58d0000 	str	r0, [sp]
 13c034c:	e59d000c 	ldr	r0, [sp, #12]
 13c0350:	eb000642 	bl	0x13c1c60
 13c0354:	ea000006 	b	0x13c0374
 13c0358:	e3a00004 	mov	r0, #4
 13c035c:	e1a01009 	mov	r1, r9
 13c0360:	e1a02007 	mov	r2, r7
 13c0364:	e1a0300b 	mov	r3, fp
 13c0368:	e58d0000 	str	r0, [sp]
 13c036c:	e59d0014 	ldr	r0, [sp, #20]
 13c0370:	eb0001a7 	bl	0x13c0a14
 13c0374:	e1a00007 	mov	r0, r7
 13c0378:	eb00c596 	bl	0x13f19d8
 13c037c:	e59db028 	ldr	fp, [sp, #40]	; 0x28
 13c0380:	e59d402c 	ldr	r4, [sp, #44]	; 0x2c
 13c0384:	e3a06000 	mov	r6, #0
 13c0388:	e59b0000 	ldr	r0, [fp]
 13c038c:	e2899001 	add	r9, r9, #1
 13c0390:	e1590000 	cmp	r9, r0
 13c0394:	3affffa5 	bcc	0x13c0230
 13c0398:	e3a06001 	mov	r6, #1
 13c039c:	e28d0038 	add	r0, sp, #56	; 0x38
 13c03a0:	eb00c58f 	bl	0x13f19e4
 13c03a4:	e1a00006 	mov	r0, r6
 13c03a8:	e28dd03c 	add	sp, sp, #60	; 0x3c
 13c03ac:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
