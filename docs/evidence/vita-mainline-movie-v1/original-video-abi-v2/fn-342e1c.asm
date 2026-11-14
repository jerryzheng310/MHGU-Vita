
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-342e1c.bin:     file format binary


Disassembly of section .data:

00342e1c <.data>:
  342e1c:	e92d4df0 	push	{r4, r5, r6, r7, r8, sl, fp, lr}
  342e20:	e28db018 	add	fp, sp, #24
  342e24:	e24dd048 	sub	sp, sp, #72	; 0x48
  342e28:	e1a05002 	mov	r5, r2
  342e2c:	e1a06000 	mov	r6, r0
  342e30:	e3550000 	cmp	r5, #0
  342e34:	0a0000e5 	beq	0x3431d0
  342e38:	e3a00a01 	mov	r0, #4096	; 0x1000
  342e3c:	e50b001c 	str	r0, [fp, #-28]	; 0xffffffe4
  342e40:	e5960004 	ldr	r0, [r6, #4]
  342e44:	e3500000 	cmp	r0, #0
  342e48:	0a0000e3 	beq	0x3431dc
  342e4c:	e3a02000 	mov	r2, #0
  342e50:	e50b2020 	str	r2, [fp, #-32]	; 0xffffffe0
  342e54:	e24b2020 	sub	r2, fp, #32
  342e58:	eb007181 	bl	0x35f464
  342e5c:	e1a04000 	mov	r4, r0
  342e60:	e3540000 	cmp	r4, #0
  342e64:	1a000101 	bne	0x343270
  342e68:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342e6c:	e3500000 	cmp	r0, #0
  342e70:	0a000103 	beq	0x343284
  342e74:	e24b702c 	sub	r7, fp, #44	; 0x2c
  342e78:	e1a00007 	mov	r0, r7
  342e7c:	eb002efd 	bl	0x34ea78
  342e80:	e59f1414 	ldr	r1, [pc, #1044]	; 0x34329c
  342e84:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342e88:	e1a02007 	mov	r2, r7
  342e8c:	e08f1001 	add	r1, pc, r1
  342e90:	eb004812 	bl	0x354ee0
  342e94:	e3500001 	cmp	r0, #1
  342e98:	1a0000f2 	bne	0x343268
  342e9c:	e59f03fc 	ldr	r0, [pc, #1020]	; 0x3432a0
  342ea0:	e08f1000 	add	r1, pc, r0
  342ea4:	e24b002c 	sub	r0, fp, #44	; 0x2c
  342ea8:	eb0050d6 	bl	0x357208
  342eac:	e3500001 	cmp	r0, #1
  342eb0:	1a0000cb 	bne	0x3431e4
  342eb4:	e59f13fc 	ldr	r1, [pc, #1020]	; 0x3432b8
  342eb8:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342ebc:	e3a07000 	mov	r7, #0
  342ec0:	e28d2030 	add	r2, sp, #48	; 0x30
  342ec4:	e58d7030 	str	r7, [sp, #48]	; 0x30
  342ec8:	e08f1001 	add	r1, pc, r1
  342ecc:	eb00462f 	bl	0x354790
  342ed0:	e3500001 	cmp	r0, #1
  342ed4:	1a000004 	bne	0x342eec
  342ed8:	e59f03dc 	ldr	r0, [pc, #988]	; 0x3432bc
  342edc:	e59d2030 	ldr	r2, [sp, #48]	; 0x30
  342ee0:	e08f1000 	add	r1, pc, r0
  342ee4:	e1a00005 	mov	r0, r5
  342ee8:	eb0070b5 	bl	0x35f1c4
  342eec:	e59f13cc 	ldr	r1, [pc, #972]	; 0x3432c0
  342ef0:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342ef4:	e28d202c 	add	r2, sp, #44	; 0x2c
  342ef8:	e58d702c 	str	r7, [sp, #44]	; 0x2c
  342efc:	e08f1001 	add	r1, pc, r1
  342f00:	eb004622 	bl	0x354790
  342f04:	e3500001 	cmp	r0, #1
  342f08:	1a000004 	bne	0x342f20
  342f0c:	e59f03b0 	ldr	r0, [pc, #944]	; 0x3432c4
  342f10:	e59d202c 	ldr	r2, [sp, #44]	; 0x2c
  342f14:	e08f1000 	add	r1, pc, r0
  342f18:	e1a00005 	mov	r0, r5
  342f1c:	eb0070a8 	bl	0x35f1c4
  342f20:	e59f13a0 	ldr	r1, [pc, #928]	; 0x3432c8
  342f24:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342f28:	e3a07000 	mov	r7, #0
  342f2c:	e28d2028 	add	r2, sp, #40	; 0x28
  342f30:	e58d7028 	str	r7, [sp, #40]	; 0x28
  342f34:	e08f1001 	add	r1, pc, r1
  342f38:	eb004614 	bl	0x354790
  342f3c:	e3500001 	cmp	r0, #1
  342f40:	1a000004 	bne	0x342f58
  342f44:	e59f0380 	ldr	r0, [pc, #896]	; 0x3432cc
  342f48:	e59d2028 	ldr	r2, [sp, #40]	; 0x28
  342f4c:	e08f1000 	add	r1, pc, r0
  342f50:	e1a00005 	mov	r0, r5
  342f54:	eb00709a 	bl	0x35f1c4
  342f58:	e59f1370 	ldr	r1, [pc, #880]	; 0x3432d0
  342f5c:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342f60:	e28d2024 	add	r2, sp, #36	; 0x24
  342f64:	e58d7024 	str	r7, [sp, #36]	; 0x24
  342f68:	e08f1001 	add	r1, pc, r1
  342f6c:	eb004607 	bl	0x354790
  342f70:	e3500001 	cmp	r0, #1
  342f74:	1a000007 	bne	0x342f98
  342f78:	e59d0024 	ldr	r0, [sp, #36]	; 0x24
  342f7c:	e3500000 	cmp	r0, #0
  342f80:	0a000004 	beq	0x342f98
  342f84:	e59f0348 	ldr	r0, [pc, #840]	; 0x3432d4
  342f88:	e3a02001 	mov	r2, #1
  342f8c:	e08f1000 	add	r1, pc, r0
  342f90:	e1a00005 	mov	r0, r5
  342f94:	eb00708a 	bl	0x35f1c4
  342f98:	e59f0338 	ldr	r0, [pc, #824]	; 0x3432d8
  342f9c:	e3a02000 	mov	r2, #0
  342fa0:	e3a07000 	mov	r7, #0
  342fa4:	e08f1000 	add	r1, pc, r0
  342fa8:	e1a00005 	mov	r0, r5
  342fac:	eb007084 	bl	0x35f1c4
  342fb0:	e59f1324 	ldr	r1, [pc, #804]	; 0x3432dc
  342fb4:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342fb8:	e28d2020 	add	r2, sp, #32
  342fbc:	e58d7020 	str	r7, [sp, #32]
  342fc0:	e08f1001 	add	r1, pc, r1
  342fc4:	eb0045f1 	bl	0x354790
  342fc8:	e3500001 	cmp	r0, #1
  342fcc:	1a000004 	bne	0x342fe4
  342fd0:	e59f0308 	ldr	r0, [pc, #776]	; 0x3432e0
  342fd4:	e59d2020 	ldr	r2, [sp, #32]
  342fd8:	e08f1000 	add	r1, pc, r0
  342fdc:	e1a00005 	mov	r0, r5
  342fe0:	eb007077 	bl	0x35f1c4
  342fe4:	e59f12f8 	ldr	r1, [pc, #760]	; 0x3432e4
  342fe8:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  342fec:	e28d201c 	add	r2, sp, #28
  342ff0:	e58d701c 	str	r7, [sp, #28]
  342ff4:	e08f1001 	add	r1, pc, r1
  342ff8:	eb0045e4 	bl	0x354790
  342ffc:	e3500001 	cmp	r0, #1
  343000:	1a000007 	bne	0x343024
  343004:	e59d001c 	ldr	r0, [sp, #28]
  343008:	e280200f 	add	r2, r0, #15
  34300c:	e59f02d4 	ldr	r0, [pc, #724]	; 0x3432e8
  343010:	e7c3201f 	bfc	r2, #0, #4
  343014:	e58d201c 	str	r2, [sp, #28]
  343018:	e08f1000 	add	r1, pc, r0
  34301c:	e1a00005 	mov	r0, r5
  343020:	eb007067 	bl	0x35f1c4
  343024:	e3a00000 	mov	r0, #0
  343028:	e28d200c 	add	r2, sp, #12
  34302c:	e28d1008 	add	r1, sp, #8
  343030:	e28d3010 	add	r3, sp, #16
  343034:	e58d2000 	str	r2, [sp]
  343038:	e58d0018 	str	r0, [sp, #24]
  34303c:	e3e00000 	mvn	r0, #0
  343040:	e58d1004 	str	r1, [sp, #4]
  343044:	e59f12a0 	ldr	r1, [pc, #672]	; 0x3432ec
  343048:	e28d2014 	add	r2, sp, #20
  34304c:	e58d0014 	str	r0, [sp, #20]
  343050:	e58d0010 	str	r0, [sp, #16]
  343054:	e58d000c 	str	r0, [sp, #12]
  343058:	e58d0008 	str	r0, [sp, #8]
  34305c:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  343060:	e08f1001 	add	r1, pc, r1
  343064:	eb004a61 	bl	0x3559f0
  343068:	e3500001 	cmp	r0, #1
  34306c:	1a000029 	bne	0x343118
  343070:	e59d000c 	ldr	r0, [sp, #12]
  343074:	e59d1008 	ldr	r1, [sp, #8]
  343078:	e59d3010 	ldr	r3, [sp, #16]
  34307c:	e59d2014 	ldr	r2, [sp, #20]
  343080:	e88d0003 	stm	sp, {r0, r1}
  343084:	e59f0264 	ldr	r0, [pc, #612]	; 0x3432f0
  343088:	e08f1000 	add	r1, pc, r0
  34308c:	e1a00005 	mov	r0, r5
  343090:	eb0070f6 	bl	0x35f470
  343094:	e59d0014 	ldr	r0, [sp, #20]
  343098:	e59d100c 	ldr	r1, [sp, #12]
  34309c:	e0410000 	sub	r0, r1, r0
  3430a0:	e59d1008 	ldr	r1, [sp, #8]
  3430a4:	e2807001 	add	r7, r0, #1
  3430a8:	e59d0010 	ldr	r0, [sp, #16]
  3430ac:	e0410000 	sub	r0, r1, r0
  3430b0:	e2808001 	add	r8, r0, #1
  3430b4:	e59f0238 	ldr	r0, [pc, #568]	; 0x3432f4
  3430b8:	e0020798 	mul	r2, r8, r7
  3430bc:	e08f1000 	add	r1, pc, r0
  3430c0:	e1a00005 	mov	r0, r5
  3430c4:	eb00703e 	bl	0x35f1c4
  3430c8:	e59f0228 	ldr	r0, [pc, #552]	; 0x3432f8
  3430cc:	e1a02007 	mov	r2, r7
  3430d0:	e08f1000 	add	r1, pc, r0
  3430d4:	e1a00005 	mov	r0, r5
  3430d8:	eb007039 	bl	0x35f1c4
  3430dc:	e59f0218 	ldr	r0, [pc, #536]	; 0x3432fc
  3430e0:	e1a02007 	mov	r2, r7
  3430e4:	e08f1000 	add	r1, pc, r0
  3430e8:	e1a00005 	mov	r0, r5
  3430ec:	eb007034 	bl	0x35f1c4
  3430f0:	e59f0208 	ldr	r0, [pc, #520]	; 0x343300
  3430f4:	e1a02007 	mov	r2, r7
  3430f8:	e08f1000 	add	r1, pc, r0
  3430fc:	e1a00005 	mov	r0, r5
  343100:	eb00702f 	bl	0x35f1c4
  343104:	e59f01f8 	ldr	r0, [pc, #504]	; 0x343304
  343108:	e1a02008 	mov	r2, r8
  34310c:	e08f1000 	add	r1, pc, r0
  343110:	e1a00005 	mov	r0, r5
  343114:	eb00702a 	bl	0x35f1c4
  343118:	e5960098 	ldr	r0, [r6, #152]	; 0x98
  34311c:	e3500000 	cmp	r0, #0
  343120:	0a000050 	beq	0x343268
  343124:	e28d1030 	add	r1, sp, #48	; 0x30
  343128:	e28d202c 	add	r2, sp, #44	; 0x2c
  34312c:	e28d3018 	add	r3, sp, #24
  343130:	eb0070c5 	bl	0x35f44c
  343134:	e59d002c 	ldr	r0, [sp, #44]	; 0x2c
  343138:	e59d1018 	ldr	r1, [sp, #24]
  34313c:	e0020091 	mul	r2, r1, r0
  343140:	e59f01c0 	ldr	r0, [pc, #448]	; 0x343308
  343144:	e08f1000 	add	r1, pc, r0
  343148:	e1a00005 	mov	r0, r5
  34314c:	eb00701c 	bl	0x35f1c4
  343150:	e59f01b4 	ldr	r0, [pc, #436]	; 0x34330c
  343154:	e59d2018 	ldr	r2, [sp, #24]
  343158:	e08f1000 	add	r1, pc, r0
  34315c:	e1a00005 	mov	r0, r5
  343160:	eb007017 	bl	0x35f1c4
  343164:	e59f01a4 	ldr	r0, [pc, #420]	; 0x343310
  343168:	e59d2018 	ldr	r2, [sp, #24]
  34316c:	e08f1000 	add	r1, pc, r0
  343170:	e1a00005 	mov	r0, r5
  343174:	eb007012 	bl	0x35f1c4
  343178:	e59f0194 	ldr	r0, [pc, #404]	; 0x343314
  34317c:	e59d2030 	ldr	r2, [sp, #48]	; 0x30
  343180:	e08f1000 	add	r1, pc, r0
  343184:	e1a00005 	mov	r0, r5
  343188:	eb00700d 	bl	0x35f1c4
  34318c:	e59f0184 	ldr	r0, [pc, #388]	; 0x343318
  343190:	e59d202c 	ldr	r2, [sp, #44]	; 0x2c
  343194:	e08f1000 	add	r1, pc, r0
  343198:	e1a00005 	mov	r0, r5
  34319c:	eb007008 	bl	0x35f1c4
  3431a0:	e59d1014 	ldr	r1, [sp, #20]
  3431a4:	e586102c 	str	r1, [r6, #44]	; 0x2c
  3431a8:	e59d2010 	ldr	r2, [sp, #16]
  3431ac:	e5862030 	str	r2, [r6, #48]	; 0x30
  3431b0:	e59d300c 	ldr	r3, [sp, #12]
  3431b4:	e5863034 	str	r3, [r6, #52]	; 0x34
  3431b8:	e59d7008 	ldr	r7, [sp, #8]
  3431bc:	e5867038 	str	r7, [r6, #56]	; 0x38
  3431c0:	e5960098 	ldr	r0, [r6, #152]	; 0x98
  3431c4:	e58d7000 	str	r7, [sp]
  3431c8:	eb0070ab 	bl	0x35f47c
  3431cc:	ea000025 	b	0x343268
  3431d0:	e301000b 	movw	r0, #4107	; 0x100b
  3431d4:	e24bd018 	sub	sp, fp, #24
  3431d8:	e8bd8df0 	pop	{r4, r5, r6, r7, r8, sl, fp, pc}
  3431dc:	e3a04102 	mov	r4, #-2147483648	; 0x80000000
  3431e0:	ea000027 	b	0x343284
  3431e4:	e59f00b8 	ldr	r0, [pc, #184]	; 0x3432a4
  3431e8:	e08f1000 	add	r1, pc, r0
  3431ec:	e24b002c 	sub	r0, fp, #44	; 0x2c
  3431f0:	eb005004 	bl	0x357208
  3431f4:	e3500001 	cmp	r0, #1
  3431f8:	1a00001a 	bne	0x343268
  3431fc:	e3e00000 	mvn	r0, #0
  343200:	e59f10a0 	ldr	r1, [pc, #160]	; 0x3432a8
  343204:	e28d2030 	add	r2, sp, #48	; 0x30
  343208:	e58d0030 	str	r0, [sp, #48]	; 0x30
  34320c:	e58d002c 	str	r0, [sp, #44]	; 0x2c
  343210:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  343214:	e08f1001 	add	r1, pc, r1
  343218:	eb00455c 	bl	0x354790
  34321c:	e3500001 	cmp	r0, #1
  343220:	1a000004 	bne	0x343238
  343224:	e59f0080 	ldr	r0, [pc, #128]	; 0x3432ac
  343228:	e59d2030 	ldr	r2, [sp, #48]	; 0x30
  34322c:	e08f1000 	add	r1, pc, r0
  343230:	e1a00005 	mov	r0, r5
  343234:	eb006fe2 	bl	0x35f1c4
  343238:	e59f1070 	ldr	r1, [pc, #112]	; 0x3432b0
  34323c:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  343240:	e28d202c 	add	r2, sp, #44	; 0x2c
  343244:	e08f1001 	add	r1, pc, r1
  343248:	eb004550 	bl	0x354790
  34324c:	e3500001 	cmp	r0, #1
  343250:	1a000004 	bne	0x343268
  343254:	e59f0058 	ldr	r0, [pc, #88]	; 0x3432b4
  343258:	e59d202c 	ldr	r2, [sp, #44]	; 0x2c
  34325c:	e08f1000 	add	r1, pc, r0
  343260:	e1a00005 	mov	r0, r5
  343264:	eb006fd6 	bl	0x35f1c4
  343268:	e24b002c 	sub	r0, fp, #44	; 0x2c
  34326c:	eb002e19 	bl	0x34ead8
  343270:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  343274:	e3500000 	cmp	r0, #0
  343278:	0a000001 	beq	0x343284
  34327c:	e24b1020 	sub	r1, fp, #32
  343280:	eb002e3b 	bl	0x34eb74
  343284:	e24b001c 	sub	r0, fp, #28
  343288:	e1a01004 	mov	r1, r4
  34328c:	eb006ec4 	bl	0x35eda4
  343290:	e51b001c 	ldr	r0, [fp, #-28]	; 0xffffffe4
  343294:	e24bd018 	sub	sp, fp, #24
  343298:	e8bd8df0 	pop	{r4, r5, r6, r7, r8, sl, fp, pc}
  34329c:	0013f4bc 			; <UNDEFINED> instruction: 0x0013f4bc
  3432a0:	0013e861 	andseq	lr, r3, r1, ror #16
  3432a4:	0013e512 	andseq	lr, r3, r2, lsl r5
  3432a8:	0014223a 	andseq	r2, r4, sl, lsr r2
  3432ac:	00142222 	andseq	r2, r4, r2, lsr #4
  3432b0:	00142218 	andseq	r2, r4, r8, lsl r2
  3432b4:	00142200 	andseq	r2, r4, r0, lsl #4
  3432b8:	0012e9f8 			; <UNDEFINED> instruction: 0x0012e9f8
  3432bc:	0012e9e0 	andseq	lr, r2, r0, ror #19
  3432c0:	0012e9ca 	andseq	lr, r2, sl, asr #19
  3432c4:	0012e9b2 			; <UNDEFINED> instruction: 0x0012e9b2
  3432c8:	001464e3 	andseq	r6, r4, r3, ror #9
  3432cc:	001464cb 	andseq	r6, r4, fp, asr #9
  3432d0:	00149ca4 	andseq	r9, r4, r4, lsr #25
  3432d4:	00149c80 	andseq	r9, r4, r0, lsl #25
  3432d8:	00149d0b 	andseq	r9, r4, fp, lsl #26
  3432dc:	00148582 	andseq	r8, r4, r2, lsl #11
  3432e0:	0014856a 	andseq	r8, r4, sl, ror #10
  3432e4:	00148642 	andseq	r8, r4, r2, asr #12
  3432e8:	0014861e 	andseq	r8, r4, lr, lsl r6
  3432ec:	001426dd 			; <UNDEFINED> instruction: 0x001426dd
  3432f0:	001426b5 			; <UNDEFINED> instruction: 0x001426b5
  3432f4:	00149ba0 	andseq	r9, r4, r0, lsr #23
  3432f8:	00149bed 	andseq	r9, r4, sp, ror #23
  3432fc:	00149b87 	andseq	r9, r4, r7, lsl #23
  343300:	0012e7c8 	andseq	lr, r2, r8, asr #15
  343304:	0012e7ba 			; <UNDEFINED> instruction: 0x0012e7ba
  343308:	00149b18 	andseq	r9, r4, r8, lsl fp
  34330c:	00149b65 	andseq	r9, r4, r5, ror #22
  343310:	00149aff 			; <UNDEFINED> instruction: 0x00149aff
  343314:	00149b13 	andseq	r9, r4, r3, lsl fp
  343318:	00149a9a 	mulseq	r4, sl, sl
