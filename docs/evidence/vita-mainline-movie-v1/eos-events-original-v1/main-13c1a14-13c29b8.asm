
docs/evidence/vita-mainline-movie-v1/eos-events-original-v1/main-13c1a14-13c29b8.bin:     file format binary


Disassembly of section .data:

013c1a14 <.data>:
 13c1a14:	e0870000 	add	r0, r7, r0
 13c1a18:	e2808020 	add	r8, r0, #32
 13c1a1c:	e1d700b8 	ldrh	r0, [r7, #8]
 13c1a20:	1a000003 	bne	0x13c1a34
 13c1a24:	e1a00180 	lsl	r0, r0, #3
 13c1a28:	e3150002 	tst	r5, #2
 13c1a2c:	1a000011 	bne	0x13c1a78
 13c1a30:	ea000019 	b	0x13c1a9c
 13c1a34:	e5840100 	str	r0, [r4, #256]	; 0x100
 13c1a38:	e1a01008 	mov	r1, r8
 13c1a3c:	e1d700b8 	ldrh	r0, [r7, #8]
 13c1a40:	e1a02180 	lsl	r2, r0, #3
 13c1a44:	e1a00004 	mov	r0, r4
 13c1a48:	eb00b8e0 	bl	0x13efdd0
 13c1a4c:	e1d700ba 	ldrh	r0, [r7, #10]
 13c1a50:	e1d760b8 	ldrh	r6, [r7, #8]
 13c1a54:	e5840204 	str	r0, [r4, #516]	; 0x204
 13c1a58:	e0881186 	add	r1, r8, r6, lsl #3
 13c1a5c:	e2840f41 	add	r0, r4, #260	; 0x104
 13c1a60:	e1d720ba 	ldrh	r2, [r7, #10]
 13c1a64:	e1a02182 	lsl	r2, r2, #3
 13c1a68:	eb00b8d8 	bl	0x13efdd0
 13c1a6c:	e1a00186 	lsl	r0, r6, #3
 13c1a70:	e3150002 	tst	r5, #2
 13c1a74:	0a000008 	beq	0x13c1a9c
 13c1a78:	e1d720bc 	ldrh	r2, [r7, #12]
 13c1a7c:	e1d710ba 	ldrh	r1, [r7, #10]
 13c1a80:	e0880000 	add	r0, r8, r0
 13c1a84:	e5842248 	str	r2, [r4, #584]	; 0x248
 13c1a88:	e0801181 	add	r1, r0, r1, lsl #3
 13c1a8c:	e2840f82 	add	r0, r4, #520	; 0x208
 13c1a90:	e1d720bc 	ldrh	r2, [r7, #12]
 13c1a94:	e1a02102 	lsl	r2, r2, #2
 13c1a98:	eb00b8e4 	bl	0x13efe30
 13c1a9c:	e1a00004 	mov	r0, r4
 13c1aa0:	e8bd81f0 	pop	{r4, r5, r6, r7, r8, pc}
 13c1aa4:	eacfb646 	b	0x7af3c4
 13c1aa8:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c1ab4
 13c1aac:	e79f0000 	ldr	r0, [pc, r0]
 13c1ab0:	e12fff1e 	bx	lr
 13c1ab4:	00486d10 	subeq	r6, r8, r0, lsl sp
 13c1ab8:	eacfb641 	b	0x7af3c4
 13c1abc:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c1ac8
 13c1ac0:	e79f0000 	ldr	r0, [pc, r0]
 13c1ac4:	e12fff1e 	bx	lr
 13c1ac8:	00486d04 	subeq	r6, r8, r4, lsl #26
 13c1acc:	e92d4830 	push	{r4, r5, fp, lr}
 13c1ad0:	e24dd010 	sub	sp, sp, #16
 13c1ad4:	e59f00cc 	ldr	r0, [pc, #204]	; 0x13c1ba8
 13c1ad8:	e3a05000 	mov	r5, #0
 13c1adc:	e3a01001 	mov	r1, #1
 13c1ae0:	e3a02006 	mov	r2, #6
 13c1ae4:	e3a03078 	mov	r3, #120	; 0x78
 13c1ae8:	e58d5000 	str	r5, [sp]
 13c1aec:	e58d5004 	str	r5, [sp, #4]
 13c1af0:	e58d5008 	str	r5, [sp, #8]
 13c1af4:	e08f0000 	add	r0, pc, r0
 13c1af8:	e5805000 	str	r5, [r0]
 13c1afc:	e5805004 	str	r5, [r0, #4]
 13c1b00:	e5801008 	str	r1, [r0, #8]
 13c1b04:	e3a01002 	mov	r1, #2
 13c1b08:	e580100c 	str	r1, [r0, #12]
 13c1b0c:	e3a01003 	mov	r1, #3
 13c1b10:	e5801010 	str	r1, [r0, #16]
 13c1b14:	e3a01004 	mov	r1, #4
 13c1b18:	e5801014 	str	r1, [r0, #20]
 13c1b1c:	e3a01008 	mov	r1, #8
 13c1b20:	e5801018 	str	r1, [r0, #24]
 13c1b24:	e3a01009 	mov	r1, #9
 13c1b28:	e580101c 	str	r1, [r0, #28]
 13c1b2c:	e3a01005 	mov	r1, #5
 13c1b30:	e5801020 	str	r1, [r0, #32]
 13c1b34:	e59f1074 	ldr	r1, [pc, #116]	; 0x13c1bb0
 13c1b38:	e5802024 	str	r2, [r0, #36]	; 0x24
 13c1b3c:	e59f0068 	ldr	r0, [pc, #104]	; 0x13c1bac
 13c1b40:	e79f4001 	ldr	r4, [pc, r1]
 13c1b44:	e59f1068 	ldr	r1, [pc, #104]	; 0x13c1bb4
 13c1b48:	e79f0000 	ldr	r0, [pc, r0]
 13c1b4c:	e08f1001 	add	r1, pc, r1
 13c1b50:	e1a02004 	mov	r2, r4
 13c1b54:	ebcfb49c 	bl	0x7aedcc
 13c1b58:	e59f1058 	ldr	r1, [pc, #88]	; 0x13c1bb8
 13c1b5c:	e1a02004 	mov	r2, r4
 13c1b60:	e3a030d0 	mov	r3, #208	; 0xd0
 13c1b64:	e58d5000 	str	r5, [sp]
 13c1b68:	e58d5004 	str	r5, [sp, #4]
 13c1b6c:	e58d5008 	str	r5, [sp, #8]
 13c1b70:	e79f1001 	ldr	r1, [pc, r1]
 13c1b74:	e2811008 	add	r1, r1, #8
 13c1b78:	e5801000 	str	r1, [r0]
 13c1b7c:	e59f0038 	ldr	r0, [pc, #56]	; 0x13c1bbc
 13c1b80:	e59f1038 	ldr	r1, [pc, #56]	; 0x13c1bc0
 13c1b84:	e79f0000 	ldr	r0, [pc, r0]
 13c1b88:	e08f1001 	add	r1, pc, r1
 13c1b8c:	ebcfb48e 	bl	0x7aedcc
 13c1b90:	e59f102c 	ldr	r1, [pc, #44]	; 0x13c1bc4
 13c1b94:	e79f1001 	ldr	r1, [pc, r1]
 13c1b98:	e2811008 	add	r1, r1, #8
 13c1b9c:	e5801000 	str	r1, [r0]
 13c1ba0:	e28dd010 	add	sp, sp, #16
 13c1ba4:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c1ba8:	00d84a2c 	sbcseq	r4, r8, ip, lsr #20
 13c1bac:	00486c74 	subeq	r6, r8, r4, ror ip
 13c1bb0:	0047701c 	subeq	r7, r7, ip, lsl r0
 13c1bb4:	0019518e 	andseq	r5, r9, lr, lsl #3
 13c1bb8:	00486c5c 	subeq	r6, r8, ip, asr ip
 13c1bbc:	00486c40 	subeq	r6, r8, r0, asr #24
 13c1bc0:	00195164 	andseq	r5, r9, r4, ror #2
 13c1bc4:	00486c3c 	subeq	r6, r8, ip, lsr ip
 13c1bc8:	e92d4830 	push	{r4, r5, fp, lr}
 13c1bcc:	e24dd010 	sub	sp, sp, #16
 13c1bd0:	e1a04000 	mov	r4, r0
 13c1bd4:	e59f0078 	ldr	r0, [pc, #120]	; 0x13c1c54
 13c1bd8:	e1a05001 	mov	r5, r1
 13c1bdc:	e28d200c 	add	r2, sp, #12
 13c1be0:	e08f1000 	add	r1, pc, r0
 13c1be4:	e1a00005 	mov	r0, r5
 13c1be8:	eb00bf83 	bl	0x13f19fc
 13c1bec:	e3500001 	cmp	r0, #1
 13c1bf0:	e28d2008 	add	r2, sp, #8
 13c1bf4:	059d000c 	ldreq	r0, [sp, #12]
 13c1bf8:	05840328 	streq	r0, [r4, #808]	; 0x328
 13c1bfc:	e59f0054 	ldr	r0, [pc, #84]	; 0x13c1c58
 13c1c00:	e08f1000 	add	r1, pc, r0
 13c1c04:	e1a00005 	mov	r0, r5
 13c1c08:	eb00bf7b 	bl	0x13f19fc
 13c1c0c:	e3500001 	cmp	r0, #1
 13c1c10:	1a000004 	bne	0x13c1c28
 13c1c14:	e59d0008 	ldr	r0, [sp, #8]
 13c1c18:	e3500003 	cmp	r0, #3
 13c1c1c:	a3a00002 	movge	r0, #2
 13c1c20:	a58d0008 	strge	r0, [sp, #8]
 13c1c24:	e584032c 	str	r0, [r4, #812]	; 0x32c
 13c1c28:	e59f002c 	ldr	r0, [pc, #44]	; 0x13c1c5c
 13c1c2c:	e1a0200d 	mov	r2, sp
 13c1c30:	e08f1000 	add	r1, pc, r0
 13c1c34:	e1a00005 	mov	r0, r5
 13c1c38:	eb00bf72 	bl	0x13f1a08
 13c1c3c:	e3500001 	cmp	r0, #1
 13c1c40:	089d0003 	ldmeq	sp, {r0, r1}
 13c1c44:	05840330 	streq	r0, [r4, #816]	; 0x330
 13c1c48:	05841334 	streq	r1, [r4, #820]	; 0x334
 13c1c4c:	e28dd010 	add	sp, sp, #16
 13c1c50:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c1c54:	001cef4b 	andseq	lr, ip, fp, asr #30
 13c1c58:	001cef37 	andseq	lr, ip, r7, lsr pc
 13c1c5c:	001cdf89 	andseq	sp, ip, r9, lsl #31
 13c1c60:	e92d4010 	push	{r4, lr}
 13c1c64:	e24dd008 	sub	sp, sp, #8
 13c1c68:	e1a04000 	mov	r4, r0
 13c1c6c:	e59d0010 	ldr	r0, [sp, #16]
 13c1c70:	e58d0000 	str	r0, [sp]
 13c1c74:	e1a00004 	mov	r0, r4
 13c1c78:	eb000357 	bl	0x13c29dc
 13c1c7c:	e5942328 	ldr	r2, [r4, #808]	; 0x328
 13c1c80:	e594332c 	ldr	r3, [r4, #812]	; 0x32c
 13c1c84:	e5941010 	ldr	r1, [r4, #16]
 13c1c88:	e594000c 	ldr	r0, [r4, #12]
 13c1c8c:	eb0004af 	bl	0x13c2f50
 13c1c90:	e594000c 	ldr	r0, [r4, #12]
 13c1c94:	e3e01000 	mvn	r1, #0
 13c1c98:	e3e02000 	mvn	r2, #0
 13c1c9c:	e28dd008 	add	sp, sp, #8
 13c1ca0:	e8bd4010 	pop	{r4, lr}
 13c1ca4:	ea0004af 	b	0x13c2f68
 13c1ca8:	e92d4800 	push	{fp, lr}
 13c1cac:	eb0001cb 	bl	0x13c23e0
 13c1cb0:	e8bd4800 	pop	{fp, lr}
 13c1cb4:	eacfb5c2 	b	0x7af3c4
 13c1cb8:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c1cc4
 13c1cbc:	e08f0000 	add	r0, pc, r0
 13c1cc0:	e12fff1e 	bx	lr
 13c1cc4:	001cee89 	andseq	lr, ip, r9, lsl #29
 13c1cc8:	e12fff1e 	bx	lr
 13c1ccc:	e92d4830 	push	{r4, r5, fp, lr}
 13c1cd0:	e24dd010 	sub	sp, sp, #16
 13c1cd4:	e1a04000 	mov	r4, r0
 13c1cd8:	e3a0000a 	mov	r0, #10
 13c1cdc:	e3a05000 	mov	r5, #0
 13c1ce0:	e3a01006 	mov	r1, #6
 13c1ce4:	e3a02006 	mov	r2, #6
 13c1ce8:	e3a03002 	mov	r3, #2
 13c1cec:	e88d0022 	stm	sp, {r1, r5}
 13c1cf0:	e58d0008 	str	r0, [sp, #8]
 13c1cf4:	e1a00004 	mov	r0, r4
 13c1cf8:	e3a01802 	mov	r1, #131072	; 0x20000
 13c1cfc:	eb00043b 	bl	0x13c2df0
 13c1d00:	e2840f4a 	add	r0, r4, #296	; 0x128
 13c1d04:	e3a01f63 	mov	r1, #396	; 0x18c
 13c1d08:	eb00b82d 	bl	0x13efdc4
 13c1d0c:	e2840fae 	add	r0, r4, #696	; 0x2b8
 13c1d10:	e3a01f63 	mov	r1, #396	; 0x18c
 13c1d14:	eb00b82a 	bl	0x13efdc4
 13c1d18:	e59f001c 	ldr	r0, [pc, #28]	; 0x13c1d3c
 13c1d1c:	e79f0000 	ldr	r0, [pc, r0]
 13c1d20:	e2800008 	add	r0, r0, #8
 13c1d24:	e5840000 	str	r0, [r4]
 13c1d28:	e5845448 	str	r5, [r4, #1096]	; 0x448
 13c1d2c:	e584544c 	str	r5, [r4, #1100]	; 0x44c
 13c1d30:	e1a00004 	mov	r0, r4
 13c1d34:	e28dd010 	add	sp, sp, #16
 13c1d38:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c1d3c:	00486ab8 	strheq	r6, [r8], #-168	; 0xffffff58
 13c1d40:	e3510001 	cmp	r1, #1
 13c1d44:	ba000002 	blt	0x13c1d54
 13c1d48:	e5903448 	ldr	r3, [r0, #1096]	; 0x448
 13c1d4c:	e1530001 	cmp	r3, r1
 13c1d50:	15801448 	strne	r1, [r0, #1096]	; 0x448
 13c1d54:	e3520001 	cmp	r2, #1
 13c1d58:	b12fff1e 	bxlt	lr
 13c1d5c:	e590144c 	ldr	r1, [r0, #1100]	; 0x44c
 13c1d60:	e1510002 	cmp	r1, r2
 13c1d64:	1580244c 	strne	r2, [r0, #1100]	; 0x44c
 13c1d68:	e12fff1e 	bx	lr
 13c1d6c:	e92d4800 	push	{fp, lr}
 13c1d70:	eb00042e 	bl	0x13c2e30
 13c1d74:	e8bd4800 	pop	{fp, lr}
 13c1d78:	eacfb591 	b	0x7af3c4
 13c1d7c:	e92d4830 	push	{r4, r5, fp, lr}
 13c1d80:	e1a04000 	mov	r4, r0
 13c1d84:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c1d88:	e59412ac 	ldr	r1, [r4, #684]	; 0x2ac
 13c1d8c:	e1500001 	cmp	r0, r1
 13c1d90:	08bd8830 	popeq	{r4, r5, fp, pc}
 13c1d94:	e2845e2b 	add	r5, r4, #688	; 0x2b0
 13c1d98:	e2800001 	add	r0, r0, #1
 13c1d9c:	e200000f 	and	r0, r0, #15
 13c1da0:	e0800080 	add	r0, r0, r0, lsl #1
 13c1da4:	e0840180 	add	r0, r4, r0, lsl #3
 13c1da8:	e5901128 	ldr	r1, [r0, #296]	; 0x128
 13c1dac:	e5940018 	ldr	r0, [r4, #24]
 13c1db0:	e5902000 	ldr	r2, [r0]
 13c1db4:	e592203c 	ldr	r2, [r2, #60]	; 0x3c
 13c1db8:	e12fff32 	blx	r2
 13c1dbc:	f57ff05b 	dmb	ish
 13c1dc0:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c1dc4:	e2800001 	add	r0, r0, #1
 13c1dc8:	e200000f 	and	r0, r0, #15
 13c1dcc:	e58402a8 	str	r0, [r4, #680]	; 0x2a8
 13c1dd0:	e1950e9f 	ldaex	r0, [r5]
 13c1dd4:	e2400001 	sub	r0, r0, #1
 13c1dd8:	e1851e90 	stlex	r1, r0, [r5]
 13c1ddc:	e3510000 	cmp	r1, #0
 13c1de0:	1afffffa 	bne	0x13c1dd0
 13c1de4:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c1de8:	e59412ac 	ldr	r1, [r4, #684]	; 0x2ac
 13c1dec:	e1500001 	cmp	r0, r1
 13c1df0:	1affffe8 	bne	0x13c1d98
 13c1df4:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c1df8:	e92d4bf0 	push	{r4, r5, r6, r7, r8, r9, fp, lr}
 13c1dfc:	e59d9020 	ldr	r9, [sp, #32]
 13c1e00:	e3005900 	movw	r5, #2304	; 0x900
 13c1e04:	e1a08003 	mov	r8, r3
 13c1e08:	e1a06002 	mov	r6, r2
 13c1e0c:	e1a07001 	mov	r7, r1
 13c1e10:	e1a04000 	mov	r4, r0
 13c1e14:	e340503d 	movt	r5, #61	; 0x3d
 13c1e18:	e59402ac 	ldr	r0, [r4, #684]	; 0x2ac
 13c1e1c:	e59412a8 	ldr	r1, [r4, #680]	; 0x2a8
 13c1e20:	e2800001 	add	r0, r0, #1
 13c1e24:	e200000f 	and	r0, r0, #15
 13c1e28:	e1510000 	cmp	r1, r0
 13c1e2c:	1a000006 	bne	0x13c1e4c
 13c1e30:	e1a00005 	mov	r0, r5
 13c1e34:	e3a01000 	mov	r1, #0
 13c1e38:	eb00b7de 	bl	0x13efdb8
 13c1e3c:	e5d4011c 	ldrb	r0, [r4, #284]	; 0x11c
 13c1e40:	e3500000 	cmp	r0, #0
 13c1e44:	0afffff3 	beq	0x13c1e18
 13c1e48:	ea00000f 	b	0x13c1e8c
 13c1e4c:	e0800080 	add	r0, r0, r0, lsl #1
 13c1e50:	e0840180 	add	r0, r4, r0, lsl #3
 13c1e54:	e5807128 	str	r7, [r0, #296]	; 0x128
 13c1e58:	e2800e13 	add	r0, r0, #304	; 0x130
 13c1e5c:	e8800340 	stm	r0, {r6, r8, r9}
 13c1e60:	f57ff05b 	dmb	ish
 13c1e64:	e59402ac 	ldr	r0, [r4, #684]	; 0x2ac
 13c1e68:	e2800001 	add	r0, r0, #1
 13c1e6c:	e200000f 	and	r0, r0, #15
 13c1e70:	e58402ac 	str	r0, [r4, #684]	; 0x2ac
 13c1e74:	e2840e2b 	add	r0, r4, #688	; 0x2b0
 13c1e78:	e1901e9f 	ldaex	r1, [r0]
 13c1e7c:	e2811001 	add	r1, r1, #1
 13c1e80:	e1802e91 	stlex	r2, r1, [r0]
 13c1e84:	e3520000 	cmp	r2, #0
 13c1e88:	1afffffa 	bne	0x13c1e78
 13c1e8c:	e8bd8bf0 	pop	{r4, r5, r6, r7, r8, r9, fp, pc}
 13c1e90:	e92d48f0 	push	{r4, r5, r6, r7, fp, lr}
 13c1e94:	e1a06001 	mov	r6, r1
 13c1e98:	e1a04000 	mov	r4, r0
 13c1e9c:	e3a07000 	mov	r7, #0
 13c1ea0:	e1a05002 	mov	r5, r2
 13c1ea4:	e58472a8 	str	r7, [r4, #680]	; 0x2a8
 13c1ea8:	e58472ac 	str	r7, [r4, #684]	; 0x2ac
 13c1eac:	e58472b0 	str	r7, [r4, #688]	; 0x2b0
 13c1eb0:	e5847438 	str	r7, [r4, #1080]	; 0x438
 13c1eb4:	e584743c 	str	r7, [r4, #1084]	; 0x43c
 13c1eb8:	e5847440 	str	r7, [r4, #1088]	; 0x440
 13c1ebc:	e5846120 	str	r6, [r4, #288]	; 0x120
 13c1ec0:	e58472c4 	str	r7, [r4, #708]	; 0x2c4
 13c1ec4:	e58472c0 	str	r7, [r4, #704]	; 0x2c0
 13c1ec8:	eb000401 	bl	0x13c2ed4
 13c1ecc:	e58402b8 	str	r0, [r4, #696]	; 0x2b8
 13c1ed0:	e1a00004 	mov	r0, r4
 13c1ed4:	e1a01006 	mov	r1, r6
 13c1ed8:	e1a02005 	mov	r2, r5
 13c1edc:	e58472d8 	str	r7, [r4, #728]	; 0x2d8
 13c1ee0:	e58472dc 	str	r7, [r4, #732]	; 0x2dc
 13c1ee4:	eb0003fa 	bl	0x13c2ed4
 13c1ee8:	e58402d0 	str	r0, [r4, #720]	; 0x2d0
 13c1eec:	e1a00004 	mov	r0, r4
 13c1ef0:	e1a01006 	mov	r1, r6
 13c1ef4:	e1a02005 	mov	r2, r5
 13c1ef8:	e58472f0 	str	r7, [r4, #752]	; 0x2f0
 13c1efc:	e58472f4 	str	r7, [r4, #756]	; 0x2f4
 13c1f00:	eb0003f3 	bl	0x13c2ed4
 13c1f04:	e58402e8 	str	r0, [r4, #744]	; 0x2e8
 13c1f08:	e1a00004 	mov	r0, r4
 13c1f0c:	e1a01006 	mov	r1, r6
 13c1f10:	e1a02005 	mov	r2, r5
 13c1f14:	e5847308 	str	r7, [r4, #776]	; 0x308
 13c1f18:	e584730c 	str	r7, [r4, #780]	; 0x30c
 13c1f1c:	eb0003ec 	bl	0x13c2ed4
 13c1f20:	e5840300 	str	r0, [r4, #768]	; 0x300
 13c1f24:	e1a00004 	mov	r0, r4
 13c1f28:	e1a01006 	mov	r1, r6
 13c1f2c:	e1a02005 	mov	r2, r5
 13c1f30:	e5847320 	str	r7, [r4, #800]	; 0x320
 13c1f34:	e5847324 	str	r7, [r4, #804]	; 0x324
 13c1f38:	eb0003e5 	bl	0x13c2ed4
 13c1f3c:	e5840318 	str	r0, [r4, #792]	; 0x318
 13c1f40:	e1a00004 	mov	r0, r4
 13c1f44:	e1a01006 	mov	r1, r6
 13c1f48:	e1a02005 	mov	r2, r5
 13c1f4c:	e5847338 	str	r7, [r4, #824]	; 0x338
 13c1f50:	e584733c 	str	r7, [r4, #828]	; 0x33c
 13c1f54:	eb0003de 	bl	0x13c2ed4
 13c1f58:	e5840330 	str	r0, [r4, #816]	; 0x330
 13c1f5c:	e1a00004 	mov	r0, r4
 13c1f60:	e1a01006 	mov	r1, r6
 13c1f64:	e1a02005 	mov	r2, r5
 13c1f68:	e5847350 	str	r7, [r4, #848]	; 0x350
 13c1f6c:	e5847354 	str	r7, [r4, #852]	; 0x354
 13c1f70:	eb0003d7 	bl	0x13c2ed4
 13c1f74:	e5840348 	str	r0, [r4, #840]	; 0x348
 13c1f78:	e1a00004 	mov	r0, r4
 13c1f7c:	e1a01006 	mov	r1, r6
 13c1f80:	e1a02005 	mov	r2, r5
 13c1f84:	e5847368 	str	r7, [r4, #872]	; 0x368
 13c1f88:	e584736c 	str	r7, [r4, #876]	; 0x36c
 13c1f8c:	eb0003d0 	bl	0x13c2ed4
 13c1f90:	e5840360 	str	r0, [r4, #864]	; 0x360
 13c1f94:	e1a00004 	mov	r0, r4
 13c1f98:	e1a01006 	mov	r1, r6
 13c1f9c:	e1a02005 	mov	r2, r5
 13c1fa0:	e5847380 	str	r7, [r4, #896]	; 0x380
 13c1fa4:	e5847384 	str	r7, [r4, #900]	; 0x384
 13c1fa8:	eb0003c9 	bl	0x13c2ed4
 13c1fac:	e5840378 	str	r0, [r4, #888]	; 0x378
 13c1fb0:	e1a00004 	mov	r0, r4
 13c1fb4:	e1a01006 	mov	r1, r6
 13c1fb8:	e1a02005 	mov	r2, r5
 13c1fbc:	e5847398 	str	r7, [r4, #920]	; 0x398
 13c1fc0:	e584739c 	str	r7, [r4, #924]	; 0x39c
 13c1fc4:	eb0003c2 	bl	0x13c2ed4
 13c1fc8:	e5840390 	str	r0, [r4, #912]	; 0x390
 13c1fcc:	e1a00004 	mov	r0, r4
 13c1fd0:	e1a01006 	mov	r1, r6
 13c1fd4:	e1a02005 	mov	r2, r5
 13c1fd8:	e58473b0 	str	r7, [r4, #944]	; 0x3b0
 13c1fdc:	e58473b4 	str	r7, [r4, #948]	; 0x3b4
 13c1fe0:	eb0003bb 	bl	0x13c2ed4
 13c1fe4:	e58403a8 	str	r0, [r4, #936]	; 0x3a8
 13c1fe8:	e1a00004 	mov	r0, r4
 13c1fec:	e1a01006 	mov	r1, r6
 13c1ff0:	e1a02005 	mov	r2, r5
 13c1ff4:	e58473c8 	str	r7, [r4, #968]	; 0x3c8
 13c1ff8:	e58473cc 	str	r7, [r4, #972]	; 0x3cc
 13c1ffc:	eb0003b4 	bl	0x13c2ed4
 13c2000:	e58403c0 	str	r0, [r4, #960]	; 0x3c0
 13c2004:	e1a00004 	mov	r0, r4
 13c2008:	e1a01006 	mov	r1, r6
 13c200c:	e1a02005 	mov	r2, r5
 13c2010:	e58473e0 	str	r7, [r4, #992]	; 0x3e0
 13c2014:	e58473e4 	str	r7, [r4, #996]	; 0x3e4
 13c2018:	eb0003ad 	bl	0x13c2ed4
 13c201c:	e58403d8 	str	r0, [r4, #984]	; 0x3d8
 13c2020:	e1a00004 	mov	r0, r4
 13c2024:	e1a01006 	mov	r1, r6
 13c2028:	e1a02005 	mov	r2, r5
 13c202c:	e58473f8 	str	r7, [r4, #1016]	; 0x3f8
 13c2030:	e58473fc 	str	r7, [r4, #1020]	; 0x3fc
 13c2034:	eb0003a6 	bl	0x13c2ed4
 13c2038:	e58403f0 	str	r0, [r4, #1008]	; 0x3f0
 13c203c:	e1a00004 	mov	r0, r4
 13c2040:	e1a01006 	mov	r1, r6
 13c2044:	e1a02005 	mov	r2, r5
 13c2048:	e5847410 	str	r7, [r4, #1040]	; 0x410
 13c204c:	e5847414 	str	r7, [r4, #1044]	; 0x414
 13c2050:	eb00039f 	bl	0x13c2ed4
 13c2054:	e5840408 	str	r0, [r4, #1032]	; 0x408
 13c2058:	e1a00004 	mov	r0, r4
 13c205c:	e1a01006 	mov	r1, r6
 13c2060:	e1a02005 	mov	r2, r5
 13c2064:	e5847428 	str	r7, [r4, #1064]	; 0x428
 13c2068:	e584742c 	str	r7, [r4, #1068]	; 0x42c
 13c206c:	eb000398 	bl	0x13c2ed4
 13c2070:	e5840420 	str	r0, [r4, #1056]	; 0x420
 13c2074:	e8bd88f0 	pop	{r4, r5, r6, r7, fp, pc}
 13c2078:	e92d4800 	push	{fp, lr}
 13c207c:	e5d0311e 	ldrb	r3, [r0, #286]	; 0x11e
 13c2080:	e3e0e000 	mvn	lr, #0
 13c2084:	e3530000 	cmp	r3, #0
 13c2088:	1a000016 	bne	0x13c20e8
 13c208c:	e590c438 	ldr	ip, [r0, #1080]	; 0x438
 13c2090:	e590343c 	ldr	r3, [r0, #1084]	; 0x43c
 13c2094:	e3a0e000 	mov	lr, #0
 13c2098:	e15c0003 	cmp	ip, r3
 13c209c:	0a000011 	beq	0x13c20e8
 13c20a0:	e28c3001 	add	r3, ip, #1
 13c20a4:	e203300f 	and	r3, r3, #15
 13c20a8:	e0833083 	add	r3, r3, r3, lsl #1
 13c20ac:	e080c183 	add	ip, r0, r3, lsl #3
 13c20b0:	e59c32cc 	ldr	r3, [ip, #716]	; 0x2cc
 13c20b4:	e3530004 	cmp	r3, #4
 13c20b8:	1a000004 	bne	0x13c20d0
 13c20bc:	e3a01001 	mov	r1, #1
 13c20c0:	e3e0e000 	mvn	lr, #0
 13c20c4:	e5c0111e 	strb	r1, [r0, #286]	; 0x11e
 13c20c8:	e1a0000e 	mov	r0, lr
 13c20cc:	e8bd8800 	pop	{fp, pc}
 13c20d0:	e59c02b8 	ldr	r0, [ip, #696]	; 0x2b8
 13c20d4:	e5810000 	str	r0, [r1]
 13c20d8:	e59c02c0 	ldr	r0, [ip, #704]	; 0x2c0
 13c20dc:	e59c12c4 	ldr	r1, [ip, #708]	; 0x2c4
 13c20e0:	e1c200f0 	strd	r0, [r2]
 13c20e4:	e59ce2c8 	ldr	lr, [ip, #712]	; 0x2c8
 13c20e8:	e1a0000e 	mov	r0, lr
 13c20ec:	e8bd8800 	pop	{fp, pc}
 13c20f0:	f57ff05b 	dmb	ish
 13c20f4:	e5901438 	ldr	r1, [r0, #1080]	; 0x438
 13c20f8:	e2811001 	add	r1, r1, #1
 13c20fc:	e201100f 	and	r1, r1, #15
 13c2100:	e5801438 	str	r1, [r0, #1080]	; 0x438
 13c2104:	e2800d11 	add	r0, r0, #1088	; 0x440
 13c2108:	e1901e9f 	ldaex	r1, [r0]
 13c210c:	e2411001 	sub	r1, r1, #1
 13c2110:	e1802e91 	stlex	r2, r1, [r0]
 13c2114:	e3520000 	cmp	r2, #0
 13c2118:	1afffffa 	bne	0x13c2108
 13c211c:	e12fff1e 	bx	lr
 13c2120:	e5901438 	ldr	r1, [r0, #1080]	; 0x438
 13c2124:	e590243c 	ldr	r2, [r0, #1084]	; 0x43c
 13c2128:	e3a00000 	mov	r0, #0
 13c212c:	e1510002 	cmp	r1, r2
 13c2130:	13000001 	movwne	r0, #1
 13c2134:	e12fff1e 	bx	lr
 13c2138:	e59012a8 	ldr	r1, [r0, #680]	; 0x2a8
 13c213c:	e59022ac 	ldr	r2, [r0, #684]	; 0x2ac
 13c2140:	e3a00000 	mov	r0, #0
 13c2144:	e1510002 	cmp	r1, r2
 13c2148:	13000001 	movwne	r0, #1
 13c214c:	e12fff1e 	bx	lr
 13c2150:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c215c
 13c2154:	e08f0000 	add	r0, pc, r0
 13c2158:	e12fff1e 	bx	lr
 13c215c:	001ce9f1 			; <UNDEFINED> instruction: 0x001ce9f1
 13c2160:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c216c
 13c2164:	e08f0000 	add	r0, pc, r0
 13c2168:	e12fff1e 	bx	lr
 13c216c:	001ce9e7 	andseq	lr, ip, r7, ror #19
 13c2170:	e92d4010 	push	{r4, lr}
 13c2174:	e1a04000 	mov	r4, r0
 13c2178:	e59412b8 	ldr	r1, [r4, #696]	; 0x2b8
 13c217c:	eb0003a5 	bl	0x13c3018
 13c2180:	e59412d0 	ldr	r1, [r4, #720]	; 0x2d0
 13c2184:	e1a00004 	mov	r0, r4
 13c2188:	eb0003a2 	bl	0x13c3018
 13c218c:	e59412e8 	ldr	r1, [r4, #744]	; 0x2e8
 13c2190:	e1a00004 	mov	r0, r4
 13c2194:	eb00039f 	bl	0x13c3018
 13c2198:	e5941300 	ldr	r1, [r4, #768]	; 0x300
 13c219c:	e1a00004 	mov	r0, r4
 13c21a0:	eb00039c 	bl	0x13c3018
 13c21a4:	e5941318 	ldr	r1, [r4, #792]	; 0x318
 13c21a8:	e1a00004 	mov	r0, r4
 13c21ac:	eb000399 	bl	0x13c3018
 13c21b0:	e5941330 	ldr	r1, [r4, #816]	; 0x330
 13c21b4:	e1a00004 	mov	r0, r4
 13c21b8:	eb000396 	bl	0x13c3018
 13c21bc:	e5941348 	ldr	r1, [r4, #840]	; 0x348
 13c21c0:	e1a00004 	mov	r0, r4
 13c21c4:	eb000393 	bl	0x13c3018
 13c21c8:	e5941360 	ldr	r1, [r4, #864]	; 0x360
 13c21cc:	e1a00004 	mov	r0, r4
 13c21d0:	eb000390 	bl	0x13c3018
 13c21d4:	e5941378 	ldr	r1, [r4, #888]	; 0x378
 13c21d8:	e1a00004 	mov	r0, r4
 13c21dc:	eb00038d 	bl	0x13c3018
 13c21e0:	e5941390 	ldr	r1, [r4, #912]	; 0x390
 13c21e4:	e1a00004 	mov	r0, r4
 13c21e8:	eb00038a 	bl	0x13c3018
 13c21ec:	e59413a8 	ldr	r1, [r4, #936]	; 0x3a8
 13c21f0:	e1a00004 	mov	r0, r4
 13c21f4:	eb000387 	bl	0x13c3018
 13c21f8:	e59413c0 	ldr	r1, [r4, #960]	; 0x3c0
 13c21fc:	e1a00004 	mov	r0, r4
 13c2200:	eb000384 	bl	0x13c3018
 13c2204:	e59413d8 	ldr	r1, [r4, #984]	; 0x3d8
 13c2208:	e1a00004 	mov	r0, r4
 13c220c:	eb000381 	bl	0x13c3018
 13c2210:	e59413f0 	ldr	r1, [r4, #1008]	; 0x3f0
 13c2214:	e1a00004 	mov	r0, r4
 13c2218:	eb00037e 	bl	0x13c3018
 13c221c:	e5941408 	ldr	r1, [r4, #1032]	; 0x408
 13c2220:	e1a00004 	mov	r0, r4
 13c2224:	eb00037b 	bl	0x13c3018
 13c2228:	e5941420 	ldr	r1, [r4, #1056]	; 0x420
 13c222c:	e1a00004 	mov	r0, r4
 13c2230:	e8bd4010 	pop	{r4, lr}
 13c2234:	ea000377 	b	0x13c3018
 13c2238:	e92d4bf0 	push	{r4, r5, r6, r7, r8, r9, fp, lr}
 13c223c:	e24dd028 	sub	sp, sp, #40	; 0x28
 13c2240:	e1a04000 	mov	r4, r0
 13c2244:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c2248:	e59412ac 	ldr	r1, [r4, #684]	; 0x2ac
 13c224c:	e1500001 	cmp	r0, r1
 13c2250:	0a000054 	beq	0x13c23a8
 13c2254:	e3005900 	movw	r5, #2304	; 0x900
 13c2258:	e340503d 	movt	r5, #61	; 0x3d
 13c225c:	e594143c 	ldr	r1, [r4, #1084]	; 0x43c
 13c2260:	e5940438 	ldr	r0, [r4, #1080]	; 0x438
 13c2264:	e2811001 	add	r1, r1, #1
 13c2268:	e201100f 	and	r1, r1, #15
 13c226c:	e1500001 	cmp	r0, r1
 13c2270:	1a000006 	bne	0x13c2290
 13c2274:	e1a00005 	mov	r0, r5
 13c2278:	e3a01000 	mov	r1, #0
 13c227c:	eb00b6cd 	bl	0x13efdb8
 13c2280:	e5d4011c 	ldrb	r0, [r4, #284]	; 0x11c
 13c2284:	e3500000 	cmp	r0, #0
 13c2288:	0afffff3 	beq	0x13c225c
 13c228c:	ea000045 	b	0x13c23a8
 13c2290:	e1a0000d 	mov	r0, sp
 13c2294:	eb00bde1 	bl	0x13f1a20
 13c2298:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c229c:	e594143c 	ldr	r1, [r4, #1084]	; 0x43c
 13c22a0:	e2800001 	add	r0, r0, #1
 13c22a4:	e2811001 	add	r1, r1, #1
 13c22a8:	e200000f 	and	r0, r0, #15
 13c22ac:	e201900f 	and	r9, r1, #15
 13c22b0:	e0800080 	add	r0, r0, r0, lsl #1
 13c22b4:	e0840180 	add	r0, r4, r0, lsl #3
 13c22b8:	e5907138 	ldr	r7, [r0, #312]	; 0x138
 13c22bc:	e5905128 	ldr	r5, [r0, #296]	; 0x128
 13c22c0:	e3570004 	cmp	r7, #4
 13c22c4:	0a000017 	beq	0x13c2328
 13c22c8:	e0891089 	add	r1, r9, r9, lsl #1
 13c22cc:	e1a0800d 	mov	r8, sp
 13c22d0:	e0846181 	add	r6, r4, r1, lsl #3
 13c22d4:	e5901130 	ldr	r1, [r0, #304]	; 0x130
 13c22d8:	e5900134 	ldr	r0, [r0, #308]	; 0x134
 13c22dc:	e58612c0 	str	r1, [r6, #704]	; 0x2c0
 13c22e0:	e58602c4 	str	r0, [r6, #708]	; 0x2c4
 13c22e4:	e1a00008 	mov	r0, r8
 13c22e8:	e59612b8 	ldr	r1, [r6, #696]	; 0x2b8
 13c22ec:	e5942120 	ldr	r2, [r4, #288]	; 0x120
 13c22f0:	eb00bdcd 	bl	0x13f1a2c
 13c22f4:	e5942120 	ldr	r2, [r4, #288]	; 0x120
 13c22f8:	e1a00008 	mov	r0, r8
 13c22fc:	e3a01000 	mov	r1, #0
 13c2300:	eb00bdcc 	bl	0x13f1a38
 13c2304:	e5940018 	ldr	r0, [r4, #24]
 13c2308:	e1a02008 	mov	r2, r8
 13c230c:	e5901000 	ldr	r1, [r0]
 13c2310:	e5913034 	ldr	r3, [r1, #52]	; 0x34
 13c2314:	e1a01005 	mov	r1, r5
 13c2318:	e12fff33 	blx	r3
 13c231c:	e1a00008 	mov	r0, r8
 13c2320:	eb00bdc7 	bl	0x13f1a44
 13c2324:	e58602c8 	str	r0, [r6, #712]	; 0x2c8
 13c2328:	e5940018 	ldr	r0, [r4, #24]
 13c232c:	e5901000 	ldr	r1, [r0]
 13c2330:	e591203c 	ldr	r2, [r1, #60]	; 0x3c
 13c2334:	e1a01005 	mov	r1, r5
 13c2338:	e12fff32 	blx	r2
 13c233c:	e0890089 	add	r0, r9, r9, lsl #1
 13c2340:	e0840180 	add	r0, r4, r0, lsl #3
 13c2344:	e58072cc 	str	r7, [r0, #716]	; 0x2cc
 13c2348:	f57ff05b 	dmb	ish
 13c234c:	e594043c 	ldr	r0, [r4, #1084]	; 0x43c
 13c2350:	e2800001 	add	r0, r0, #1
 13c2354:	e200000f 	and	r0, r0, #15
 13c2358:	e584043c 	str	r0, [r4, #1084]	; 0x43c
 13c235c:	e2840d11 	add	r0, r4, #1088	; 0x440
 13c2360:	e1901e9f 	ldaex	r1, [r0]
 13c2364:	e2811001 	add	r1, r1, #1
 13c2368:	e1802e91 	stlex	r2, r1, [r0]
 13c236c:	e3520000 	cmp	r2, #0
 13c2370:	1afffffa 	bne	0x13c2360
 13c2374:	f57ff05b 	dmb	ish
 13c2378:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c237c:	e2800001 	add	r0, r0, #1
 13c2380:	e200000f 	and	r0, r0, #15
 13c2384:	e58402a8 	str	r0, [r4, #680]	; 0x2a8
 13c2388:	e2840e2b 	add	r0, r4, #688	; 0x2b0
 13c238c:	e1901e9f 	ldaex	r1, [r0]
 13c2390:	e2411001 	sub	r1, r1, #1
 13c2394:	e1802e91 	stlex	r2, r1, [r0]
 13c2398:	e3520000 	cmp	r2, #0
 13c239c:	1afffffa 	bne	0x13c238c
 13c23a0:	e1a0000d 	mov	r0, sp
 13c23a4:	eb00bda9 	bl	0x13f1a50
 13c23a8:	e28dd028 	add	sp, sp, #40	; 0x28
 13c23ac:	e8bd8bf0 	pop	{r4, r5, r6, r7, r8, r9, fp, pc}
 13c23b0:	e92d4010 	push	{r4, lr}
 13c23b4:	e1a04000 	mov	r4, r0
 13c23b8:	e59f001c 	ldr	r0, [pc, #28]	; 0x13c23dc
 13c23bc:	e79f0000 	ldr	r0, [pc, r0]
 13c23c0:	e2801008 	add	r1, r0, #8
 13c23c4:	e1a00004 	mov	r0, r4
 13c23c8:	e4801114 	str	r1, [r0], #276	; 0x114
 13c23cc:	e3a01f83 	mov	r1, #524	; 0x20c
 13c23d0:	eb00b669 	bl	0x13efd7c
 13c23d4:	e1a00004 	mov	r0, r4
 13c23d8:	e8bd8010 	pop	{r4, pc}
 13c23dc:	0048641c 	subeq	r6, r8, ip, lsl r4
 13c23e0:	e12fff1e 	bx	lr
 13c23e4:	eacfb3f6 	b	0x7af3c4
 13c23e8:	e5801008 	str	r1, [r0, #8]
 13c23ec:	e12fff1e 	bx	lr
 13c23f0:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
 13c23f4:	e24dd004 	sub	sp, sp, #4
 13c23f8:	e1a05000 	mov	r5, r0
 13c23fc:	e3e00000 	mvn	r0, #0
 13c2400:	e3a04000 	mov	r4, #0
 13c2404:	e1a07001 	mov	r7, r1
 13c2408:	e5850320 	str	r0, [r5, #800]	; 0x320
 13c240c:	e5854010 	str	r4, [r5, #16]
 13c2410:	e5854008 	str	r4, [r5, #8]
 13c2414:	e5c54324 	strb	r4, [r5, #804]	; 0x324
 13c2418:	e5c54325 	strb	r4, [r5, #805]	; 0x325
 13c241c:	e5852004 	str	r2, [r5, #4]
 13c2420:	e585300c 	str	r3, [r5, #12]
 13c2424:	e5930000 	ldr	r0, [r3]
 13c2428:	e5901008 	ldr	r1, [r0, #8]
 13c242c:	e1a00003 	mov	r0, r3
 13c2430:	e12fff31 	blx	r1
 13c2434:	e5854314 	str	r4, [r5, #788]	; 0x314
 13c2438:	e5854318 	str	r4, [r5, #792]	; 0x318
 13c243c:	e585431c 	str	r4, [r5, #796]	; 0x31c
 13c2440:	e2854024 	add	r4, r5, #36	; 0x24
 13c2444:	e3a01000 	mov	r1, #0
 13c2448:	e3a02000 	mov	r2, #0
 13c244c:	e1a00004 	mov	r0, r4
 13c2450:	eb00b9d9 	bl	0x13f0bbc
 13c2454:	e285a060 	add	sl, r5, #96	; 0x60
 13c2458:	e3a01000 	mov	r1, #0
 13c245c:	e3a02000 	mov	r2, #0
 13c2460:	e1a0000a 	mov	r0, sl
 13c2464:	eb00b9d4 	bl	0x13f0bbc
 13c2468:	e285b09c 	add	fp, r5, #156	; 0x9c
 13c246c:	e3a01000 	mov	r1, #0
 13c2470:	e3a02000 	mov	r2, #0
 13c2474:	e1a0000b 	mov	r0, fp
 13c2478:	eb00b9cf 	bl	0x13f0bbc
 13c247c:	e28580d8 	add	r8, r5, #216	; 0xd8
 13c2480:	e3a01000 	mov	r1, #0
 13c2484:	e3a02000 	mov	r2, #0
 13c2488:	e1a00008 	mov	r0, r8
 13c248c:	eb00b9ca 	bl	0x13f0bbc
 13c2490:	e2859040 	add	r9, r5, #64	; 0x40
 13c2494:	e1a01004 	mov	r1, r4
 13c2498:	e1a00009 	mov	r0, r9
 13c249c:	eb00b9c9 	bl	0x13f0bc8
 13c24a0:	e285407c 	add	r4, r5, #124	; 0x7c
 13c24a4:	e1a0100a 	mov	r1, sl
 13c24a8:	e1a00004 	mov	r0, r4
 13c24ac:	eb00b9c5 	bl	0x13f0bc8
 13c24b0:	e28560b8 	add	r6, r5, #184	; 0xb8
 13c24b4:	e1a0100b 	mov	r1, fp
 13c24b8:	e1a00006 	mov	r0, r6
 13c24bc:	eb00b9c1 	bl	0x13f0bc8
 13c24c0:	e28550f4 	add	r5, r5, #244	; 0xf4
 13c24c4:	e1a01008 	mov	r1, r8
 13c24c8:	e1a00005 	mov	r0, r5
 13c24cc:	eb00b9bd 	bl	0x13f0bc8
 13c24d0:	e1a00007 	mov	r0, r7
 13c24d4:	e1a01009 	mov	r1, r9
 13c24d8:	eb00b9c0 	bl	0x13f0be0
 13c24dc:	e1a00007 	mov	r0, r7
 13c24e0:	e1a01004 	mov	r1, r4
 13c24e4:	eb00b9bd 	bl	0x13f0be0
 13c24e8:	e1a00007 	mov	r0, r7
 13c24ec:	e1a01006 	mov	r1, r6
 13c24f0:	eb00b9ba 	bl	0x13f0be0
 13c24f4:	e1a00007 	mov	r0, r7
 13c24f8:	e1a01005 	mov	r1, r5
 13c24fc:	e28dd004 	add	sp, sp, #4
 13c2500:	e8bd4ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
 13c2504:	ea00b9b5 	b	0x13f0be0
 13c2508:	e92d41f0 	push	{r4, r5, r6, r7, r8, lr}
 13c250c:	e1a04000 	mov	r4, r0
 13c2510:	e2848040 	add	r8, r4, #64	; 0x40
 13c2514:	e1a00008 	mov	r0, r8
 13c2518:	eb00b995 	bl	0x13f0b74
 13c251c:	e284607c 	add	r6, r4, #124	; 0x7c
 13c2520:	e1a00006 	mov	r0, r6
 13c2524:	eb00b992 	bl	0x13f0b74
 13c2528:	e28470b8 	add	r7, r4, #184	; 0xb8
 13c252c:	e1a00007 	mov	r0, r7
 13c2530:	eb00b98f 	bl	0x13f0b74
 13c2534:	e28450f4 	add	r5, r4, #244	; 0xf4
 13c2538:	e1a00005 	mov	r0, r5
 13c253c:	eb00b98c 	bl	0x13f0b74
 13c2540:	e2840024 	add	r0, r4, #36	; 0x24
 13c2544:	eb00b98d 	bl	0x13f0b80
 13c2548:	e2840060 	add	r0, r4, #96	; 0x60
 13c254c:	eb00b98b 	bl	0x13f0b80
 13c2550:	e284009c 	add	r0, r4, #156	; 0x9c
 13c2554:	eb00b989 	bl	0x13f0b80
 13c2558:	e28400d8 	add	r0, r4, #216	; 0xd8
 13c255c:	eb00b987 	bl	0x13f0b80
 13c2560:	e1a00008 	mov	r0, r8
 13c2564:	eb00b988 	bl	0x13f0b8c
 13c2568:	e1a00006 	mov	r0, r6
 13c256c:	eb00b986 	bl	0x13f0b8c
 13c2570:	e1a00007 	mov	r0, r7
 13c2574:	eb00b984 	bl	0x13f0b8c
 13c2578:	e1a00005 	mov	r0, r5
 13c257c:	eb00b982 	bl	0x13f0b8c
 13c2580:	e3a05000 	mov	r5, #0
 13c2584:	e5845004 	str	r5, [r4, #4]
 13c2588:	e5845008 	str	r5, [r4, #8]
 13c258c:	e594000c 	ldr	r0, [r4, #12]
 13c2590:	e3500000 	cmp	r0, #0
 13c2594:	0a000003 	beq	0x13c25a8
 13c2598:	e5901000 	ldr	r1, [r0]
 13c259c:	e591100c 	ldr	r1, [r1, #12]
 13c25a0:	e12fff31 	blx	r1
 13c25a4:	e584500c 	str	r5, [r4, #12]
 13c25a8:	e5940010 	ldr	r0, [r4, #16]
 13c25ac:	e3500000 	cmp	r0, #0
 13c25b0:	0a00000a 	beq	0x13c25e0
 13c25b4:	e5901000 	ldr	r1, [r0]
 13c25b8:	e5911020 	ldr	r1, [r1, #32]
 13c25bc:	e12fff31 	blx	r1
 13c25c0:	e5940010 	ldr	r0, [r4, #16]
 13c25c4:	e3500000 	cmp	r0, #0
 13c25c8:	0a000002 	beq	0x13c25d8
 13c25cc:	e5901000 	ldr	r1, [r0]
 13c25d0:	e5911004 	ldr	r1, [r1, #4]
 13c25d4:	e12fff31 	blx	r1
 13c25d8:	e3a00000 	mov	r0, #0
 13c25dc:	e5840010 	str	r0, [r4, #16]
 13c25e0:	e8bd81f0 	pop	{r4, r5, r6, r7, r8, pc}
 13c25e4:	e92d4010 	push	{r4, lr}
 13c25e8:	e1a04000 	mov	r4, r0
 13c25ec:	e2840040 	add	r0, r4, #64	; 0x40
 13c25f0:	e1500001 	cmp	r0, r1
 13c25f4:	0a00000d 	beq	0x13c2630
 13c25f8:	e284007c 	add	r0, r4, #124	; 0x7c
 13c25fc:	e1500001 	cmp	r0, r1
 13c2600:	0a000010 	beq	0x13c2648
 13c2604:	e28400b8 	add	r0, r4, #184	; 0xb8
 13c2608:	e1500001 	cmp	r0, r1
 13c260c:	0a000013 	beq	0x13c2660
 13c2610:	e28420f4 	add	r2, r4, #244	; 0xf4
 13c2614:	e3a00000 	mov	r0, #0
 13c2618:	e1520001 	cmp	r2, r1
 13c261c:	18bd8010 	popne	{r4, pc}
 13c2620:	e28400d8 	add	r0, r4, #216	; 0xd8
 13c2624:	eb00b976 	bl	0x13f0c04
 13c2628:	e3a00001 	mov	r0, #1
 13c262c:	e8bd8010 	pop	{r4, pc}
 13c2630:	e2840024 	add	r0, r4, #36	; 0x24
 13c2634:	eb00b972 	bl	0x13f0c04
 13c2638:	e1a00004 	mov	r0, r4
 13c263c:	eb00000f 	bl	0x13c2680
 13c2640:	e3a00001 	mov	r0, #1
 13c2644:	e8bd8010 	pop	{r4, pc}
 13c2648:	e2840060 	add	r0, r4, #96	; 0x60
 13c264c:	eb00b96c 	bl	0x13f0c04
 13c2650:	e1a00004 	mov	r0, r4
 13c2654:	eb000077 	bl	0x13c2838
 13c2658:	e3a00001 	mov	r0, #1
 13c265c:	e8bd8010 	pop	{r4, pc}
 13c2660:	e284009c 	add	r0, r4, #156	; 0x9c
 13c2664:	eb00b966 	bl	0x13f0c04
 13c2668:	e5940000 	ldr	r0, [r4]
 13c266c:	e5901018 	ldr	r1, [r0, #24]
 13c2670:	e1a00004 	mov	r0, r4
 13c2674:	e12fff31 	blx	r1
 13c2678:	e3a00001 	mov	r0, #1
 13c267c:	e8bd8010 	pop	{r4, pc}
 13c2680:	e92d4bf0 	push	{r4, r5, r6, r7, r8, r9, fp, lr}
 13c2684:	e24dd038 	sub	sp, sp, #56	; 0x38
 13c2688:	e1a04000 	mov	r4, r0
 13c268c:	e28d0010 	add	r0, sp, #16
 13c2690:	eb00bce2 	bl	0x13f1a20
 13c2694:	e3e00000 	mvn	r0, #0
 13c2698:	e28d2008 	add	r2, sp, #8
 13c269c:	e58d000c 	str	r0, [sp, #12]
 13c26a0:	e3a00000 	mov	r0, #0
 13c26a4:	e58d0008 	str	r0, [sp, #8]
 13c26a8:	e5940010 	ldr	r0, [r4, #16]
 13c26ac:	e5901000 	ldr	r1, [r0]
 13c26b0:	e5913024 	ldr	r3, [r1, #36]	; 0x24
 13c26b4:	e28d100c 	add	r1, sp, #12
 13c26b8:	e12fff33 	blx	r3
 13c26bc:	e3500000 	cmp	r0, #0
 13c26c0:	1a000058 	bne	0x13c2828
 13c26c4:	e5940318 	ldr	r0, [r4, #792]	; 0x318
 13c26c8:	e5941314 	ldr	r1, [r4, #788]	; 0x314
 13c26cc:	e2800001 	add	r0, r0, #1
 13c26d0:	e200007f 	and	r0, r0, #127	; 0x7f
 13c26d4:	e1510000 	cmp	r1, r0
 13c26d8:	0a00000d 	beq	0x13c2714
 13c26dc:	e59d100c 	ldr	r1, [sp, #12]
 13c26e0:	e0840100 	add	r0, r4, r0, lsl #2
 13c26e4:	e5801114 	str	r1, [r0, #276]	; 0x114
 13c26e8:	f57ff05b 	dmb	ish
 13c26ec:	e5940318 	ldr	r0, [r4, #792]	; 0x318
 13c26f0:	e2800001 	add	r0, r0, #1
 13c26f4:	e200007f 	and	r0, r0, #127	; 0x7f
 13c26f8:	e5840318 	str	r0, [r4, #792]	; 0x318
 13c26fc:	e2840fc7 	add	r0, r4, #796	; 0x31c
 13c2700:	e1901e9f 	ldaex	r1, [r0]
 13c2704:	e2811001 	add	r1, r1, #1
 13c2708:	e1802e91 	stlex	r2, r1, [r0]
 13c270c:	e3520000 	cmp	r2, #0
 13c2710:	1afffffa 	bne	0x13c2700
 13c2714:	e5940004 	ldr	r0, [r4, #4]
 13c2718:	e3a01001 	mov	r1, #1
 13c271c:	eb00bc6e 	bl	0x13f18dc
 13c2720:	e3500000 	cmp	r0, #0
 13c2724:	1a000009 	bne	0x13c2750
 13c2728:	e3045240 	movw	r5, #16960	; 0x4240
 13c272c:	e340500f 	movt	r5, #15
 13c2730:	e1a00005 	mov	r0, r5
 13c2734:	e3a01000 	mov	r1, #0
 13c2738:	eb00b59e 	bl	0x13efdb8
 13c273c:	e5940004 	ldr	r0, [r4, #4]
 13c2740:	e3a01001 	mov	r1, #1
 13c2744:	eb00bc64 	bl	0x13f18dc
 13c2748:	e3500001 	cmp	r0, #1
 13c274c:	1afffff7 	bne	0x13c2730
 13c2750:	e59d0008 	ldr	r0, [sp, #8]
 13c2754:	e3a05000 	mov	r5, #0
 13c2758:	e58d5004 	str	r5, [sp, #4]
 13c275c:	e3500001 	cmp	r0, #1
 13c2760:	ba000030 	blt	0x13c2828
 13c2764:	e3047240 	movw	r7, #16960	; 0x4240
 13c2768:	e2846fc7 	add	r6, r4, #796	; 0x31c
 13c276c:	e28d800c 	add	r8, sp, #12
 13c2770:	e28d9004 	add	r9, sp, #4
 13c2774:	e340700f 	movt	r7, #15
 13c2778:	e5940010 	ldr	r0, [r4, #16]
 13c277c:	e1a02009 	mov	r2, r9
 13c2780:	e5901000 	ldr	r1, [r0]
 13c2784:	e5913024 	ldr	r3, [r1, #36]	; 0x24
 13c2788:	e1a01008 	mov	r1, r8
 13c278c:	e12fff33 	blx	r3
 13c2790:	e3500000 	cmp	r0, #0
 13c2794:	1a00001f 	bne	0x13c2818
 13c2798:	e5940318 	ldr	r0, [r4, #792]	; 0x318
 13c279c:	e5941314 	ldr	r1, [r4, #788]	; 0x314
 13c27a0:	e2800001 	add	r0, r0, #1
 13c27a4:	e200007f 	and	r0, r0, #127	; 0x7f
 13c27a8:	e1510000 	cmp	r1, r0
 13c27ac:	0a00000c 	beq	0x13c27e4
 13c27b0:	e59d100c 	ldr	r1, [sp, #12]
 13c27b4:	e0840100 	add	r0, r4, r0, lsl #2
 13c27b8:	e5801114 	str	r1, [r0, #276]	; 0x114
 13c27bc:	f57ff05b 	dmb	ish
 13c27c0:	e5940318 	ldr	r0, [r4, #792]	; 0x318
 13c27c4:	e2800001 	add	r0, r0, #1
 13c27c8:	e200007f 	and	r0, r0, #127	; 0x7f
 13c27cc:	e5840318 	str	r0, [r4, #792]	; 0x318
 13c27d0:	e1960e9f 	ldaex	r0, [r6]
 13c27d4:	e2800001 	add	r0, r0, #1
 13c27d8:	e1861e90 	stlex	r1, r0, [r6]
 13c27dc:	e3510000 	cmp	r1, #0
 13c27e0:	1afffffa 	bne	0x13c27d0
 13c27e4:	e5940004 	ldr	r0, [r4, #4]
 13c27e8:	e3a01001 	mov	r1, #1
 13c27ec:	eb00bc3a 	bl	0x13f18dc
 13c27f0:	e3500000 	cmp	r0, #0
 13c27f4:	1a000007 	bne	0x13c2818
 13c27f8:	e1a00007 	mov	r0, r7
 13c27fc:	e3a01000 	mov	r1, #0
 13c2800:	eb00b56c 	bl	0x13efdb8
 13c2804:	e5940004 	ldr	r0, [r4, #4]
 13c2808:	e3a01001 	mov	r1, #1
 13c280c:	eb00bc32 	bl	0x13f18dc
 13c2810:	e3500001 	cmp	r0, #1
 13c2814:	1afffff7 	bne	0x13c27f8
 13c2818:	e59d0008 	ldr	r0, [sp, #8]
 13c281c:	e2855001 	add	r5, r5, #1
 13c2820:	e1550000 	cmp	r5, r0
 13c2824:	baffffd3 	blt	0x13c2778
 13c2828:	e28d0010 	add	r0, sp, #16
 13c282c:	eb00bc87 	bl	0x13f1a50
 13c2830:	e28dd038 	add	sp, sp, #56	; 0x38
 13c2834:	e8bd8bf0 	pop	{r4, r5, r6, r7, r8, r9, fp, pc}
 13c2838:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
 13c283c:	e24dd044 	sub	sp, sp, #68	; 0x44
 13c2840:	e1a04000 	mov	r4, r0
 13c2844:	e3e00000 	mvn	r0, #0
 13c2848:	e58d0040 	str	r0, [sp, #64]	; 0x40
 13c284c:	e3a00000 	mov	r0, #0
 13c2850:	e58d003c 	str	r0, [sp, #60]	; 0x3c
 13c2854:	e58d0038 	str	r0, [sp, #56]	; 0x38
 13c2858:	e58d0034 	str	r0, [sp, #52]	; 0x34
 13c285c:	e58d0030 	str	r0, [sp, #48]	; 0x30
 13c2860:	e28d0008 	add	r0, sp, #8
 13c2864:	eb00bc6d 	bl	0x13f1a20
 13c2868:	e5940010 	ldr	r0, [r4, #16]
 13c286c:	e28d2038 	add	r2, sp, #56	; 0x38
 13c2870:	e28d3034 	add	r3, sp, #52	; 0x34
 13c2874:	e5901000 	ldr	r1, [r0]
 13c2878:	e5917030 	ldr	r7, [r1, #48]	; 0x30
 13c287c:	e28d1030 	add	r1, sp, #48	; 0x30
 13c2880:	e58d1000 	str	r1, [sp]
 13c2884:	e28d1040 	add	r1, sp, #64	; 0x40
 13c2888:	e12fff37 	blx	r7
 13c288c:	e3500000 	cmp	r0, #0
 13c2890:	1a000030 	bne	0x13c2958
 13c2894:	e594000c 	ldr	r0, [r4, #12]
 13c2898:	e59d2038 	ldr	r2, [sp, #56]	; 0x38
 13c289c:	e59d303c 	ldr	r3, [sp, #60]	; 0x3c
 13c28a0:	e59d6034 	ldr	r6, [sp, #52]	; 0x34
 13c28a4:	e5901000 	ldr	r1, [r0]
 13c28a8:	e5917018 	ldr	r7, [r1, #24]
 13c28ac:	e59d1040 	ldr	r1, [sp, #64]	; 0x40
 13c28b0:	e58d6000 	str	r6, [sp]
 13c28b4:	e12fff37 	blx	r7
 13c28b8:	e59d0034 	ldr	r0, [sp, #52]	; 0x34
 13c28bc:	e3a05000 	mov	r5, #0
 13c28c0:	e3500004 	cmp	r0, #4
 13c28c4:	03a00001 	moveq	r0, #1
 13c28c8:	05c40324 	strbeq	r0, [r4, #804]	; 0x324
 13c28cc:	e58d5004 	str	r5, [sp, #4]
 13c28d0:	e59d0030 	ldr	r0, [sp, #48]	; 0x30
 13c28d4:	e3500001 	cmp	r0, #1
 13c28d8:	ba00001e 	blt	0x13c2958
 13c28dc:	e28d9004 	add	r9, sp, #4
 13c28e0:	e28d8040 	add	r8, sp, #64	; 0x40
 13c28e4:	e28db038 	add	fp, sp, #56	; 0x38
 13c28e8:	e28da034 	add	sl, sp, #52	; 0x34
 13c28ec:	e5940010 	ldr	r0, [r4, #16]
 13c28f0:	e1a0200b 	mov	r2, fp
 13c28f4:	e1a0300a 	mov	r3, sl
 13c28f8:	e5901000 	ldr	r1, [r0]
 13c28fc:	e5916030 	ldr	r6, [r1, #48]	; 0x30
 13c2900:	e1a01008 	mov	r1, r8
 13c2904:	e58d9000 	str	r9, [sp]
 13c2908:	e12fff36 	blx	r6
 13c290c:	e3500000 	cmp	r0, #0
 13c2910:	1a00000c 	bne	0x13c2948
 13c2914:	e594000c 	ldr	r0, [r4, #12]
 13c2918:	e59d2038 	ldr	r2, [sp, #56]	; 0x38
 13c291c:	e59d303c 	ldr	r3, [sp, #60]	; 0x3c
 13c2920:	e59d7034 	ldr	r7, [sp, #52]	; 0x34
 13c2924:	e5901000 	ldr	r1, [r0]
 13c2928:	e5916018 	ldr	r6, [r1, #24]
 13c292c:	e59d1040 	ldr	r1, [sp, #64]	; 0x40
 13c2930:	e58d7000 	str	r7, [sp]
 13c2934:	e12fff36 	blx	r6
 13c2938:	e59d0034 	ldr	r0, [sp, #52]	; 0x34
 13c293c:	e3500004 	cmp	r0, #4
 13c2940:	03a00001 	moveq	r0, #1
 13c2944:	05c40324 	strbeq	r0, [r4, #804]	; 0x324
 13c2948:	e59d0030 	ldr	r0, [sp, #48]	; 0x30
 13c294c:	e2855001 	add	r5, r5, #1
 13c2950:	e1550000 	cmp	r5, r0
 13c2954:	baffffe4 	blt	0x13c28ec
 13c2958:	e28d0008 	add	r0, sp, #8
 13c295c:	eb00bc3b 	bl	0x13f1a50
 13c2960:	e28dd044 	add	sp, sp, #68	; 0x44
 13c2964:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
 13c2968:	e92d4010 	push	{r4, lr}
 13c296c:	e1a04000 	mov	r4, r0
 13c2970:	e5940010 	ldr	r0, [r4, #16]
 13c2974:	e3500000 	cmp	r0, #0
 13c2978:	0a000006 	beq	0x13c2998
 13c297c:	e5901000 	ldr	r1, [r0]
 13c2980:	e5911018 	ldr	r1, [r1, #24]
 13c2984:	e12fff31 	blx	r1
 13c2988:	e5940010 	ldr	r0, [r4, #16]
 13c298c:	e5901000 	ldr	r1, [r0]
 13c2990:	e5911020 	ldr	r1, [r1, #32]
 13c2994:	e12fff31 	blx	r1
 13c2998:	e594000c 	ldr	r0, [r4, #12]
 13c299c:	e3500000 	cmp	r0, #0
 13c29a0:	08bd8010 	popeq	{r4, pc}
 13c29a4:	e5901000 	ldr	r1, [r0]
 13c29a8:	e5911010 	ldr	r1, [r1, #16]
 13c29ac:	e12fff31 	blx	r1
 13c29b0:	e594000c 	ldr	r0, [r4, #12]
 13c29b4:	e5901000 	ldr	r1, [r0]
