
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-3420f4.bin:     file format binary


Disassembly of section .data:

003420f4 <.data>:
  3420f4:	e92d48f0 	push	{r4, r5, r6, r7, fp, lr}
  3420f8:	e28db010 	add	fp, sp, #16
  3420fc:	e24dd020 	sub	sp, sp, #32
  342100:	e1a04000 	mov	r4, r0
  342104:	e1a05001 	mov	r5, r1
  342108:	e59f144c 	ldr	r1, [pc, #1100]	; 0x34255c
  34210c:	e59400b0 	ldr	r0, [r4, #176]	; 0xb0
  342110:	e08f1001 	add	r1, pc, r1
  342114:	eb007871 	bl	0x3602e0
  342118:	e3550000 	cmp	r5, #0
  34211c:	0a00003a 	beq	0x34220c
  342120:	e3a00a01 	mov	r0, #4096	; 0x1000
  342124:	e3a06901 	mov	r6, #16384	; 0x4000
  342128:	e50b0014 	str	r0, [fp, #-20]	; 0xffffffec
  34212c:	e594008c 	ldr	r0, [r4, #140]	; 0x8c
  342130:	e2400001 	sub	r0, r0, #1
  342134:	e3500004 	cmp	r0, #4
  342138:	8a000034 	bhi	0x342210
  34213c:	e1a01005 	mov	r1, r5
  342140:	eb00786c 	bl	0x3602f8
  342144:	e1a06000 	mov	r6, r0
  342148:	e3560000 	cmp	r6, #0
  34214c:	e50b6014 	str	r6, [fp, #-20]	; 0xffffffec
  342150:	1a00002e 	bne	0x342210
  342154:	e5d4002b 	ldrb	r0, [r4, #43]	; 0x2b
  342158:	e3500000 	cmp	r0, #0
  34215c:	0a00002e 	beq	0x34221c
  342160:	e3a00f46 	mov	r0, #280	; 0x118
  342164:	eb004674 	bl	0x353b3c
  342168:	e3a01000 	mov	r1, #0
  34216c:	e3a02000 	mov	r2, #0
  342170:	eb004674 	bl	0x353b48
  342174:	e3016002 	movw	r6, #4098	; 0x1002
  342178:	e3500000 	cmp	r0, #0
  34217c:	e58d0018 	str	r0, [sp, #24]
  342180:	0a000022 	beq	0x342210
  342184:	e28d1018 	add	r1, sp, #24
  342188:	eb003786 	bl	0x34ffa8
  34218c:	e59d0018 	ldr	r0, [sp, #24]
  342190:	e3500000 	cmp	r0, #0
  342194:	0a00001d 	beq	0x342210
  342198:	e28d1018 	add	r1, sp, #24
  34219c:	e1a00005 	mov	r0, r5
  3421a0:	eb007470 	bl	0x35f368
  3421a4:	e5d40028 	ldrb	r0, [r4, #40]	; 0x28
  3421a8:	e3500000 	cmp	r0, #0
  3421ac:	0a00001c 	beq	0x342224
  3421b0:	e5940004 	ldr	r0, [r4, #4]
  3421b4:	e3a01000 	mov	r1, #0
  3421b8:	e28d2014 	add	r2, sp, #20
  3421bc:	e28d3010 	add	r3, sp, #16
  3421c0:	e58d1014 	str	r1, [sp, #20]
  3421c4:	e58d1010 	str	r1, [sp, #16]
  3421c8:	e58d1000 	str	r1, [sp]
  3421cc:	e28d1018 	add	r1, sp, #24
  3421d0:	eb004f14 	bl	0x355e28
  3421d4:	e1a05000 	mov	r5, r0
  3421d8:	e59d0010 	ldr	r0, [sp, #16]
  3421dc:	e3500000 	cmp	r0, #0
  3421e0:	0a000004 	beq	0x3421f8
  3421e4:	e5901000 	ldr	r1, [r0]
  3421e8:	e511100c 	ldr	r1, [r1, #-12]
  3421ec:	e0800001 	add	r0, r0, r1
  3421f0:	e28d1010 	add	r1, sp, #16
  3421f4:	eb00325e 	bl	0x34eb74
  3421f8:	e59d0014 	ldr	r0, [sp, #20]
  3421fc:	e3500000 	cmp	r0, #0
  342200:	0a0000c5 	beq	0x34251c
  342204:	e28d1014 	add	r1, sp, #20
  342208:	ea0000c2 	b	0x342518
  34220c:	e301600b 	movw	r6, #4107	; 0x100b
  342210:	e1a00006 	mov	r0, r6
  342214:	e24bd010 	sub	sp, fp, #16
  342218:	e8bd88f0 	pop	{r4, r5, r6, r7, fp, pc}
  34221c:	e301600c 	movw	r6, #4108	; 0x100c
  342220:	eafffffa 	b	0x342210
  342224:	e3a00000 	mov	r0, #0
  342228:	e28d2014 	add	r2, sp, #20
  34222c:	e58d0014 	str	r0, [sp, #20]
  342230:	e58d0010 	str	r0, [sp, #16]
  342234:	e59f0324 	ldr	r0, [pc, #804]	; 0x342560
  342238:	e08f1000 	add	r1, pc, r0
  34223c:	e1a00005 	mov	r0, r5
  342240:	eb00744b 	bl	0x35f374
  342244:	e59f0318 	ldr	r0, [pc, #792]	; 0x342564
  342248:	e28d2010 	add	r2, sp, #16
  34224c:	e08f1000 	add	r1, pc, r0
  342250:	e1a00005 	mov	r0, r5
  342254:	eb007446 	bl	0x35f374
  342258:	e59d0014 	ldr	r0, [sp, #20]
  34225c:	e3500000 	cmp	r0, #0
  342260:	0a000003 	beq	0x342274
  342264:	e59d1010 	ldr	r1, [sp, #16]
  342268:	e3510000 	cmp	r1, #0
  34226c:	1584001c 	strne	r0, [r4, #28]
  342270:	15841020 	strne	r1, [r4, #32]
  342274:	e5940090 	ldr	r0, [r4, #144]	; 0x90
  342278:	e3500002 	cmp	r0, #2
  34227c:	1a00007c 	bne	0x342474
  342280:	e59f02e0 	ldr	r0, [pc, #736]	; 0x342568
  342284:	e08f1000 	add	r1, pc, r0
  342288:	e28d000c 	add	r0, sp, #12
  34228c:	eb003d63 	bl	0x351820
  342290:	e3a00000 	mov	r0, #0
  342294:	e58d0008 	str	r0, [sp, #8]
  342298:	e3a0000c 	mov	r0, #12
  34229c:	eb003288 	bl	0x34ecc4
  3422a0:	e1a05000 	mov	r5, r0
  3422a4:	eb007441 	bl	0x35f3b0
  3422a8:	e28d0004 	add	r0, sp, #4
  3422ac:	e1a01005 	mov	r1, r5
  3422b0:	e5845094 	str	r5, [r4, #148]	; 0x94
  3422b4:	eb007440 	bl	0x35f3bc
  3422b8:	e59d5004 	ldr	r5, [sp, #4]
  3422bc:	e3550000 	cmp	r5, #0
  3422c0:	0a000004 	beq	0x3422d8
  3422c4:	e5950000 	ldr	r0, [r5]
  3422c8:	e28d1008 	add	r1, sp, #8
  3422cc:	e510000c 	ldr	r0, [r0, #-12]
  3422d0:	e0850000 	add	r0, r5, r0
  3422d4:	eb003733 	bl	0x34ffa8
  3422d8:	e59d0008 	ldr	r0, [sp, #8]
  3422dc:	e3500000 	cmp	r0, #0
  3422e0:	0a000004 	beq	0x3422f8
  3422e4:	e5901000 	ldr	r1, [r0]
  3422e8:	e511100c 	ldr	r1, [r1, #-12]
  3422ec:	e0800001 	add	r0, r0, r1
  3422f0:	e28d1008 	add	r1, sp, #8
  3422f4:	eb00321e 	bl	0x34eb74
  3422f8:	e59d0004 	ldr	r0, [sp, #4]
  3422fc:	e58d5008 	str	r5, [sp, #8]
  342300:	e3500000 	cmp	r0, #0
  342304:	0a000004 	beq	0x34231c
  342308:	e5901000 	ldr	r1, [r0]
  34230c:	e511100c 	ldr	r1, [r1, #-12]
  342310:	e0800001 	add	r0, r0, r1
  342314:	e28d1004 	add	r1, sp, #4
  342318:	eb003215 	bl	0x34eb74
  34231c:	e5941094 	ldr	r1, [r4, #148]	; 0x94
  342320:	e28d0004 	add	r0, sp, #4
  342324:	eb007427 	bl	0x35f3c8
  342328:	e59d6004 	ldr	r6, [sp, #4]
  34232c:	e284509c 	add	r5, r4, #156	; 0x9c
  342330:	e3560000 	cmp	r6, #0
  342334:	0a000004 	beq	0x34234c
  342338:	e5960000 	ldr	r0, [r6]
  34233c:	e1a01005 	mov	r1, r5
  342340:	e510000c 	ldr	r0, [r0, #-12]
  342344:	e0860000 	add	r0, r6, r0
  342348:	eb003716 	bl	0x34ffa8
  34234c:	e5950000 	ldr	r0, [r5]
  342350:	e3500000 	cmp	r0, #0
  342354:	0a000004 	beq	0x34236c
  342358:	e5901000 	ldr	r1, [r0]
  34235c:	e511100c 	ldr	r1, [r1, #-12]
  342360:	e0800001 	add	r0, r0, r1
  342364:	e1a01005 	mov	r1, r5
  342368:	eb003201 	bl	0x34eb74
  34236c:	e5856000 	str	r6, [r5]
  342370:	e59d0004 	ldr	r0, [sp, #4]
  342374:	e3500000 	cmp	r0, #0
  342378:	0a000004 	beq	0x342390
  34237c:	e5901000 	ldr	r1, [r0]
  342380:	e511100c 	ldr	r1, [r1, #-12]
  342384:	e0800001 	add	r0, r0, r1
  342388:	e28d1004 	add	r1, sp, #4
  34238c:	eb0031f8 	bl	0x34eb74
  342390:	e30005f8 	movw	r0, #1528	; 0x5f8
  342394:	eb003241 	bl	0x34eca0
  342398:	e1a01005 	mov	r1, r5
  34239c:	e3a02002 	mov	r2, #2
  3423a0:	e3a03001 	mov	r3, #1
  3423a4:	e1a06000 	mov	r6, r0
  3423a8:	eb007409 	bl	0x35f3d4
  3423ac:	e2845098 	add	r5, r4, #152	; 0x98
  3423b0:	e3560000 	cmp	r6, #0
  3423b4:	0a000004 	beq	0x3423cc
  3423b8:	e5960000 	ldr	r0, [r6]
  3423bc:	e1a01005 	mov	r1, r5
  3423c0:	e510000c 	ldr	r0, [r0, #-12]
  3423c4:	e0860000 	add	r0, r6, r0
  3423c8:	eb0036f6 	bl	0x34ffa8
  3423cc:	e5950000 	ldr	r0, [r5]
  3423d0:	e3500000 	cmp	r0, #0
  3423d4:	0a000004 	beq	0x3423ec
  3423d8:	e5901000 	ldr	r1, [r0]
  3423dc:	e511100c 	ldr	r1, [r1, #-12]
  3423e0:	e0800001 	add	r0, r0, r1
  3423e4:	e1a01005 	mov	r1, r5
  3423e8:	eb0031e1 	bl	0x34eb74
  3423ec:	e3560000 	cmp	r6, #0
  3423f0:	e5856000 	str	r6, [r5]
  3423f4:	0a000027 	beq	0x342498
  3423f8:	e3000828 	movw	r0, #2088	; 0x828
  3423fc:	eb003227 	bl	0x34eca0
  342400:	e28d1008 	add	r1, sp, #8
  342404:	e3a02001 	mov	r2, #1
  342408:	e1a06000 	mov	r6, r0
  34240c:	eb004ce4 	bl	0x3557a4
  342410:	e2847010 	add	r7, r4, #16
  342414:	e3560000 	cmp	r6, #0
  342418:	0a000002 	beq	0x342428
  34241c:	e1a00006 	mov	r0, r6
  342420:	e1a01007 	mov	r1, r7
  342424:	eb0036df 	bl	0x34ffa8
  342428:	e5970000 	ldr	r0, [r7]
  34242c:	e3500000 	cmp	r0, #0
  342430:	0a000001 	beq	0x34243c
  342434:	e1a01007 	mov	r1, r7
  342438:	eb0031cd 	bl	0x34eb74
  34243c:	e3560000 	cmp	r6, #0
  342440:	e5876000 	str	r6, [r7]
  342444:	0a000013 	beq	0x342498
  342448:	e5950000 	ldr	r0, [r5]
  34244c:	e28d100c 	add	r1, sp, #12
  342450:	eb0073e2 	bl	0x35f3e0
  342454:	e5950000 	ldr	r0, [r5]
  342458:	e59d2010 	ldr	r2, [sp, #16]
  34245c:	e59d1014 	ldr	r1, [sp, #20]
  342460:	e3a05000 	mov	r5, #0
  342464:	e3003111 	movw	r3, #273	; 0x111
  342468:	e58d5000 	str	r5, [sp]
  34246c:	eb0073de 	bl	0x35f3ec
  342470:	ea000009 	b	0x34249c
  342474:	e1a05004 	mov	r5, r4
  342478:	e5b50010 	ldr	r0, [r5, #16]!
  34247c:	e3500000 	cmp	r0, #0
  342480:	0a000001 	beq	0x34248c
  342484:	e1a01005 	mov	r1, r5
  342488:	eb0031b9 	bl	0x34eb74
  34248c:	e3a00000 	mov	r0, #0
  342490:	e5850000 	str	r0, [r5]
  342494:	ea00000d 	b	0x3424d0
  342498:	e3a05001 	mov	r5, #1
  34249c:	e59d0008 	ldr	r0, [sp, #8]
  3424a0:	e3500000 	cmp	r0, #0
  3424a4:	0a000004 	beq	0x3424bc
  3424a8:	e5901000 	ldr	r1, [r0]
  3424ac:	e511100c 	ldr	r1, [r1, #-12]
  3424b0:	e0800001 	add	r0, r0, r1
  3424b4:	e28d1008 	add	r1, sp, #8
  3424b8:	eb0031ad 	bl	0x34eb74
  3424bc:	e28d000c 	add	r0, sp, #12
  3424c0:	eb003cd9 	bl	0x35182c
  3424c4:	e3016002 	movw	r6, #4098	; 0x1002
  3424c8:	e3550000 	cmp	r5, #0
  3424cc:	1a00001a 	bne	0x34253c
  3424d0:	e5940004 	ldr	r0, [r4, #4]
  3424d4:	e3500000 	cmp	r0, #0
  3424d8:	0a00001d 	beq	0x342554
  3424dc:	e3a01000 	mov	r1, #0
  3424e0:	e2842010 	add	r2, r4, #16
  3424e4:	e28d300c 	add	r3, sp, #12
  3424e8:	e58d100c 	str	r1, [sp, #12]
  3424ec:	e58d1000 	str	r1, [sp]
  3424f0:	e28d1018 	add	r1, sp, #24
  3424f4:	eb004e4b 	bl	0x355e28
  3424f8:	e1a05000 	mov	r5, r0
  3424fc:	e59d000c 	ldr	r0, [sp, #12]
  342500:	e3500000 	cmp	r0, #0
  342504:	0a000004 	beq	0x34251c
  342508:	e5901000 	ldr	r1, [r0]
  34250c:	e511100c 	ldr	r1, [r1, #-12]
  342510:	e0800001 	add	r0, r0, r1
  342514:	e28d100c 	add	r1, sp, #12
  342518:	eb003195 	bl	0x34eb74
  34251c:	e24b0014 	sub	r0, fp, #20
  342520:	e1a01005 	mov	r1, r5
  342524:	eb00721e 	bl	0x35eda4
  342528:	e51b6014 	ldr	r6, [fp, #-20]	; 0xffffffec
  34252c:	e3560000 	cmp	r6, #0
  342530:	03a00001 	moveq	r0, #1
  342534:	03a06000 	moveq	r6, #0
  342538:	05c4002a 	strbeq	r0, [r4, #42]	; 0x2a
  34253c:	e59d0018 	ldr	r0, [sp, #24]
  342540:	e3500000 	cmp	r0, #0
  342544:	0affff31 	beq	0x342210
  342548:	e28d1018 	add	r1, sp, #24
  34254c:	eb003188 	bl	0x34eb74
  342550:	eaffff2e 	b	0x342210
  342554:	e301600c 	movw	r6, #4108	; 0x100c
  342558:	eafffff7 	b	0x34253c
  34255c:	00180ec6 	andseq	r0, r8, r6, asr #29
  342560:	0012f688 	andseq	pc, r2, r8, lsl #13
  342564:	0012f67a 	andseq	pc, r2, sl, ror r6	; <UNPREDICTABLE>
  342568:	00180153 	andseq	r0, r8, r3, asr r1
