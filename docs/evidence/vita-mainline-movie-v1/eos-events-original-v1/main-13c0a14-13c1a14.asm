
docs/evidence/vita-mainline-movie-v1/eos-events-original-v1/main-13c0a14-13c1a14.bin:     file format binary


Disassembly of section .data:

013c0a14 <.data>:
 13c0a14:	e92d4010 	push	{r4, lr}
 13c0a18:	e24dd008 	sub	sp, sp, #8
 13c0a1c:	e1a04000 	mov	r4, r0
 13c0a20:	e59d0010 	ldr	r0, [sp, #16]
 13c0a24:	e58d0000 	str	r0, [sp]
 13c0a28:	e1a00004 	mov	r0, r4
 13c0a2c:	eb0007ea 	bl	0x13c29dc
 13c0a30:	e5942328 	ldr	r2, [r4, #808]	; 0x328
 13c0a34:	e594332c 	ldr	r3, [r4, #812]	; 0x32c
 13c0a38:	e5941010 	ldr	r1, [r4, #16]
 13c0a3c:	e594000c 	ldr	r0, [r4, #12]
 13c0a40:	e28dd008 	add	sp, sp, #8
 13c0a44:	e8bd4010 	pop	{r4, lr}
 13c0a48:	ea000940 	b	0x13c2f50
 13c0a4c:	e92d4830 	push	{r4, r5, fp, lr}
 13c0a50:	e24dd008 	sub	sp, sp, #8
 13c0a54:	e28d4004 	add	r4, sp, #4
 13c0a58:	e1a05000 	mov	r5, r0
 13c0a5c:	e1a00004 	mov	r0, r4
 13c0a60:	eb00c3d6 	bl	0x13f19c0
 13c0a64:	e5950010 	ldr	r0, [r5, #16]
 13c0a68:	e5901000 	ldr	r1, [r0]
 13c0a6c:	e5912010 	ldr	r2, [r1, #16]
 13c0a70:	e1a01004 	mov	r1, r4
 13c0a74:	e12fff32 	blx	r2
 13c0a78:	e1a00005 	mov	r0, r5
 13c0a7c:	e1a01004 	mov	r1, r4
 13c0a80:	ebffff98 	bl	0x13c08e8
 13c0a84:	e5951328 	ldr	r1, [r5, #808]	; 0x328
 13c0a88:	e595232c 	ldr	r2, [r5, #812]	; 0x32c
 13c0a8c:	e595000c 	ldr	r0, [r5, #12]
 13c0a90:	eb00093f 	bl	0x13c2f94
 13c0a94:	e5951328 	ldr	r1, [r5, #808]	; 0x328
 13c0a98:	e595232c 	ldr	r2, [r5, #812]	; 0x32c
 13c0a9c:	e595000c 	ldr	r0, [r5, #12]
 13c0aa0:	eb000930 	bl	0x13c2f68
 13c0aa4:	e1a00004 	mov	r0, r4
 13c0aa8:	eb00c3ca 	bl	0x13f19d8
 13c0aac:	e1a00004 	mov	r0, r4
 13c0ab0:	eb00c3cb 	bl	0x13f19e4
 13c0ab4:	e28dd008 	add	sp, sp, #8
 13c0ab8:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c0abc:	e92d4070 	push	{r4, r5, r6, lr}
 13c0ac0:	e24dd008 	sub	sp, sp, #8
 13c0ac4:	e1a06000 	mov	r6, r0
 13c0ac8:	e3a00000 	mov	r0, #0
 13c0acc:	e1a05001 	mov	r5, r1
 13c0ad0:	e1a04002 	mov	r4, r2
 13c0ad4:	e1a0200d 	mov	r2, sp
 13c0ad8:	e58d0004 	str	r0, [sp, #4]
 13c0adc:	e58d0000 	str	r0, [sp]
 13c0ae0:	e5960010 	ldr	r0, [r6, #16]
 13c0ae4:	e5901000 	ldr	r1, [r0]
 13c0ae8:	e5913038 	ldr	r3, [r1, #56]	; 0x38
 13c0aec:	e28d1004 	add	r1, sp, #4
 13c0af0:	e12fff33 	blx	r3
 13c0af4:	e5960328 	ldr	r0, [r6, #808]	; 0x328
 13c0af8:	e596132c 	ldr	r1, [r6, #812]	; 0x32c
 13c0afc:	e0000091 	mul	r0, r1, r0
 13c0b00:	e1a010a0 	lsr	r1, r0, #1
 13c0b04:	e5860340 	str	r0, [r6, #832]	; 0x340
 13c0b08:	e5861344 	str	r1, [r6, #836]	; 0x344
 13c0b0c:	e59d0000 	ldr	r0, [sp]
 13c0b10:	e5840000 	str	r0, [r4]
 13c0b14:	e59d0004 	ldr	r0, [sp, #4]
 13c0b18:	e5850000 	str	r0, [r5]
 13c0b1c:	e28dd008 	add	sp, sp, #8
 13c0b20:	e8bd8070 	pop	{r4, r5, r6, pc}
 13c0b24:	e92d4800 	push	{fp, lr}
 13c0b28:	eb00062c 	bl	0x13c23e0
 13c0b2c:	e8bd4800 	pop	{fp, lr}
 13c0b30:	eacfba23 	b	0x7af3c4
 13c0b34:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c0b40
 13c0b38:	e08f0000 	add	r0, pc, r0
 13c0b3c:	e12fff1e 	bx	lr
 13c0b40:	001cf0a3 	andseq	pc, ip, r3, lsr #1
 13c0b44:	e92d4830 	push	{r4, r5, fp, lr}
 13c0b48:	e24dd010 	sub	sp, sp, #16
 13c0b4c:	e1a04000 	mov	r4, r0
 13c0b50:	e3a0000a 	mov	r0, #10
 13c0b54:	e3a05000 	mov	r5, #0
 13c0b58:	e3a01006 	mov	r1, #6
 13c0b5c:	e3a02006 	mov	r2, #6
 13c0b60:	e3a03002 	mov	r3, #2
 13c0b64:	e88d0022 	stm	sp, {r1, r5}
 13c0b68:	e58d0008 	str	r0, [sp, #8]
 13c0b6c:	e1a00004 	mov	r0, r4
 13c0b70:	e3a01701 	mov	r1, #262144	; 0x40000
 13c0b74:	eb00089d 	bl	0x13c2df0
 13c0b78:	e2840f4a 	add	r0, r4, #296	; 0x128
 13c0b7c:	e3a01f63 	mov	r1, #396	; 0x18c
 13c0b80:	eb00bc8f 	bl	0x13efdc4
 13c0b84:	e2840fae 	add	r0, r4, #696	; 0x2b8
 13c0b88:	e300169c 	movw	r1, #1692	; 0x69c
 13c0b8c:	eb00bc8c 	bl	0x13efdc4
 13c0b90:	e59f001c 	ldr	r0, [pc, #28]	; 0x13c0bb4
 13c0b94:	e79f0000 	ldr	r0, [pc, r0]
 13c0b98:	e2800008 	add	r0, r0, #8
 13c0b9c:	e5840000 	str	r0, [r4]
 13c0ba0:	e5845958 	str	r5, [r4, #2392]	; 0x958
 13c0ba4:	e584595c 	str	r5, [r4, #2396]	; 0x95c
 13c0ba8:	e1a00004 	mov	r0, r4
 13c0bac:	e28dd010 	add	sp, sp, #16
 13c0bb0:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c0bb4:	00487c24 	subeq	r7, r8, r4, lsr #24
 13c0bb8:	e3510001 	cmp	r1, #1
 13c0bbc:	ba000002 	blt	0x13c0bcc
 13c0bc0:	e5903958 	ldr	r3, [r0, #2392]	; 0x958
 13c0bc4:	e1530001 	cmp	r3, r1
 13c0bc8:	15801958 	strne	r1, [r0, #2392]	; 0x958
 13c0bcc:	e3520001 	cmp	r2, #1
 13c0bd0:	b12fff1e 	bxlt	lr
 13c0bd4:	e590195c 	ldr	r1, [r0, #2396]	; 0x95c
 13c0bd8:	e1510002 	cmp	r1, r2
 13c0bdc:	1580295c 	strne	r2, [r0, #2396]	; 0x95c
 13c0be0:	e12fff1e 	bx	lr
 13c0be4:	e92d4800 	push	{fp, lr}
 13c0be8:	eb000890 	bl	0x13c2e30
 13c0bec:	e8bd4800 	pop	{fp, lr}
 13c0bf0:	eacfb9f3 	b	0x7af3c4
 13c0bf4:	e92d4830 	push	{r4, r5, fp, lr}
 13c0bf8:	e1a04000 	mov	r4, r0
 13c0bfc:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c0c00:	e59412ac 	ldr	r1, [r4, #684]	; 0x2ac
 13c0c04:	e1500001 	cmp	r0, r1
 13c0c08:	08bd8830 	popeq	{r4, r5, fp, pc}
 13c0c0c:	e2845e2b 	add	r5, r4, #688	; 0x2b0
 13c0c10:	e2800001 	add	r0, r0, #1
 13c0c14:	e200000f 	and	r0, r0, #15
 13c0c18:	e0800080 	add	r0, r0, r0, lsl #1
 13c0c1c:	e0840180 	add	r0, r4, r0, lsl #3
 13c0c20:	e5901128 	ldr	r1, [r0, #296]	; 0x128
 13c0c24:	e5940018 	ldr	r0, [r4, #24]
 13c0c28:	e5902000 	ldr	r2, [r0]
 13c0c2c:	e592203c 	ldr	r2, [r2, #60]	; 0x3c
 13c0c30:	e12fff32 	blx	r2
 13c0c34:	f57ff05b 	dmb	ish
 13c0c38:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c0c3c:	e2800001 	add	r0, r0, #1
 13c0c40:	e200000f 	and	r0, r0, #15
 13c0c44:	e58402a8 	str	r0, [r4, #680]	; 0x2a8
 13c0c48:	e1950e9f 	ldaex	r0, [r5]
 13c0c4c:	e2400001 	sub	r0, r0, #1
 13c0c50:	e1851e90 	stlex	r1, r0, [r5]
 13c0c54:	e3510000 	cmp	r1, #0
 13c0c58:	1afffffa 	bne	0x13c0c48
 13c0c5c:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c0c60:	e59412ac 	ldr	r1, [r4, #684]	; 0x2ac
 13c0c64:	e1500001 	cmp	r0, r1
 13c0c68:	1affffe8 	bne	0x13c0c10
 13c0c6c:	e8bd8830 	pop	{r4, r5, fp, pc}
 13c0c70:	e92d4bf0 	push	{r4, r5, r6, r7, r8, r9, fp, lr}
 13c0c74:	e59d9020 	ldr	r9, [sp, #32]
 13c0c78:	e3005900 	movw	r5, #2304	; 0x900
 13c0c7c:	e1a08003 	mov	r8, r3
 13c0c80:	e1a06002 	mov	r6, r2
 13c0c84:	e1a07001 	mov	r7, r1
 13c0c88:	e1a04000 	mov	r4, r0
 13c0c8c:	e340503d 	movt	r5, #61	; 0x3d
 13c0c90:	e59402ac 	ldr	r0, [r4, #684]	; 0x2ac
 13c0c94:	e59412a8 	ldr	r1, [r4, #680]	; 0x2a8
 13c0c98:	e2800001 	add	r0, r0, #1
 13c0c9c:	e200000f 	and	r0, r0, #15
 13c0ca0:	e1510000 	cmp	r1, r0
 13c0ca4:	1a000006 	bne	0x13c0cc4
 13c0ca8:	e1a00005 	mov	r0, r5
 13c0cac:	e3a01000 	mov	r1, #0
 13c0cb0:	eb00bc40 	bl	0x13efdb8
 13c0cb4:	e5d4011c 	ldrb	r0, [r4, #284]	; 0x11c
 13c0cb8:	e3500000 	cmp	r0, #0
 13c0cbc:	0afffff3 	beq	0x13c0c90
 13c0cc0:	ea00000f 	b	0x13c0d04
 13c0cc4:	e0800080 	add	r0, r0, r0, lsl #1
 13c0cc8:	e0840180 	add	r0, r4, r0, lsl #3
 13c0ccc:	e5807128 	str	r7, [r0, #296]	; 0x128
 13c0cd0:	e2800e13 	add	r0, r0, #304	; 0x130
 13c0cd4:	e8800340 	stm	r0, {r6, r8, r9}
 13c0cd8:	f57ff05b 	dmb	ish
 13c0cdc:	e59402ac 	ldr	r0, [r4, #684]	; 0x2ac
 13c0ce0:	e2800001 	add	r0, r0, #1
 13c0ce4:	e200000f 	and	r0, r0, #15
 13c0ce8:	e58402ac 	str	r0, [r4, #684]	; 0x2ac
 13c0cec:	e2840e2b 	add	r0, r4, #688	; 0x2b0
 13c0cf0:	e1901e9f 	ldaex	r1, [r0]
 13c0cf4:	e2811001 	add	r1, r1, #1
 13c0cf8:	e1802e91 	stlex	r2, r1, [r0]
 13c0cfc:	e3520000 	cmp	r2, #0
 13c0d00:	1afffffa 	bne	0x13c0cf0
 13c0d04:	e8bd8bf0 	pop	{r4, r5, r6, r7, r8, r9, fp, pc}
 13c0d08:	e92d4bf0 	push	{r4, r5, r6, r7, r8, r9, fp, lr}
 13c0d0c:	e1a08002 	mov	r8, r2
 13c0d10:	e1a09001 	mov	r9, r1
 13c0d14:	e1a06000 	mov	r6, r0
 13c0d18:	e3a07000 	mov	r7, #0
 13c0d1c:	e3a04000 	mov	r4, #0
 13c0d20:	e58672a8 	str	r7, [r6, #680]	; 0x2a8
 13c0d24:	e58672ac 	str	r7, [r6, #684]	; 0x2ac
 13c0d28:	e58672b0 	str	r7, [r6, #688]	; 0x2b0
 13c0d2c:	e5867948 	str	r7, [r6, #2376]	; 0x948
 13c0d30:	e586794c 	str	r7, [r6, #2380]	; 0x94c
 13c0d34:	e5867950 	str	r7, [r6, #2384]	; 0x950
 13c0d38:	e5869120 	str	r9, [r6, #288]	; 0x120
 13c0d3c:	e0865004 	add	r5, r6, r4
 13c0d40:	e1a00006 	mov	r0, r6
 13c0d44:	e1a01009 	mov	r1, r9
 13c0d48:	e1a02008 	mov	r2, r8
 13c0d4c:	e58572c0 	str	r7, [r5, #704]	; 0x2c0
 13c0d50:	e58572c4 	str	r7, [r5, #708]	; 0x2c4
 13c0d54:	eb00085e 	bl	0x13c2ed4
 13c0d58:	e2844018 	add	r4, r4, #24
 13c0d5c:	e58502b8 	str	r0, [r5, #696]	; 0x2b8
 13c0d60:	e3540e69 	cmp	r4, #1680	; 0x690
 13c0d64:	1afffff4 	bne	0x13c0d3c
 13c0d68:	e8bd8bf0 	pop	{r4, r5, r6, r7, r8, r9, fp, pc}
 13c0d6c:	e92d4800 	push	{fp, lr}
 13c0d70:	e5d0311e 	ldrb	r3, [r0, #286]	; 0x11e
 13c0d74:	e3e0e000 	mvn	lr, #0
 13c0d78:	e3530000 	cmp	r3, #0
 13c0d7c:	1a00001c 	bne	0x13c0df4
 13c0d80:	e590c948 	ldr	ip, [r0, #2376]	; 0x948
 13c0d84:	e590394c 	ldr	r3, [r0, #2380]	; 0x94c
 13c0d88:	e3a0e000 	mov	lr, #0
 13c0d8c:	e15c0003 	cmp	ip, r3
 13c0d90:	0a000017 	beq	0x13c0df4
 13c0d94:	e30a30eb 	movw	r3, #41195	; 0xa0eb
 13c0d98:	e28ce001 	add	lr, ip, #1
 13c0d9c:	e34e3a0e 	movt	r3, #59918	; 0xea0e
 13c0da0:	e1a0c0ae 	lsr	ip, lr, #1
 13c0da4:	e08c339c 	umull	r3, ip, ip, r3
 13c0da8:	e3a03046 	mov	r3, #70	; 0x46
 13c0dac:	e1a0c2ac 	lsr	ip, ip, #5
 13c0db0:	e063e39c 	mls	r3, ip, r3, lr
 13c0db4:	e0833083 	add	r3, r3, r3, lsl #1
 13c0db8:	e080c183 	add	ip, r0, r3, lsl #3
 13c0dbc:	e59c32cc 	ldr	r3, [ip, #716]	; 0x2cc
 13c0dc0:	e3530004 	cmp	r3, #4
 13c0dc4:	1a000004 	bne	0x13c0ddc
 13c0dc8:	e3a01001 	mov	r1, #1
 13c0dcc:	e3e0e000 	mvn	lr, #0
 13c0dd0:	e5c0111e 	strb	r1, [r0, #286]	; 0x11e
 13c0dd4:	e1a0000e 	mov	r0, lr
 13c0dd8:	e8bd8800 	pop	{fp, pc}
 13c0ddc:	e59c02b8 	ldr	r0, [ip, #696]	; 0x2b8
 13c0de0:	e5810000 	str	r0, [r1]
 13c0de4:	e59c02c0 	ldr	r0, [ip, #704]	; 0x2c0
 13c0de8:	e59c12c4 	ldr	r1, [ip, #708]	; 0x2c4
 13c0dec:	e1c200f0 	strd	r0, [r2]
 13c0df0:	e59ce2c8 	ldr	lr, [ip, #712]	; 0x2c8
 13c0df4:	e1a0000e 	mov	r0, lr
 13c0df8:	e8bd8800 	pop	{fp, pc}
 13c0dfc:	f57ff05b 	dmb	ish
 13c0e00:	e30a30eb 	movw	r3, #41195	; 0xa0eb
 13c0e04:	e5901948 	ldr	r1, [r0, #2376]	; 0x948
 13c0e08:	e34e3a0e 	movt	r3, #59918	; 0xea0e
 13c0e0c:	e2811001 	add	r1, r1, #1
 13c0e10:	e1a020a1 	lsr	r2, r1, #1
 13c0e14:	e0832392 	umull	r2, r3, r2, r3
 13c0e18:	e1a022a3 	lsr	r2, r3, #5
 13c0e1c:	e3a03046 	mov	r3, #70	; 0x46
 13c0e20:	e0611392 	mls	r1, r2, r3, r1
 13c0e24:	e5801948 	str	r1, [r0, #2376]	; 0x948
 13c0e28:	e2800e95 	add	r0, r0, #2384	; 0x950
 13c0e2c:	e1901e9f 	ldaex	r1, [r0]
 13c0e30:	e2411001 	sub	r1, r1, #1
 13c0e34:	e1802e91 	stlex	r2, r1, [r0]
 13c0e38:	e3520000 	cmp	r2, #0
 13c0e3c:	1afffffa 	bne	0x13c0e2c
 13c0e40:	e12fff1e 	bx	lr
 13c0e44:	e5901948 	ldr	r1, [r0, #2376]	; 0x948
 13c0e48:	e590294c 	ldr	r2, [r0, #2380]	; 0x94c
 13c0e4c:	e3a00000 	mov	r0, #0
 13c0e50:	e1510002 	cmp	r1, r2
 13c0e54:	13000001 	movwne	r0, #1
 13c0e58:	e12fff1e 	bx	lr
 13c0e5c:	e59012a8 	ldr	r1, [r0, #680]	; 0x2a8
 13c0e60:	e59022ac 	ldr	r2, [r0, #684]	; 0x2ac
 13c0e64:	e3a00000 	mov	r0, #0
 13c0e68:	e1510002 	cmp	r1, r2
 13c0e6c:	13000001 	movwne	r0, #1
 13c0e70:	e12fff1e 	bx	lr
 13c0e74:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c0e80
 13c0e78:	e08f0000 	add	r0, pc, r0
 13c0e7c:	e12fff1e 	bx	lr
 13c0e80:	001ced63 	andseq	lr, ip, r3, ror #26
 13c0e84:	e59f0004 	ldr	r0, [pc, #4]	; 0x13c0e90
 13c0e88:	e08f0000 	add	r0, pc, r0
 13c0e8c:	e12fff1e 	bx	lr
 13c0e90:	001ced59 	andseq	lr, ip, r9, asr sp
 13c0e94:	e92d4070 	push	{r4, r5, r6, lr}
 13c0e98:	e1a04000 	mov	r4, r0
 13c0e9c:	e3a06000 	mov	r6, #0
 13c0ea0:	e2845fae 	add	r5, r4, #696	; 0x2b8
 13c0ea4:	e7951006 	ldr	r1, [r5, r6]
 13c0ea8:	e1a00004 	mov	r0, r4
 13c0eac:	eb000859 	bl	0x13c3018
 13c0eb0:	e2866018 	add	r6, r6, #24
 13c0eb4:	e3560e69 	cmp	r6, #1680	; 0x690
 13c0eb8:	1afffff9 	bne	0x13c0ea4
 13c0ebc:	e8bd8070 	pop	{r4, r5, r6, pc}
 13c0ec0:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
 13c0ec4:	e24dd02c 	sub	sp, sp, #44	; 0x2c
 13c0ec8:	e1a04000 	mov	r4, r0
 13c0ecc:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c0ed0:	e59412ac 	ldr	r1, [r4, #684]	; 0x2ac
 13c0ed4:	e1500001 	cmp	r0, r1
 13c0ed8:	0a000061 	beq	0x13c1064
 13c0edc:	e30a70eb 	movw	r7, #41195	; 0xa0eb
 13c0ee0:	e3005900 	movw	r5, #2304	; 0x900
 13c0ee4:	e3a06046 	mov	r6, #70	; 0x46
 13c0ee8:	e34e7a0e 	movt	r7, #59918	; 0xea0e
 13c0eec:	e340503d 	movt	r5, #61	; 0x3d
 13c0ef0:	e594194c 	ldr	r1, [r4, #2380]	; 0x94c
 13c0ef4:	e5940948 	ldr	r0, [r4, #2376]	; 0x948
 13c0ef8:	e2811001 	add	r1, r1, #1
 13c0efc:	e1a020a1 	lsr	r2, r1, #1
 13c0f00:	e0832792 	umull	r2, r3, r2, r7
 13c0f04:	e1a022a3 	lsr	r2, r3, #5
 13c0f08:	e0611692 	mls	r1, r2, r6, r1
 13c0f0c:	e1500001 	cmp	r0, r1
 13c0f10:	1a000006 	bne	0x13c0f30
 13c0f14:	e1a00005 	mov	r0, r5
 13c0f18:	e3a01000 	mov	r1, #0
 13c0f1c:	eb00bba5 	bl	0x13efdb8
 13c0f20:	e5d4011c 	ldrb	r0, [r4, #284]	; 0x11c
 13c0f24:	e3500000 	cmp	r0, #0
 13c0f28:	0afffff0 	beq	0x13c0ef0
 13c0f2c:	ea00004c 	b	0x13c1064
 13c0f30:	e1a0000d 	mov	r0, sp
 13c0f34:	eb00c2b9 	bl	0x13f1a20
 13c0f38:	e594094c 	ldr	r0, [r4, #2380]	; 0x94c
 13c0f3c:	e3a08046 	mov	r8, #70	; 0x46
 13c0f40:	e2800001 	add	r0, r0, #1
 13c0f44:	e1a010a0 	lsr	r1, r0, #1
 13c0f48:	e0821791 	umull	r1, r2, r1, r7
 13c0f4c:	e1a012a2 	lsr	r1, r2, #5
 13c0f50:	e06a0891 	mls	sl, r1, r8, r0
 13c0f54:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c0f58:	e2800001 	add	r0, r0, #1
 13c0f5c:	e200000f 	and	r0, r0, #15
 13c0f60:	e0800080 	add	r0, r0, r0, lsl #1
 13c0f64:	e0840180 	add	r0, r4, r0, lsl #3
 13c0f68:	e5906138 	ldr	r6, [r0, #312]	; 0x138
 13c0f6c:	e590b128 	ldr	fp, [r0, #296]	; 0x128
 13c0f70:	e3560004 	cmp	r6, #4
 13c0f74:	0a000017 	beq	0x13c0fd8
 13c0f78:	e08a108a 	add	r1, sl, sl, lsl #1
 13c0f7c:	e1a0900d 	mov	r9, sp
 13c0f80:	e0845181 	add	r5, r4, r1, lsl #3
 13c0f84:	e5901130 	ldr	r1, [r0, #304]	; 0x130
 13c0f88:	e5900134 	ldr	r0, [r0, #308]	; 0x134
 13c0f8c:	e58512c0 	str	r1, [r5, #704]	; 0x2c0
 13c0f90:	e58502c4 	str	r0, [r5, #708]	; 0x2c4
 13c0f94:	e1a00009 	mov	r0, r9
 13c0f98:	e59512b8 	ldr	r1, [r5, #696]	; 0x2b8
 13c0f9c:	e5942120 	ldr	r2, [r4, #288]	; 0x120
 13c0fa0:	eb00c2a1 	bl	0x13f1a2c
 13c0fa4:	e5942120 	ldr	r2, [r4, #288]	; 0x120
 13c0fa8:	e1a00009 	mov	r0, r9
 13c0fac:	e3a01000 	mov	r1, #0
 13c0fb0:	eb00c2a0 	bl	0x13f1a38
 13c0fb4:	e5940018 	ldr	r0, [r4, #24]
 13c0fb8:	e1a02009 	mov	r2, r9
 13c0fbc:	e5901000 	ldr	r1, [r0]
 13c0fc0:	e5913034 	ldr	r3, [r1, #52]	; 0x34
 13c0fc4:	e1a0100b 	mov	r1, fp
 13c0fc8:	e12fff33 	blx	r3
 13c0fcc:	e1a00009 	mov	r0, r9
 13c0fd0:	eb00c29b 	bl	0x13f1a44
 13c0fd4:	e58502c8 	str	r0, [r5, #712]	; 0x2c8
 13c0fd8:	e5940018 	ldr	r0, [r4, #24]
 13c0fdc:	e5901000 	ldr	r1, [r0]
 13c0fe0:	e591203c 	ldr	r2, [r1, #60]	; 0x3c
 13c0fe4:	e1a0100b 	mov	r1, fp
 13c0fe8:	e12fff32 	blx	r2
 13c0fec:	e08a008a 	add	r0, sl, sl, lsl #1
 13c0ff0:	e0840180 	add	r0, r4, r0, lsl #3
 13c0ff4:	e58062cc 	str	r6, [r0, #716]	; 0x2cc
 13c0ff8:	f57ff05b 	dmb	ish
 13c0ffc:	e594094c 	ldr	r0, [r4, #2380]	; 0x94c
 13c1000:	e2800001 	add	r0, r0, #1
 13c1004:	e1a010a0 	lsr	r1, r0, #1
 13c1008:	e0821791 	umull	r1, r2, r1, r7
 13c100c:	e1a012a2 	lsr	r1, r2, #5
 13c1010:	e0600891 	mls	r0, r1, r8, r0
 13c1014:	e584094c 	str	r0, [r4, #2380]	; 0x94c
 13c1018:	e2840e95 	add	r0, r4, #2384	; 0x950
 13c101c:	e1901e9f 	ldaex	r1, [r0]
 13c1020:	e2811001 	add	r1, r1, #1
 13c1024:	e1802e91 	stlex	r2, r1, [r0]
 13c1028:	e3520000 	cmp	r2, #0
 13c102c:	1afffffa 	bne	0x13c101c
 13c1030:	f57ff05b 	dmb	ish
 13c1034:	e59402a8 	ldr	r0, [r4, #680]	; 0x2a8
 13c1038:	e2800001 	add	r0, r0, #1
 13c103c:	e200000f 	and	r0, r0, #15
 13c1040:	e58402a8 	str	r0, [r4, #680]	; 0x2a8
 13c1044:	e2840e2b 	add	r0, r4, #688	; 0x2b0
 13c1048:	e1901e9f 	ldaex	r1, [r0]
 13c104c:	e2411001 	sub	r1, r1, #1
 13c1050:	e1802e91 	stlex	r2, r1, [r0]
 13c1054:	e3520000 	cmp	r2, #0
 13c1058:	1afffffa 	bne	0x13c1048
 13c105c:	e1a0000d 	mov	r0, sp
 13c1060:	eb00c27a 	bl	0x13f1a50
 13c1064:	e28dd02c 	add	sp, sp, #44	; 0x2c
 13c1068:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
 13c106c:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
 13c1070:	e24dd01c 	sub	sp, sp, #28
 13c1074:	e58d0010 	str	r0, [sp, #16]
 13c1078:	e59f01f0 	ldr	r0, [pc, #496]	; 0x13c1270
 13c107c:	e3a04000 	mov	r4, #0
 13c1080:	e79f0000 	ldr	r0, [pc, r0]
 13c1084:	e58d000c 	str	r0, [sp, #12]
 13c1088:	e59f01e4 	ldr	r0, [pc, #484]	; 0x13c1274
 13c108c:	e59d800c 	ldr	r8, [sp, #12]
 13c1090:	e79f0000 	ldr	r0, [pc, r0]
 13c1094:	e58d0008 	str	r0, [sp, #8]
 13c1098:	e59f01d8 	ldr	r0, [pc, #472]	; 0x13c1278
 13c109c:	e59d9008 	ldr	r9, [sp, #8]
 13c10a0:	e79f0000 	ldr	r0, [pc, r0]
 13c10a4:	e58d0004 	str	r0, [sp, #4]
 13c10a8:	e59f01cc 	ldr	r0, [pc, #460]	; 0x13c127c
 13c10ac:	e79f0000 	ldr	r0, [pc, r0]
 13c10b0:	e58d0000 	str	r0, [sp]
 13c10b4:	e89d0440 	ldm	sp, {r6, sl}
 13c10b8:	e3a00000 	mov	r0, #0
 13c10bc:	e28d2014 	add	r2, sp, #20
 13c10c0:	e28d1018 	add	r1, sp, #24
 13c10c4:	e58d0018 	str	r0, [sp, #24]
 13c10c8:	e58d0014 	str	r0, [sp, #20]
 13c10cc:	e3a00000 	mov	r0, #0
 13c10d0:	e1a05002 	mov	r5, r2
 13c10d4:	ebdd27c5 	bl	0xb0aff0
 13c10d8:	e59d0010 	ldr	r0, [sp, #16]
 13c10dc:	e5981000 	ldr	r1, [r8]
 13c10e0:	e0807004 	add	r7, r0, r4
 13c10e4:	e1a00007 	mov	r0, r7
 13c10e8:	e12fff31 	blx	r1
 13c10ec:	e59d1014 	ldr	r1, [sp, #20]
 13c10f0:	e5992000 	ldr	r2, [r9]
 13c10f4:	e1a00007 	mov	r0, r7
 13c10f8:	e3510000 	cmp	r1, #0
 13c10fc:	13001001 	movwne	r1, #1
 13c1100:	e12fff32 	blx	r2
 13c1104:	e59a2000 	ldr	r2, [sl]
 13c1108:	e59d1014 	ldr	r1, [sp, #20]
 13c110c:	e1a00007 	mov	r0, r7
 13c1110:	e12fff32 	blx	r2
 13c1114:	e5962000 	ldr	r2, [r6]
 13c1118:	e3540000 	cmp	r4, #0
 13c111c:	e1a0b004 	mov	fp, r4
 13c1120:	e1a00007 	mov	r0, r7
 13c1124:	1300b001 	movwne	fp, #1
 13c1128:	e1a0100b 	mov	r1, fp
 13c112c:	e12fff32 	blx	r2
 13c1130:	e3a00000 	mov	r0, #0
 13c1134:	e28d1018 	add	r1, sp, #24
 13c1138:	e1a02005 	mov	r2, r5
 13c113c:	e58d0018 	str	r0, [sp, #24]
 13c1140:	e58d0014 	str	r0, [sp, #20]
 13c1144:	e3a00c01 	mov	r0, #256	; 0x100
 13c1148:	ebdd27a8 	bl	0xb0aff0
 13c114c:	e5981000 	ldr	r1, [r8]
 13c1150:	e2875018 	add	r5, r7, #24
 13c1154:	e1a00005 	mov	r0, r5
 13c1158:	e12fff31 	blx	r1
 13c115c:	e59d1014 	ldr	r1, [sp, #20]
 13c1160:	e5992000 	ldr	r2, [r9]
 13c1164:	e1a00005 	mov	r0, r5
 13c1168:	e3510000 	cmp	r1, #0
 13c116c:	13001001 	movwne	r1, #1
 13c1170:	e12fff32 	blx	r2
 13c1174:	e59a2000 	ldr	r2, [sl]
 13c1178:	e59d1014 	ldr	r1, [sp, #20]
 13c117c:	e1a00005 	mov	r0, r5
 13c1180:	e12fff32 	blx	r2
 13c1184:	e5962000 	ldr	r2, [r6]
 13c1188:	e1a00005 	mov	r0, r5
 13c118c:	e1a0100b 	mov	r1, fp
 13c1190:	e12fff32 	blx	r2
 13c1194:	e3a00000 	mov	r0, #0
 13c1198:	e28d1018 	add	r1, sp, #24
 13c119c:	e28d2014 	add	r2, sp, #20
 13c11a0:	e58d0018 	str	r0, [sp, #24]
 13c11a4:	e58d0014 	str	r0, [sp, #20]
 13c11a8:	e3a00c02 	mov	r0, #512	; 0x200
 13c11ac:	ebdd278f 	bl	0xb0aff0
 13c11b0:	e5981000 	ldr	r1, [r8]
 13c11b4:	e2875030 	add	r5, r7, #48	; 0x30
 13c11b8:	e1a00005 	mov	r0, r5
 13c11bc:	e12fff31 	blx	r1
 13c11c0:	e59d1014 	ldr	r1, [sp, #20]
 13c11c4:	e5992000 	ldr	r2, [r9]
 13c11c8:	e1a00005 	mov	r0, r5
 13c11cc:	e3510000 	cmp	r1, #0
 13c11d0:	13001001 	movwne	r1, #1
 13c11d4:	e12fff32 	blx	r2
 13c11d8:	e59a2000 	ldr	r2, [sl]
 13c11dc:	e59d1014 	ldr	r1, [sp, #20]
 13c11e0:	e1a00005 	mov	r0, r5
 13c11e4:	e12fff32 	blx	r2
 13c11e8:	e5962000 	ldr	r2, [r6]
 13c11ec:	e1a00005 	mov	r0, r5
 13c11f0:	e1a0100b 	mov	r1, fp
 13c11f4:	e12fff32 	blx	r2
 13c11f8:	e3a00000 	mov	r0, #0
 13c11fc:	e28d1018 	add	r1, sp, #24
 13c1200:	e28d2014 	add	r2, sp, #20
 13c1204:	e58d0018 	str	r0, [sp, #24]
 13c1208:	e58d0014 	str	r0, [sp, #20]
 13c120c:	e3a00c03 	mov	r0, #768	; 0x300
 13c1210:	ebdd2776 	bl	0xb0aff0
 13c1214:	e5981000 	ldr	r1, [r8]
 13c1218:	e2875048 	add	r5, r7, #72	; 0x48
 13c121c:	e1a00005 	mov	r0, r5
 13c1220:	e12fff31 	blx	r1
 13c1224:	e59d1014 	ldr	r1, [sp, #20]
 13c1228:	e5992000 	ldr	r2, [r9]
 13c122c:	e1a00005 	mov	r0, r5
 13c1230:	e3510000 	cmp	r1, #0
 13c1234:	13001001 	movwne	r1, #1
 13c1238:	e12fff32 	blx	r2
 13c123c:	e59a2000 	ldr	r2, [sl]
 13c1240:	e59d1014 	ldr	r1, [sp, #20]
 13c1244:	e1a00005 	mov	r0, r5
 13c1248:	e12fff32 	blx	r2
 13c124c:	e5962000 	ldr	r2, [r6]
 13c1250:	e1a00005 	mov	r0, r5
 13c1254:	e1a0100b 	mov	r1, fp
 13c1258:	e12fff32 	blx	r2
 13c125c:	e2844060 	add	r4, r4, #96	; 0x60
 13c1260:	e35400c0 	cmp	r4, #192	; 0xc0
 13c1264:	1affff93 	bne	0x13c10b8
 13c1268:	e28dd01c 	add	sp, sp, #28
 13c126c:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
 13c1270:	004805e8 	subeq	r0, r8, r8, ror #11
 13c1274:	004805dc 	ldrdeq	r0, [r8], #-92	; 0xffffffa4
 13c1278:	004805d0 	ldrdeq	r0, [r8], #-80	; 0xffffffb0
 13c127c:	004805c8 	subeq	r0, r8, r8, asr #11
 13c1280:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
 13c1284:	e24dd004 	sub	sp, sp, #4
 13c1288:	e59f0130 	ldr	r0, [pc, #304]	; 0x13c13c0
 13c128c:	e79f4000 	ldr	r4, [pc, r0]
 13c1290:	e1a00004 	mov	r0, r4
 13c1294:	ebcfa478 	bl	0x7aa47c
 13c1298:	e5901000 	ldr	r1, [r0]
 13c129c:	e594301c 	ldr	r3, [r4, #28]
 13c12a0:	e3a02010 	mov	r2, #16
 13c12a4:	e5917020 	ldr	r7, [r1, #32]
 13c12a8:	e3a01078 	mov	r1, #120	; 0x78
 13c12ac:	e12fff37 	blx	r7
 13c12b0:	e1a04000 	mov	r4, r0
 13c12b4:	e59f0108 	ldr	r0, [pc, #264]	; 0x13c13c4
 13c12b8:	e2848008 	add	r8, r4, #8
 13c12bc:	e79f0000 	ldr	r0, [pc, r0]
 13c12c0:	e2800008 	add	r0, r0, #8
 13c12c4:	e5840000 	str	r0, [r4]
 13c12c8:	e1a00008 	mov	r0, r8
 13c12cc:	ebd2a45e 	bl	0x86a44c
 13c12d0:	e59f00f0 	ldr	r0, [pc, #240]	; 0x13c13c8
 13c12d4:	e79f0000 	ldr	r0, [pc, r0]
 13c12d8:	e2800008 	add	r0, r0, #8
 13c12dc:	e5840008 	str	r0, [r4, #8]
 13c12e0:	e3a00000 	mov	r0, #0
 13c12e4:	e5c40050 	strb	r0, [r4, #80]	; 0x50
 13c12e8:	e5840068 	str	r0, [r4, #104]	; 0x68
 13c12ec:	e584006c 	str	r0, [r4, #108]	; 0x6c
 13c12f0:	e3a00001 	mov	r0, #1
 13c12f4:	e5c40070 	strb	r0, [r4, #112]	; 0x70
 13c12f8:	e59f00cc 	ldr	r0, [pc, #204]	; 0x13c13cc
 13c12fc:	e79f0000 	ldr	r0, [pc, r0]
 13c1300:	ebcfa45d 	bl	0x7aa47c
 13c1304:	e5901000 	ldr	r1, [r0]
 13c1308:	e3a02010 	mov	r2, #16
 13c130c:	e591301c 	ldr	r3, [r1, #28]
 13c1310:	e3a01000 	mov	r1, #0
 13c1314:	e12fff33 	blx	r3
 13c1318:	e1a07000 	mov	r7, r0
 13c131c:	e3a00007 	mov	r0, #7
 13c1320:	e3a02008 	mov	r2, #8
 13c1324:	e3e03000 	mvn	r3, #0
 13c1328:	e584706c 	str	r7, [r4, #108]	; 0x6c
 13c132c:	e5979018 	ldr	r9, [r7, #24]
 13c1330:	e597a01c 	ldr	sl, [r7, #28]
 13c1334:	e58d0000 	str	r0, [sp]
 13c1338:	e1a00008 	mov	r0, r8
 13c133c:	e289600f 	add	r6, r9, #15
 13c1340:	e7c3601f 	bfc	r6, #0, #4
 13c1344:	e086100a 	add	r1, r6, sl
 13c1348:	ebd2a4e4 	bl	0x86a6e0
 13c134c:	e59f007c 	ldr	r0, [pc, #124]	; 0x13c13d0
 13c1350:	e2848020 	add	r8, r4, #32
 13c1354:	e79f0000 	ldr	r0, [pc, r0]
 13c1358:	e5901000 	ldr	r1, [r0]
 13c135c:	e1a00008 	mov	r0, r8
 13c1360:	e12fff31 	blx	r1
 13c1364:	e1a05000 	mov	r5, r0
 13c1368:	e5970010 	ldr	r0, [r7, #16]
 13c136c:	e1a0200a 	mov	r2, sl
 13c1370:	e085b006 	add	fp, r5, r6
 13c1374:	e2876020 	add	r6, r7, #32
 13c1378:	e0861000 	add	r1, r6, r0
 13c137c:	e1a0000b 	mov	r0, fp
 13c1380:	eb00baaa 	bl	0x13efe30
 13c1384:	e5970014 	ldr	r0, [r7, #20]
 13c1388:	e1a02009 	mov	r2, r9
 13c138c:	e0861000 	add	r1, r6, r0
 13c1390:	e1a00005 	mov	r0, r5
 13c1394:	eb00baa5 	bl	0x13efe30
 13c1398:	e59f0034 	ldr	r0, [pc, #52]	; 0x13c13d4
 13c139c:	e584b060 	str	fp, [r4, #96]	; 0x60
 13c13a0:	e79f0000 	ldr	r0, [pc, r0]
 13c13a4:	e5901000 	ldr	r1, [r0]
 13c13a8:	e1a00008 	mov	r0, r8
 13c13ac:	e12fff31 	blx	r1
 13c13b0:	e1c405f8 	strd	r0, [r4, #88]	; 0x58
 13c13b4:	e1a00004 	mov	r0, r4
 13c13b8:	e28dd004 	add	sp, sp, #4
 13c13bc:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
 13c13c0:	00487530 	subeq	r7, r8, r0, lsr r5
 13c13c4:	00487504 	subeq	r7, r8, r4, lsl #10
 13c13c8:	00480898 	umaaleq	r0, r8, r8, r8
 13c13cc:	0048284c 	subeq	r2, r8, ip, asr #16
 13c13d0:	004800a4 	subeq	r0, r8, r4, lsr #1
 13c13d4:	0048005c 	subeq	r0, r8, ip, asr r0
 13c13d8:	e92d4070 	push	{r4, r5, r6, lr}
 13c13dc:	e1a05000 	mov	r5, r0
 13c13e0:	e59f0028 	ldr	r0, [pc, #40]	; 0x13c1410
 13c13e4:	e1a04001 	mov	r4, r1
 13c13e8:	e79f6000 	ldr	r6, [pc, r0]
 13c13ec:	e1a00006 	mov	r0, r6
 13c13f0:	ebcfa421 	bl	0x7aa47c
 13c13f4:	e5901000 	ldr	r1, [r0]
 13c13f8:	e596301c 	ldr	r3, [r6, #28]
 13c13fc:	e1a02004 	mov	r2, r4
 13c1400:	e591c020 	ldr	ip, [r1, #32]
 13c1404:	e1a01005 	mov	r1, r5
 13c1408:	e8bd4070 	pop	{r4, r5, r6, lr}
 13c140c:	e12fff1c 	bx	ip
 13c1410:	004873d4 	ldrdeq	r7, [r8], #-52	; 0xffffffcc
 13c1414:	e92d4010 	push	{r4, lr}
 13c1418:	e59f0068 	ldr	r0, [pc, #104]	; 0x13c1488
 13c141c:	e79f4000 	ldr	r4, [pc, r0]
 13c1420:	e1a00004 	mov	r0, r4
 13c1424:	ebcfa414 	bl	0x7aa47c
 13c1428:	e5901000 	ldr	r1, [r0]
 13c142c:	e594301c 	ldr	r3, [r4, #28]
 13c1430:	e3a02010 	mov	r2, #16
 13c1434:	e5914020 	ldr	r4, [r1, #32]
 13c1438:	e3a010d0 	mov	r1, #208	; 0xd0
 13c143c:	e12fff34 	blx	r4
 13c1440:	e1a04000 	mov	r4, r0
 13c1444:	e59f0040 	ldr	r0, [pc, #64]	; 0x13c148c
 13c1448:	e59f1040 	ldr	r1, [pc, #64]	; 0x13c1490
 13c144c:	e79f0000 	ldr	r0, [pc, r0]
 13c1450:	e79f1001 	ldr	r1, [pc, r1]
 13c1454:	e2800008 	add	r0, r0, #8
 13c1458:	e5840000 	str	r0, [r4]
 13c145c:	e3a0001f 	mov	r0, #31
 13c1460:	e58400c8 	str	r0, [r4, #200]	; 0xc8
 13c1464:	e2840008 	add	r0, r4, #8
 13c1468:	e5912000 	ldr	r2, [r1]
 13c146c:	e59f1020 	ldr	r1, [pc, #32]	; 0x13c1494
 13c1470:	e79f1001 	ldr	r1, [pc, r1]
 13c1474:	e5911000 	ldr	r1, [r1]
 13c1478:	e5911090 	ldr	r1, [r1, #144]	; 0x90
 13c147c:	e12fff32 	blx	r2
 13c1480:	e1a00004 	mov	r0, r4
 13c1484:	e8bd8010 	pop	{r4, pc}
 13c1488:	004873a8 	subeq	r7, r8, r8, lsr #7
 13c148c:	0048737c 	subeq	r7, r8, ip, ror r3
 13c1490:	0047ff20 	subeq	pc, r7, r0, lsr #30
 13c1494:	00477938 	subeq	r7, r7, r8, lsr r9
 13c1498:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
 13c149c:	e24dd004 	sub	sp, sp, #4
 13c14a0:	e1a04000 	mov	r4, r0
 13c14a4:	e59f0134 	ldr	r0, [pc, #308]	; 0x13c15e0
 13c14a8:	e1a06003 	mov	r6, r3
 13c14ac:	e1a0a002 	mov	sl, r2
 13c14b0:	e1a09001 	mov	r9, r1
 13c14b4:	e2848008 	add	r8, r4, #8
 13c14b8:	e79f0000 	ldr	r0, [pc, r0]
 13c14bc:	e2800008 	add	r0, r0, #8
 13c14c0:	e5840000 	str	r0, [r4]
 13c14c4:	e1a00008 	mov	r0, r8
 13c14c8:	ebd2a3df 	bl	0x86a44c
 13c14cc:	e59f0110 	ldr	r0, [pc, #272]	; 0x13c15e4
 13c14d0:	e3560001 	cmp	r6, #1
 13c14d4:	e3a0b000 	mov	fp, #0
 13c14d8:	e79f0000 	ldr	r0, [pc, r0]
 13c14dc:	e2800008 	add	r0, r0, #8
 13c14e0:	e5840008 	str	r0, [r4, #8]
 13c14e4:	e5c4b050 	strb	fp, [r4, #80]	; 0x50
 13c14e8:	e1c4a6f8 	strd	sl, [r4, #104]	; 0x68
 13c14ec:	e5c46070 	strb	r6, [r4, #112]	; 0x70
 13c14f0:	1a00000f 	bne	0x13c1534
 13c14f4:	e59f00ec 	ldr	r0, [pc, #236]	; 0x13c15e8
 13c14f8:	e79f0000 	ldr	r0, [pc, r0]
 13c14fc:	ebcfa3de 	bl	0x7aa47c
 13c1500:	e5901000 	ldr	r1, [r0]
 13c1504:	e3a02010 	mov	r2, #16
 13c1508:	e591301c 	ldr	r3, [r1, #28]
 13c150c:	e1a0100a 	mov	r1, sl
 13c1510:	e12fff33 	blx	r3
 13c1514:	e3590000 	cmp	r9, #0
 13c1518:	e584006c 	str	r0, [r4, #108]	; 0x6c
 13c151c:	0a000006 	beq	0x13c153c
 13c1520:	e1a01009 	mov	r1, r9
 13c1524:	e1a0200a 	mov	r2, sl
 13c1528:	eb00ba40 	bl	0x13efe30
 13c152c:	e594906c 	ldr	r9, [r4, #108]	; 0x6c
 13c1530:	ea000002 	b	0x13c1540
 13c1534:	e584906c 	str	r9, [r4, #108]	; 0x6c
 13c1538:	ea000000 	b	0x13c1540
 13c153c:	e1a09000 	mov	r9, r0
 13c1540:	e599b018 	ldr	fp, [r9, #24]
 13c1544:	e599a01c 	ldr	sl, [r9, #28]
 13c1548:	e3a00007 	mov	r0, #7
 13c154c:	e3a02008 	mov	r2, #8
 13c1550:	e3e03000 	mvn	r3, #0
 13c1554:	e58d0000 	str	r0, [sp]
 13c1558:	e1a00008 	mov	r0, r8
 13c155c:	e28b700f 	add	r7, fp, #15
 13c1560:	e7c3701f 	bfc	r7, #0, #4
 13c1564:	e087100a 	add	r1, r7, sl
 13c1568:	ebd2a45c 	bl	0x86a6e0
 13c156c:	e59f0078 	ldr	r0, [pc, #120]	; 0x13c15ec
 13c1570:	e2848020 	add	r8, r4, #32
 13c1574:	e79f0000 	ldr	r0, [pc, r0]
 13c1578:	e5901000 	ldr	r1, [r0]
 13c157c:	e1a00008 	mov	r0, r8
 13c1580:	e12fff31 	blx	r1
 13c1584:	e1a06000 	mov	r6, r0
 13c1588:	e5990010 	ldr	r0, [r9, #16]
 13c158c:	e2895020 	add	r5, r9, #32
 13c1590:	e1a0200a 	mov	r2, sl
 13c1594:	e0867007 	add	r7, r6, r7
 13c1598:	e0851000 	add	r1, r5, r0
 13c159c:	e1a00007 	mov	r0, r7
 13c15a0:	eb00ba22 	bl	0x13efe30
 13c15a4:	e5990014 	ldr	r0, [r9, #20]
 13c15a8:	e1a0200b 	mov	r2, fp
 13c15ac:	e0851000 	add	r1, r5, r0
 13c15b0:	e1a00006 	mov	r0, r6
 13c15b4:	eb00ba1d 	bl	0x13efe30
 13c15b8:	e59f0030 	ldr	r0, [pc, #48]	; 0x13c15f0
 13c15bc:	e5847060 	str	r7, [r4, #96]	; 0x60
 13c15c0:	e79f0000 	ldr	r0, [pc, r0]
 13c15c4:	e5901000 	ldr	r1, [r0]
 13c15c8:	e1a00008 	mov	r0, r8
 13c15cc:	e12fff31 	blx	r1
 13c15d0:	e1c405f8 	strd	r0, [r4, #88]	; 0x58
 13c15d4:	e1a00004 	mov	r0, r4
 13c15d8:	e28dd004 	add	sp, sp, #4
 13c15dc:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
 13c15e0:	00487308 	subeq	r7, r8, r8, lsl #6
 13c15e4:	00480694 	umaaleq	r0, r8, r4, r6
 13c15e8:	00482650 	subeq	r2, r8, r0, asr r6
 13c15ec:	0047fe84 	subeq	pc, r7, r4, lsl #29
 13c15f0:	0047fe3c 	subeq	pc, r7, ip, lsr lr	; <UNPREDICTABLE>
 13c15f4:	e92d4010 	push	{r4, lr}
 13c15f8:	e1a04000 	mov	r4, r0
 13c15fc:	e59f0058 	ldr	r0, [pc, #88]	; 0x13c165c
 13c1600:	e79f0000 	ldr	r0, [pc, r0]
 13c1604:	e2800008 	add	r0, r0, #8
 13c1608:	e5840000 	str	r0, [r4]
 13c160c:	e5d40070 	ldrb	r0, [r4, #112]	; 0x70
 13c1610:	e3500000 	cmp	r0, #0
 13c1614:	1594006c 	ldrne	r0, [r4, #108]	; 0x6c
 13c1618:	13500000 	cmpne	r0, #0
 13c161c:	0a000006 	beq	0x13c163c
 13c1620:	e59f0038 	ldr	r0, [pc, #56]	; 0x13c1660
 13c1624:	e79f0000 	ldr	r0, [pc, r0]
 13c1628:	ebcfa393 	bl	0x7aa47c
 13c162c:	e5902000 	ldr	r2, [r0]
 13c1630:	e594106c 	ldr	r1, [r4, #108]	; 0x6c
 13c1634:	e5922034 	ldr	r2, [r2, #52]	; 0x34
 13c1638:	e12fff32 	blx	r2
 13c163c:	e3a00000 	mov	r0, #0
 13c1640:	e5840068 	str	r0, [r4, #104]	; 0x68
 13c1644:	e584006c 	str	r0, [r4, #108]	; 0x6c
 13c1648:	e5c40070 	strb	r0, [r4, #112]	; 0x70
 13c164c:	e2840008 	add	r0, r4, #8
 13c1650:	ebd2a409 	bl	0x86a67c
 13c1654:	e1a00004 	mov	r0, r4
 13c1658:	e8bd8010 	pop	{r4, pc}
 13c165c:	004871c0 	subeq	r7, r8, r0, asr #3
 13c1660:	00482524 	subeq	r2, r8, r4, lsr #10
 13c1664:	e92d4010 	push	{r4, lr}
 13c1668:	e1a04000 	mov	r4, r0
 13c166c:	e59f0070 	ldr	r0, [pc, #112]	; 0x13c16e4
 13c1670:	e79f0000 	ldr	r0, [pc, r0]
 13c1674:	e2800008 	add	r0, r0, #8
 13c1678:	e5840000 	str	r0, [r4]
 13c167c:	e5d40070 	ldrb	r0, [r4, #112]	; 0x70
 13c1680:	e3500000 	cmp	r0, #0
 13c1684:	1594006c 	ldrne	r0, [r4, #108]	; 0x6c
 13c1688:	13500000 	cmpne	r0, #0
 13c168c:	0a000006 	beq	0x13c16ac
 13c1690:	e59f0050 	ldr	r0, [pc, #80]	; 0x13c16e8
 13c1694:	e79f0000 	ldr	r0, [pc, r0]
 13c1698:	ebcfa377 	bl	0x7aa47c
 13c169c:	e5902000 	ldr	r2, [r0]
 13c16a0:	e594106c 	ldr	r1, [r4, #108]	; 0x6c
 13c16a4:	e5922034 	ldr	r2, [r2, #52]	; 0x34
 13c16a8:	e12fff32 	blx	r2
 13c16ac:	e3a00000 	mov	r0, #0
 13c16b0:	e5840068 	str	r0, [r4, #104]	; 0x68
 13c16b4:	e584006c 	str	r0, [r4, #108]	; 0x6c
 13c16b8:	e5c40070 	strb	r0, [r4, #112]	; 0x70
 13c16bc:	e2840008 	add	r0, r4, #8
 13c16c0:	ebd2a3ed 	bl	0x86a67c
 13c16c4:	e59f0020 	ldr	r0, [pc, #32]	; 0x13c16ec
 13c16c8:	e79f0000 	ldr	r0, [pc, r0]
 13c16cc:	ebcfa36a 	bl	0x7aa47c
 13c16d0:	e5901000 	ldr	r1, [r0]
 13c16d4:	e5912034 	ldr	r2, [r1, #52]	; 0x34
 13c16d8:	e1a01004 	mov	r1, r4
 13c16dc:	e8bd4010 	pop	{r4, lr}
 13c16e0:	e12fff12 	bx	r2
 13c16e4:	00487150 	subeq	r7, r8, r0, asr r1
 13c16e8:	004824b4 	strheq	r2, [r8], #-68	; 0xffffffbc
 13c16ec:	004870f4 	strdeq	r7, [r8], #-4
 13c16f0:	e3500000 	cmp	r0, #0
 13c16f4:	012fff1e 	bxeq	lr
 13c16f8:	e5901000 	ldr	r1, [r0]
 13c16fc:	e5911004 	ldr	r1, [r1, #4]
 13c1700:	e12fff11 	bx	r1
 13c1704:	e5901000 	ldr	r1, [r0]
 13c1708:	e5911018 	ldr	r1, [r1, #24]
 13c170c:	e12fff11 	bx	r1
 13c1710:	e92d4010 	push	{r4, lr}
 13c1714:	e1a04000 	mov	r4, r0
 13c1718:	e59f0024 	ldr	r0, [pc, #36]	; 0x13c1744
 13c171c:	e79f0000 	ldr	r0, [pc, r0]
 13c1720:	e2801008 	add	r1, r0, #8
 13c1724:	e1a00004 	mov	r0, r4
 13c1728:	e4801008 	str	r1, [r0], #8
 13c172c:	e59f1014 	ldr	r1, [pc, #20]	; 0x13c1748
 13c1730:	e79f1001 	ldr	r1, [pc, r1]
 13c1734:	e5911000 	ldr	r1, [r1]
 13c1738:	e12fff31 	blx	r1
 13c173c:	e1a00004 	mov	r0, r4
 13c1740:	e8bd8010 	pop	{r4, pc}
 13c1744:	004870ac 	subeq	r7, r8, ip, lsr #1
 13c1748:	0047fc44 	subeq	pc, r7, r4, asr #24
 13c174c:	e92d4010 	push	{r4, lr}
 13c1750:	e1a04000 	mov	r4, r0
 13c1754:	e59f003c 	ldr	r0, [pc, #60]	; 0x13c1798
 13c1758:	e79f0000 	ldr	r0, [pc, r0]
 13c175c:	e2801008 	add	r1, r0, #8
 13c1760:	e1a00004 	mov	r0, r4
 13c1764:	e4801008 	str	r1, [r0], #8
 13c1768:	e59f102c 	ldr	r1, [pc, #44]	; 0x13c179c
 13c176c:	e79f1001 	ldr	r1, [pc, r1]
 13c1770:	e5911000 	ldr	r1, [r1]
 13c1774:	e12fff31 	blx	r1
 13c1778:	e59f0020 	ldr	r0, [pc, #32]	; 0x13c17a0
 13c177c:	e79f0000 	ldr	r0, [pc, r0]
 13c1780:	ebcfa33d 	bl	0x7aa47c
 13c1784:	e5901000 	ldr	r1, [r0]
 13c1788:	e5912034 	ldr	r2, [r1, #52]	; 0x34
 13c178c:	e1a01004 	mov	r1, r4
 13c1790:	e8bd4010 	pop	{r4, lr}
 13c1794:	e12fff12 	bx	r2
 13c1798:	00487070 	subeq	r7, r8, r0, ror r0
 13c179c:	0047fc08 	subeq	pc, r7, r8, lsl #24
 13c17a0:	00487048 	subeq	r7, r8, r8, asr #32
 13c17a4:	e92d47f0 	push	{r4, r5, r6, r7, r8, r9, sl, lr}
 13c17a8:	e24dde12 	sub	sp, sp, #288	; 0x120
 13c17ac:	e1a0500d 	mov	r5, sp
 13c17b0:	e1a07000 	mov	r7, r0
 13c17b4:	e1a08003 	mov	r8, r3
 13c17b8:	e1a06002 	mov	r6, r2
 13c17bc:	e1a04001 	mov	r4, r1
 13c17c0:	e1a00005 	mov	r0, r5
 13c17c4:	ebd2a320 	bl	0x86a44c
 13c17c8:	e2850020 	add	r0, r5, #32
 13c17cc:	ebd2a31e 	bl	0x86a44c
 13c17d0:	e2850040 	add	r0, r5, #64	; 0x40
 13c17d4:	ebd2a31c 	bl	0x86a44c
 13c17d8:	e2850060 	add	r0, r5, #96	; 0x60
 13c17dc:	ebd2a31a 	bl	0x86a44c
 13c17e0:	e2850080 	add	r0, r5, #128	; 0x80
 13c17e4:	ebd2a318 	bl	0x86a44c
 13c17e8:	e28500a0 	add	r0, r5, #160	; 0xa0
 13c17ec:	ebd2a316 	bl	0x86a44c
 13c17f0:	e3570000 	cmp	r7, #0
 13c17f4:	0a000007 	beq	0x13c1818
 13c17f8:	e2873058 	add	r3, r7, #88	; 0x58
 13c17fc:	e3a05001 	mov	r5, #1
 13c1800:	e28dc0c0 	add	ip, sp, #192	; 0xc0
 13c1804:	e893000f 	ldm	r3, {r0, r1, r2, r3}
 13c1808:	e88c000f 	stm	ip, {r0, r1, r2, r3}
 13c180c:	e3540000 	cmp	r4, #0
 13c1810:	1a000003 	bne	0x13c1824
 13c1814:	ea00000d 	b	0x13c1850
 13c1818:	e3a05000 	mov	r5, #0
 13c181c:	e3540000 	cmp	r4, #0
 13c1820:	0a00000a 	beq	0x13c1850
 13c1824:	e2843058 	add	r3, r4, #88	; 0x58
 13c1828:	e28d70c0 	add	r7, sp, #192	; 0xc0
 13c182c:	e2854001 	add	r4, r5, #1
 13c1830:	e893000f 	ldm	r3, {r0, r1, r2, r3}
 13c1834:	e7870205 	str	r0, [r7, r5, lsl #4]
 13c1838:	e0870205 	add	r0, r7, r5, lsl #4
 13c183c:	e3855002 	orr	r5, r5, #2
 13c1840:	e980000e 	stmib	r0, {r1, r2, r3}
 13c1844:	e3560000 	cmp	r6, #0
 13c1848:	1a000003 	bne	0x13c185c
 13c184c:	ea00000a 	b	0x13c187c
 13c1850:	e1a04005 	mov	r4, r5
 13c1854:	e3560000 	cmp	r6, #0
 13c1858:	0a000007 	beq	0x13c187c
 13c185c:	e2863058 	add	r3, r6, #88	; 0x58
 13c1860:	e28d70c0 	add	r7, sp, #192	; 0xc0
 13c1864:	e3855004 	orr	r5, r5, #4
 13c1868:	e893000f 	ldm	r3, {r0, r1, r2, r3}
 13c186c:	e7870204 	str	r0, [r7, r4, lsl #4]
 13c1870:	e0870204 	add	r0, r7, r4, lsl #4
 13c1874:	e2844001 	add	r4, r4, #1
 13c1878:	e980000e 	stmib	r0, {r1, r2, r3}
 13c187c:	e59d0140 	ldr	r0, [sp, #320]	; 0x140
 13c1880:	e3580000 	cmp	r8, #0
 13c1884:	0a000007 	beq	0x13c18a8
 13c1888:	e2887058 	add	r7, r8, #88	; 0x58
 13c188c:	e28d60c0 	add	r6, sp, #192	; 0xc0
 13c1890:	e3855008 	orr	r5, r5, #8
 13c1894:	e897008e 	ldm	r7, {r1, r2, r3, r7}
 13c1898:	e7861204 	str	r1, [r6, r4, lsl #4]
 13c189c:	e0861204 	add	r1, r6, r4, lsl #4
 13c18a0:	e2844001 	add	r4, r4, #1
 13c18a4:	e981008c 	stmib	r1, {r2, r3, r7}
 13c18a8:	e59d1144 	ldr	r1, [sp, #324]	; 0x144
 13c18ac:	e3500000 	cmp	r0, #0
 13c18b0:	0a000009 	beq	0x13c18dc
 13c18b4:	e2807058 	add	r7, r0, #88	; 0x58
 13c18b8:	e28d60c0 	add	r6, sp, #192	; 0xc0
 13c18bc:	e3855010 	orr	r5, r5, #16
 13c18c0:	e897008c 	ldm	r7, {r2, r3, r7}
 13c18c4:	e5900064 	ldr	r0, [r0, #100]	; 0x64
 13c18c8:	e7862204 	str	r2, [r6, r4, lsl #4]
 13c18cc:	e0862204 	add	r2, r6, r4, lsl #4
 13c18d0:	e2844001 	add	r4, r4, #1
 13c18d4:	e9820088 	stmib	r2, {r3, r7}
 13c18d8:	e582000c 	str	r0, [r2, #12]
 13c18dc:	e3510000 	cmp	r1, #0
 13c18e0:	0a000009 	beq	0x13c190c
 13c18e4:	e2813058 	add	r3, r1, #88	; 0x58
 13c18e8:	e28d70c0 	add	r7, sp, #192	; 0xc0
 13c18ec:	e3855020 	orr	r5, r5, #32
 13c18f0:	e893000d 	ldm	r3, {r0, r2, r3}
 13c18f4:	e5911064 	ldr	r1, [r1, #100]	; 0x64
 13c18f8:	e7870204 	str	r0, [r7, r4, lsl #4]
 13c18fc:	e0870204 	add	r0, r7, r4, lsl #4
 13c1900:	e2844001 	add	r4, r4, #1
 13c1904:	e980000c 	stmib	r0, {r2, r3}
 13c1908:	e580100c 	str	r1, [r0, #12]
 13c190c:	e3a08000 	mov	r8, #0
 13c1910:	e3540000 	cmp	r4, #0
 13c1914:	0a00002c 	beq	0x13c19cc
 13c1918:	e59f00b8 	ldr	r0, [pc, #184]	; 0x13c19d8
 13c191c:	e79f6000 	ldr	r6, [pc, r0]
 13c1920:	e1a00006 	mov	r0, r6
 13c1924:	ebcfa2d4 	bl	0x7aa47c
 13c1928:	e5901000 	ldr	r1, [r0]
 13c192c:	e596301c 	ldr	r3, [r6, #28]
 13c1930:	e3a02010 	mov	r2, #16
 13c1934:	e5917020 	ldr	r7, [r1, #32]
 13c1938:	e3a010d0 	mov	r1, #208	; 0xd0
 13c193c:	e12fff37 	blx	r7
 13c1940:	e1a06000 	mov	r6, r0
 13c1944:	e59f0090 	ldr	r0, [pc, #144]	; 0x13c19dc
 13c1948:	e2867008 	add	r7, r6, #8
 13c194c:	e79f0000 	ldr	r0, [pc, r0]
 13c1950:	e2800008 	add	r0, r0, #8
 13c1954:	e5860000 	str	r0, [r6]
 13c1958:	e3a0001f 	mov	r0, #31
 13c195c:	e58600c8 	str	r0, [r6, #200]	; 0xc8
 13c1960:	e59f0078 	ldr	r0, [pc, #120]	; 0x13c19e0
 13c1964:	e79f0000 	ldr	r0, [pc, r0]
 13c1968:	e5902000 	ldr	r2, [r0]
 13c196c:	e59f0070 	ldr	r0, [pc, #112]	; 0x13c19e4
 13c1970:	e79f0000 	ldr	r0, [pc, r0]
 13c1974:	e5900000 	ldr	r0, [r0]
 13c1978:	e5901090 	ldr	r1, [r0, #144]	; 0x90
 13c197c:	e1a00007 	mov	r0, r7
 13c1980:	e12fff32 	blx	r2
 13c1984:	e59f005c 	ldr	r0, [pc, #92]	; 0x13c19e8
 13c1988:	e28d20c0 	add	r2, sp, #192	; 0xc0
 13c198c:	e1a01004 	mov	r1, r4
 13c1990:	e79f0000 	ldr	r0, [pc, r0]
 13c1994:	e5903000 	ldr	r3, [r0]
 13c1998:	e1a00007 	mov	r0, r7
 13c199c:	e12fff33 	blx	r3
 13c19a0:	e3500001 	cmp	r0, #1
 13c19a4:	1a000002 	bne	0x13c19b4
 13c19a8:	e1a08006 	mov	r8, r6
 13c19ac:	e58650c8 	str	r5, [r6, #200]	; 0xc8
 13c19b0:	ea000005 	b	0x13c19cc
 13c19b4:	e3560000 	cmp	r6, #0
 13c19b8:	0a000003 	beq	0x13c19cc
 13c19bc:	e5960000 	ldr	r0, [r6]
 13c19c0:	e5901004 	ldr	r1, [r0, #4]
 13c19c4:	e1a00006 	mov	r0, r6
 13c19c8:	e12fff31 	blx	r1
 13c19cc:	e1a00008 	mov	r0, r8
 13c19d0:	e28dde12 	add	sp, sp, #288	; 0x120
 13c19d4:	e8bd87f0 	pop	{r4, r5, r6, r7, r8, r9, sl, pc}
 13c19d8:	00486ea8 	subeq	r6, r8, r8, lsr #29
 13c19dc:	00486e7c 	subeq	r6, r8, ip, ror lr
 13c19e0:	0047fa0c 	subeq	pc, r7, ip, lsl #20
 13c19e4:	00477438 	subeq	r7, r7, r8, lsr r4
 13c19e8:	0047f9ec 	subeq	pc, r7, ip, ror #19
 13c19ec:	e92d41f0 	push	{r4, r5, r6, r7, r8, lr}
 13c19f0:	e1a04000 	mov	r4, r0
 13c19f4:	e3a00000 	mov	r0, #0
 13c19f8:	e1a05003 	mov	r5, r3
 13c19fc:	e5840100 	str	r0, [r4, #256]	; 0x100
 13c1a00:	e5840204 	str	r0, [r4, #516]	; 0x204
 13c1a04:	e5840248 	str	r0, [r4, #584]	; 0x248
 13c1a08:	e3150001 	tst	r5, #1
 13c1a0c:	e591706c 	ldr	r7, [r1, #108]	; 0x6c
 13c1a10:	e5970004 	ldr	r0, [r7, #4]
