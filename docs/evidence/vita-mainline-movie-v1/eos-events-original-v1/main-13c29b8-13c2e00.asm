
docs/evidence/vita-mainline-movie-v1/eos-events-original-v1/main-13c29b8-13c2e00.bin:     file format binary


Disassembly of section .data:

013c29b8 <.data>:
 13c29b8:	e5911014 	ldr	r1, [r1, #20]
 13c29bc:	e8bd4010 	pop	{r4, lr}
 13c29c0:	e12fff11 	bx	r1
 13c29c4:	e5900010 	ldr	r0, [r0, #16]
 13c29c8:	e3500000 	cmp	r0, #0
 13c29cc:	012fff1e 	bxeq	lr
 13c29d0:	e5901000 	ldr	r1, [r0]
 13c29d4:	e5911014 	ldr	r1, [r1, #20]
 13c29d8:	e12fff11 	bx	r1
 13c29dc:	e92d48f0 	push	{r4, r5, r6, r7, fp, lr}
 13c29e0:	e24dd008 	sub	sp, sp, #8
 13c29e4:	e1a05000 	mov	r5, r0
 13c29e8:	e3a00008 	mov	r0, #8
 13c29ec:	e1a07003 	mov	r7, r3
 13c29f0:	e1a06002 	mov	r6, r2
 13c29f4:	e1a04001 	mov	r4, r1
 13c29f8:	ebcfb25f 	bl	0x7af37c
 13c29fc:	e59d2020 	ldr	r2, [sp, #32]
 13c2a00:	e1a01007 	mov	r1, r7
 13c2a04:	e3a03001 	mov	r3, #1
 13c2a08:	eb00bc13 	bl	0x13f1a5c
 13c2a0c:	e2851024 	add	r1, r5, #36	; 0x24
 13c2a10:	e2852060 	add	r2, r5, #96	; 0x60
 13c2a14:	e285309c 	add	r3, r5, #156	; 0x9c
 13c2a18:	e28570d8 	add	r7, r5, #216	; 0xd8
 13c2a1c:	e285c010 	add	ip, r5, #16
 13c2a20:	e88c008f 	stm	ip, {r0, r1, r2, r3, r7}
 13c2a24:	e5901000 	ldr	r1, [r0]
 13c2a28:	e591200c 	ldr	r2, [r1, #12]
 13c2a2c:	e2851014 	add	r1, r5, #20
 13c2a30:	e12fff32 	blx	r2
 13c2a34:	e5950010 	ldr	r0, [r5, #16]
 13c2a38:	e5901000 	ldr	r1, [r0]
 13c2a3c:	e5912008 	ldr	r2, [r1, #8]
 13c2a40:	e1a01006 	mov	r1, r6
 13c2a44:	e12fff32 	blx	r2
 13c2a48:	e5854320 	str	r4, [r5, #800]	; 0x320
 13c2a4c:	e1a01006 	mov	r1, r6
 13c2a50:	e5950000 	ldr	r0, [r5]
 13c2a54:	e590201c 	ldr	r2, [r0, #28]
 13c2a58:	e1a00005 	mov	r0, r5
 13c2a5c:	e12fff32 	blx	r2
 13c2a60:	e3a00000 	mov	r0, #0
 13c2a64:	e28d1004 	add	r1, sp, #4
 13c2a68:	e1a0200d 	mov	r2, sp
 13c2a6c:	e58d0004 	str	r0, [sp, #4]
 13c2a70:	e58d0000 	str	r0, [sp]
 13c2a74:	e5950000 	ldr	r0, [r5]
 13c2a78:	e5903020 	ldr	r3, [r0, #32]
 13c2a7c:	e1a00005 	mov	r0, r5
 13c2a80:	e12fff33 	blx	r3
 13c2a84:	e595000c 	ldr	r0, [r5, #12]
 13c2a88:	e59d2000 	ldr	r2, [sp]
 13c2a8c:	e5901000 	ldr	r1, [r0]
 13c2a90:	e591301c 	ldr	r3, [r1, #28]
 13c2a94:	e59d1004 	ldr	r1, [sp, #4]
 13c2a98:	e12fff33 	blx	r3
 13c2a9c:	e5950008 	ldr	r0, [r5, #8]
 13c2aa0:	e5901000 	ldr	r1, [r0]
 13c2aa4:	e5912018 	ldr	r2, [r1, #24]
 13c2aa8:	e1a01004 	mov	r1, r4
 13c2aac:	e12fff32 	blx	r2
 13c2ab0:	e28dd008 	add	sp, sp, #8
 13c2ab4:	e8bd88f0 	pop	{r4, r5, r6, r7, fp, pc}
 13c2ab8:	e5900010 	ldr	r0, [r0, #16]
 13c2abc:	e5903000 	ldr	r3, [r0]
 13c2ac0:	e5933038 	ldr	r3, [r3, #56]	; 0x38
 13c2ac4:	e12fff13 	bx	r3
 13c2ac8:	e92d47f0 	push	{r4, r5, r6, r7, r8, r9, sl, lr}
 13c2acc:	e24dd038 	sub	sp, sp, #56	; 0x38
 13c2ad0:	e1a04000 	mov	r4, r0
 13c2ad4:	e3a00001 	mov	r0, #1
 13c2ad8:	e5c40325 	strb	r0, [r4, #805]	; 0x325
 13c2adc:	e28d0010 	add	r0, sp, #16
 13c2ae0:	eb00bbce 	bl	0x13f1a20
 13c2ae4:	e5940314 	ldr	r0, [r4, #788]	; 0x314
 13c2ae8:	e5941318 	ldr	r1, [r4, #792]	; 0x318
 13c2aec:	e1500001 	cmp	r0, r1
 13c2af0:	0a000025 	beq	0x13c2b8c
 13c2af4:	e2847fc7 	add	r7, r4, #796	; 0x31c
 13c2af8:	e28d8010 	add	r8, sp, #16
 13c2afc:	e3a09004 	mov	r9, #4
 13c2b00:	e3a0a000 	mov	sl, #0
 13c2b04:	e2800001 	add	r0, r0, #1
 13c2b08:	e200007f 	and	r0, r0, #127	; 0x7f
 13c2b0c:	e0840100 	add	r0, r4, r0, lsl #2
 13c2b10:	e5906114 	ldr	r6, [r0, #276]	; 0x114
 13c2b14:	f57ff05b 	dmb	ish
 13c2b18:	e5940314 	ldr	r0, [r4, #788]	; 0x314
 13c2b1c:	e2800001 	add	r0, r0, #1
 13c2b20:	e200007f 	and	r0, r0, #127	; 0x7f
 13c2b24:	e5840314 	str	r0, [r4, #788]	; 0x314
 13c2b28:	e1970e9f 	ldaex	r0, [r7]
 13c2b2c:	e2400001 	sub	r0, r0, #1
 13c2b30:	e1871e90 	stlex	r1, r0, [r7]
 13c2b34:	e3510000 	cmp	r1, #0
 13c2b38:	1afffffa 	bne	0x13c2b28
 13c2b3c:	e5940010 	ldr	r0, [r4, #16]
 13c2b40:	e1a02008 	mov	r2, r8
 13c2b44:	e5901000 	ldr	r1, [r0]
 13c2b48:	e5913028 	ldr	r3, [r1, #40]	; 0x28
 13c2b4c:	e1a01006 	mov	r1, r6
 13c2b50:	e12fff33 	blx	r3
 13c2b54:	e5940010 	ldr	r0, [r4, #16]
 13c2b58:	e3a02000 	mov	r2, #0
 13c2b5c:	e3a03000 	mov	r3, #0
 13c2b60:	e5901000 	ldr	r1, [r0]
 13c2b64:	e591502c 	ldr	r5, [r1, #44]	; 0x2c
 13c2b68:	e1a01006 	mov	r1, r6
 13c2b6c:	e58da000 	str	sl, [sp]
 13c2b70:	e58da004 	str	sl, [sp, #4]
 13c2b74:	e58d9008 	str	r9, [sp, #8]
 13c2b78:	e12fff35 	blx	r5
 13c2b7c:	e5940314 	ldr	r0, [r4, #788]	; 0x314
 13c2b80:	e5941318 	ldr	r1, [r4, #792]	; 0x318
 13c2b84:	e1500001 	cmp	r0, r1
 13c2b88:	1affffdd 	bne	0x13c2b04
 13c2b8c:	e28d0010 	add	r0, sp, #16
 13c2b90:	eb00bbae 	bl	0x13f1a50
 13c2b94:	e28dd038 	add	sp, sp, #56	; 0x38
 13c2b98:	e8bd87f0 	pop	{r4, r5, r6, r7, r8, r9, sl, pc}
 13c2b9c:	e5902320 	ldr	r2, [r0, #800]	; 0x320
 13c2ba0:	e1520001 	cmp	r2, r1
 13c2ba4:	1a000015 	bne	0x13c2c00
 13c2ba8:	e5901314 	ldr	r1, [r0, #788]	; 0x314
 13c2bac:	e5902318 	ldr	r2, [r0, #792]	; 0x318
 13c2bb0:	e1510002 	cmp	r1, r2
 13c2bb4:	012fff1e 	bxeq	lr
 13c2bb8:	e2811001 	add	r1, r1, #1
 13c2bbc:	e280cfc7 	add	ip, r0, #796	; 0x31c
 13c2bc0:	e201107f 	and	r1, r1, #127	; 0x7f
 13c2bc4:	e0801101 	add	r1, r0, r1, lsl #2
 13c2bc8:	e5911114 	ldr	r1, [r1, #276]	; 0x114
 13c2bcc:	f57ff05b 	dmb	ish
 13c2bd0:	e5902314 	ldr	r2, [r0, #788]	; 0x314
 13c2bd4:	e2822001 	add	r2, r2, #1
 13c2bd8:	e202207f 	and	r2, r2, #127	; 0x7f
 13c2bdc:	e5802314 	str	r2, [r0, #788]	; 0x314
 13c2be0:	e19c3e9f 	ldaex	r3, [ip]
 13c2be4:	e2433001 	sub	r3, r3, #1
 13c2be8:	e18c2e93 	stlex	r2, r3, [ip]
 13c2bec:	e3520000 	cmp	r2, #0
 13c2bf0:	1afffffa 	bne	0x13c2be0
 13c2bf4:	e3710001 	cmn	r1, #1
 13c2bf8:	0a000000 	beq	0x13c2c00
 13c2bfc:	ea000000 	b	0x13c2c04
 13c2c00:	e12fff1e 	bx	lr
 13c2c04:	e92d47f0 	push	{r4, r5, r6, r7, r8, r9, sl, lr}
 13c2c08:	e24dd068 	sub	sp, sp, #104	; 0x68
 13c2c0c:	e28d6018 	add	r6, sp, #24
 13c2c10:	e1a04000 	mov	r4, r0
 13c2c14:	e1a08001 	mov	r8, r1
 13c2c18:	e1a00006 	mov	r0, r6
 13c2c1c:	eb00bb7f 	bl	0x13f1a20
 13c2c20:	e3a07000 	mov	r7, #0
 13c2c24:	e1a02006 	mov	r2, r6
 13c2c28:	e58d7014 	str	r7, [sp, #20]
 13c2c2c:	e58d7010 	str	r7, [sp, #16]
 13c2c30:	e5940010 	ldr	r0, [r4, #16]
 13c2c34:	e5901000 	ldr	r1, [r0]
 13c2c38:	e5913028 	ldr	r3, [r1, #40]	; 0x28
 13c2c3c:	e1a01008 	mov	r1, r8
 13c2c40:	e12fff33 	blx	r3
 13c2c44:	e5940008 	ldr	r0, [r4, #8]
 13c2c48:	e5901000 	ldr	r1, [r0]
 13c2c4c:	e5912028 	ldr	r2, [r1, #40]	; 0x28
 13c2c50:	e1a01006 	mov	r1, r6
 13c2c54:	e12fff32 	blx	r2
 13c2c58:	e3500000 	cmp	r0, #0
 13c2c5c:	1a000003 	bne	0x13c2c70
 13c2c60:	e28d0018 	add	r0, sp, #24
 13c2c64:	eb00bb76 	bl	0x13f1a44
 13c2c68:	e3500000 	cmp	r0, #0
 13c2c6c:	ca000002 	bgt	0x13c2c7c
 13c2c70:	e3a00001 	mov	r0, #1
 13c2c74:	e3a07004 	mov	r7, #4
 13c2c78:	e5c40325 	strb	r0, [r4, #805]	; 0x325
 13c2c7c:	e5940008 	ldr	r0, [r4, #8]
 13c2c80:	e5901000 	ldr	r1, [r0]
 13c2c84:	e5912030 	ldr	r2, [r1, #48]	; 0x30
 13c2c88:	e28d1010 	add	r1, sp, #16
 13c2c8c:	e12fff32 	blx	r2
 13c2c90:	e3500000 	cmp	r0, #0
 13c2c94:	e28d9018 	add	r9, sp, #24
 13c2c98:	13a00001 	movne	r0, #1
 13c2c9c:	13a07004 	movne	r7, #4
 13c2ca0:	15c40325 	strbne	r0, [r4, #805]	; 0x325
 13c2ca4:	e5946010 	ldr	r6, [r4, #16]
 13c2ca8:	e5960000 	ldr	r0, [r6]
 13c2cac:	e590a02c 	ldr	sl, [r0, #44]	; 0x2c
 13c2cb0:	e1a00009 	mov	r0, r9
 13c2cb4:	eb00bb6b 	bl	0x13f1a68
 13c2cb8:	e1a05000 	mov	r5, r0
 13c2cbc:	e1a00009 	mov	r0, r9
 13c2cc0:	eb00bb5f 	bl	0x13f1a44
 13c2cc4:	e1a03000 	mov	r3, r0
 13c2cc8:	e59d0010 	ldr	r0, [sp, #16]
 13c2ccc:	e59d1014 	ldr	r1, [sp, #20]
 13c2cd0:	e1a02005 	mov	r2, r5
 13c2cd4:	e88d0083 	stm	sp, {r0, r1, r7}
 13c2cd8:	e1a00006 	mov	r0, r6
 13c2cdc:	e1a01008 	mov	r1, r8
 13c2ce0:	e12fff3a 	blx	sl
 13c2ce4:	e3500000 	cmp	r0, #0
 13c2ce8:	13a00001 	movne	r0, #1
 13c2cec:	15c40325 	strbne	r0, [r4, #805]	; 0x325
 13c2cf0:	e5940008 	ldr	r0, [r4, #8]
 13c2cf4:	e5901000 	ldr	r1, [r0]
 13c2cf8:	e591102c 	ldr	r1, [r1, #44]	; 0x2c
 13c2cfc:	e12fff31 	blx	r1
 13c2d00:	e3500000 	cmp	r0, #0
 13c2d04:	0a000002 	beq	0x13c2d14
 13c2d08:	e3a00001 	mov	r0, #1
 13c2d0c:	e5c40325 	strb	r0, [r4, #805]	; 0x325
 13c2d10:	ea000002 	b	0x13c2d20
 13c2d14:	e5d40325 	ldrb	r0, [r4, #805]	; 0x325
 13c2d18:	e3500000 	cmp	r0, #0
 13c2d1c:	0a00002f 	beq	0x13c2de0
 13c2d20:	e3a00001 	mov	r0, #1
 13c2d24:	e5c40325 	strb	r0, [r4, #805]	; 0x325
 13c2d28:	e28d0040 	add	r0, sp, #64	; 0x40
 13c2d2c:	eb00bb3b 	bl	0x13f1a20
 13c2d30:	e5940314 	ldr	r0, [r4, #788]	; 0x314
 13c2d34:	e5941318 	ldr	r1, [r4, #792]	; 0x318
 13c2d38:	e1500001 	cmp	r0, r1
 13c2d3c:	0a000025 	beq	0x13c2dd8
 13c2d40:	e2847fc7 	add	r7, r4, #796	; 0x31c
 13c2d44:	e28d8040 	add	r8, sp, #64	; 0x40
 13c2d48:	e3a09004 	mov	r9, #4
 13c2d4c:	e3a0a000 	mov	sl, #0
 13c2d50:	e2800001 	add	r0, r0, #1
 13c2d54:	e200007f 	and	r0, r0, #127	; 0x7f
 13c2d58:	e0840100 	add	r0, r4, r0, lsl #2
 13c2d5c:	e5906114 	ldr	r6, [r0, #276]	; 0x114
 13c2d60:	f57ff05b 	dmb	ish
 13c2d64:	e5940314 	ldr	r0, [r4, #788]	; 0x314
 13c2d68:	e2800001 	add	r0, r0, #1
 13c2d6c:	e200007f 	and	r0, r0, #127	; 0x7f
 13c2d70:	e5840314 	str	r0, [r4, #788]	; 0x314
 13c2d74:	e1970e9f 	ldaex	r0, [r7]
 13c2d78:	e2400001 	sub	r0, r0, #1
 13c2d7c:	e1871e90 	stlex	r1, r0, [r7]
 13c2d80:	e3510000 	cmp	r1, #0
 13c2d84:	1afffffa 	bne	0x13c2d74
 13c2d88:	e5940010 	ldr	r0, [r4, #16]
 13c2d8c:	e1a02008 	mov	r2, r8
 13c2d90:	e5901000 	ldr	r1, [r0]
 13c2d94:	e5913028 	ldr	r3, [r1, #40]	; 0x28
 13c2d98:	e1a01006 	mov	r1, r6
 13c2d9c:	e12fff33 	blx	r3
 13c2da0:	e5940010 	ldr	r0, [r4, #16]
 13c2da4:	e3a02000 	mov	r2, #0
 13c2da8:	e3a03000 	mov	r3, #0
 13c2dac:	e5901000 	ldr	r1, [r0]
 13c2db0:	e591502c 	ldr	r5, [r1, #44]	; 0x2c
 13c2db4:	e1a01006 	mov	r1, r6
 13c2db8:	e58da000 	str	sl, [sp]
 13c2dbc:	e58da004 	str	sl, [sp, #4]
 13c2dc0:	e58d9008 	str	r9, [sp, #8]
 13c2dc4:	e12fff35 	blx	r5
 13c2dc8:	e5940314 	ldr	r0, [r4, #788]	; 0x314
 13c2dcc:	e5941318 	ldr	r1, [r4, #792]	; 0x318
 13c2dd0:	e1500001 	cmp	r0, r1
 13c2dd4:	1affffdd 	bne	0x13c2d50
 13c2dd8:	e28d0040 	add	r0, sp, #64	; 0x40
 13c2ddc:	eb00bb1b 	bl	0x13f1a50
 13c2de0:	e28d0018 	add	r0, sp, #24
 13c2de4:	eb00bb19 	bl	0x13f1a50
 13c2de8:	e28dd068 	add	sp, sp, #104	; 0x68
 13c2dec:	e8bd87f0 	pop	{r4, r5, r6, r7, r8, r9, sl, pc}
 13c2df0:	e59fc034 	ldr	ip, [pc, #52]	; 0x13c2e2c
 13c2df4:	e79fc00c 	ldr	ip, [pc, ip]
 13c2df8:	e28cc008 	add	ip, ip, #8
 13c2dfc:	e580c000 	str	ip, [r0]
