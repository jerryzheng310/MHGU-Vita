
docs/evidence/vita-mainline-movie-v1/original-video-abi-extra-v1/fn-34ac90.bin:     file format binary


Disassembly of section .data:

0034ac90 <.data>:
  34ac90:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
  34ac94:	e28db01c 	add	fp, sp, #28
  34ac98:	e24dd004 	sub	sp, sp, #4
  34ac9c:	e1a05000 	mov	r5, r0
  34aca0:	e3000424 	movw	r0, #1060	; 0x424
  34aca4:	e1a08002 	mov	r8, r2
  34aca8:	e1a09001 	mov	r9, r1
  34acac:	e085a000 	add	sl, r5, r0
  34acb0:	e1a0000a 	mov	r0, sl
  34acb4:	eb001a1f 	bl	0x351538
  34acb8:	e3000438 	movw	r0, #1080	; 0x438
  34acbc:	e3a03000 	mov	r3, #0
  34acc0:	e0851000 	add	r1, r5, r0
  34acc4:	e5950420 	ldr	r0, [r5, #1056]	; 0x420
  34acc8:	e5902000 	ldr	r2, [r0]
  34accc:	e592700c 	ldr	r7, [r2, #12]
  34acd0:	e3a02000 	mov	r2, #0
  34acd4:	e12fff37 	blx	r7
  34acd8:	e1a06000 	mov	r6, r0
  34acdc:	e3560000 	cmp	r6, #0
  34ace0:	1a000038 	bne	0x34adc8
  34ace4:	e5956438 	ldr	r6, [r5, #1080]	; 0x438
  34ace8:	e3560000 	cmp	r6, #0
  34acec:	0a00000b 	beq	0x34ad20
  34acf0:	e5950470 	ldr	r0, [r5, #1136]	; 0x470
  34acf4:	e0854100 	add	r4, r5, r0, lsl #2
  34acf8:	e1a00006 	mov	r0, r6
  34acfc:	e2847d12 	add	r7, r4, #1152	; 0x480
  34ad00:	e1a01007 	mov	r1, r7
  34ad04:	eb0014a7 	bl	0x34ffa8
  34ad08:	e5940480 	ldr	r0, [r4, #1152]	; 0x480
  34ad0c:	e3500000 	cmp	r0, #0
  34ad10:	0a000001 	beq	0x34ad1c
  34ad14:	e1a01007 	mov	r1, r7
  34ad18:	eb000f95 	bl	0x34eb74
  34ad1c:	e5876000 	str	r6, [r7]
  34ad20:	e5950470 	ldr	r0, [r5, #1136]	; 0x470
  34ad24:	e5890000 	str	r0, [r9]
  34ad28:	e5950470 	ldr	r0, [r5, #1136]	; 0x470
  34ad2c:	e0850100 	add	r0, r5, r0, lsl #2
  34ad30:	e5900480 	ldr	r0, [r0, #1152]	; 0x480
  34ad34:	e3500000 	cmp	r0, #0
  34ad38:	0a000021 	beq	0x34adc4
  34ad3c:	e595043c 	ldr	r0, [r5, #1084]	; 0x43c
  34ad40:	eb005710 	bl	0x360988
  34ad44:	e1a07000 	mov	r7, r0
  34ad48:	e5950470 	ldr	r0, [r5, #1136]	; 0x470
  34ad4c:	e0850100 	add	r0, r5, r0, lsl #2
  34ad50:	e5900480 	ldr	r0, [r0, #1152]	; 0x480
  34ad54:	eb003b99 	bl	0x359bc0
  34ad58:	e59f107c 	ldr	r1, [pc, #124]	; 0x34addc
  34ad5c:	e1a09000 	mov	r9, r0
  34ad60:	e595043c 	ldr	r0, [r5, #1084]	; 0x43c
  34ad64:	e08f1001 	add	r1, pc, r1
  34ad68:	eb003477 	bl	0x357f4c
  34ad6c:	e5d50588 	ldrb	r0, [r5, #1416]	; 0x588
  34ad70:	e30f6c0e 	movw	r6, #64526	; 0xfc0e
  34ad74:	e34f6fff 	movt	r6, #65535	; 0xffff
  34ad78:	e3500000 	cmp	r0, #0
  34ad7c:	0a00000d 	beq	0x34adb8
  34ad80:	e595059c 	ldr	r0, [r5, #1436]	; 0x59c
  34ad84:	e3001111 	movw	r1, #273	; 0x111
  34ad88:	e1500001 	cmp	r0, r1
  34ad8c:	1a000009 	bne	0x34adb8
  34ad90:	e1a0200d 	mov	r2, sp
  34ad94:	e1a00005 	mov	r0, r5
  34ad98:	e1a01008 	mov	r1, r8
  34ad9c:	eb005708 	bl	0x3609c4
  34ada0:	e599103c 	ldr	r1, [r9, #60]	; 0x3c
  34ada4:	e595058c 	ldr	r0, [r5, #1420]	; 0x58c
  34ada8:	e59d3000 	ldr	r3, [sp]
  34adac:	e1a02007 	mov	r2, r7
  34adb0:	eb005706 	bl	0x3609d0
  34adb4:	e1a06000 	mov	r6, r0
  34adb8:	e1a00007 	mov	r0, r7
  34adbc:	eb000d89 	bl	0x34e3e8
  34adc0:	ea000000 	b	0x34adc8
  34adc4:	e3a06000 	mov	r6, #0
  34adc8:	e1a0000a 	mov	r0, sl
  34adcc:	eb0019dc 	bl	0x351544
  34add0:	e1a00006 	mov	r0, r6
  34add4:	e24bd01c 	sub	sp, fp, #28
  34add8:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
  34addc:	00178fec 	andseq	r8, r7, ip, ror #31
