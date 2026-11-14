
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-343a38.bin:     file format binary


Disassembly of section .data:

00343a38 <.data>:
  343a38:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
  343a3c:	e28db01c 	add	fp, sp, #28
  343a40:	e24dd04c 	sub	sp, sp, #76	; 0x4c
  343a44:	e1a0a002 	mov	sl, r2
  343a48:	e1a06001 	mov	r6, r1
  343a4c:	e1a05000 	mov	r5, r0
  343a50:	e35a0000 	cmp	sl, #0
  343a54:	0a00002e 	beq	0x343b14
  343a58:	e3a00a01 	mov	r0, #4096	; 0x1000
  343a5c:	e3a04000 	mov	r4, #0
  343a60:	e3a01000 	mov	r1, #0
  343a64:	e3a02000 	mov	r2, #0
  343a68:	e50b0028 	str	r0, [fp, #-40]	; 0xffffffd8
  343a6c:	e1a0000a 	mov	r0, sl
  343a70:	e50b402c 	str	r4, [fp, #-44]	; 0xffffffd4
  343a74:	eb006d03 	bl	0x35ee88
  343a78:	e50b4030 	str	r4, [fp, #-48]	; 0xffffffd0
  343a7c:	e5950004 	ldr	r0, [r5, #4]
  343a80:	e3500000 	cmp	r0, #0
  343a84:	0a000024 	beq	0x343b1c
  343a88:	e28d4034 	add	r4, sp, #52	; 0x34
  343a8c:	e1a00004 	mov	r0, r4
  343a90:	eb006d6e 	bl	0x35f050
  343a94:	e1a00005 	mov	r0, r5
  343a98:	e1a01006 	mov	r1, r6
  343a9c:	e1a02004 	mov	r2, r4
  343aa0:	eb007217 	bl	0x360304
  343aa4:	e3a07102 	mov	r7, #-2147483648	; 0x80000000
  343aa8:	e3500000 	cmp	r0, #0
  343aac:	e50b0028 	str	r0, [fp, #-40]	; 0xffffffd8
  343ab0:	1a000011 	bne	0x343afc
  343ab4:	e28d1034 	add	r1, sp, #52	; 0x34
  343ab8:	e1a00005 	mov	r0, r5
  343abc:	eb007219 	bl	0x360328
  343ac0:	e5950090 	ldr	r0, [r5, #144]	; 0x90
  343ac4:	e3500002 	cmp	r0, #2
  343ac8:	05d50028 	ldrbeq	r0, [r5, #40]	; 0x28
  343acc:	03500000 	cmpeq	r0, #0
  343ad0:	0a00001e 	beq	0x343b50
  343ad4:	e5950004 	ldr	r0, [r5, #4]
  343ad8:	e24b2030 	sub	r2, fp, #48	; 0x30
  343adc:	e1a01006 	mov	r1, r6
  343ae0:	eb005ea5 	bl	0x35b57c
  343ae4:	e3500000 	cmp	r0, #0
  343ae8:	0a000064 	beq	0x343c80
  343aec:	e1a0000a 	mov	r0, sl
  343af0:	e3a01000 	mov	r1, #0
  343af4:	e3a02000 	mov	r2, #0
  343af8:	eb006ce2 	bl	0x35ee88
  343afc:	e28d4034 	add	r4, sp, #52	; 0x34
  343b00:	e1a00004 	mov	r0, r4
  343b04:	eb006e62 	bl	0x35f494
  343b08:	e1a00004 	mov	r0, r4
  343b0c:	eb006d55 	bl	0x35f068
  343b10:	ea000002 	b	0x343b20
  343b14:	e301400b 	movw	r4, #4107	; 0x100b
  343b18:	ea000009 	b	0x343b44
  343b1c:	e3a07102 	mov	r7, #-2147483648	; 0x80000000
  343b20:	e24b0028 	sub	r0, fp, #40	; 0x28
  343b24:	e1a01007 	mov	r1, r7
  343b28:	eb006c9d 	bl	0x35eda4
  343b2c:	e51b4028 	ldr	r4, [fp, #-40]	; 0xffffffd8
  343b30:	e51b0030 	ldr	r0, [fp, #-48]	; 0xffffffd0
  343b34:	e3500000 	cmp	r0, #0
  343b38:	0a000001 	beq	0x343b44
  343b3c:	e24b1030 	sub	r1, fp, #48	; 0x30
  343b40:	eb002c0b 	bl	0x34eb74
  343b44:	e1a00004 	mov	r0, r4
  343b48:	e24bd01c 	sub	sp, fp, #28
  343b4c:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
  343b50:	e5950088 	ldr	r0, [r5, #136]	; 0x88
  343b54:	e3014006 	movw	r4, #4102	; 0x1006
  343b58:	e3500003 	cmp	r0, #3
  343b5c:	1a00010e 	bne	0x343f9c
  343b60:	e1a00005 	mov	r0, r5
  343b64:	e30a2aab 	movw	r2, #43691	; 0xaaab
  343b68:	e5b080a0 	ldr	r8, [r0, #160]!	; 0xa0
  343b6c:	e34a2aaa 	movt	r2, #43690	; 0xaaaa
  343b70:	e5901004 	ldr	r1, [r0, #4]
  343b74:	e0411008 	sub	r1, r1, r8
  343b78:	e1a011c1 	asr	r1, r1, #3
  343b7c:	e0010291 	mul	r1, r1, r2
  343b80:	e1510006 	cmp	r1, r6
  343b84:	9a000107 	bls	0x343fa8
  343b88:	e595001c 	ldr	r0, [r5, #28]
  343b8c:	e58d0030 	str	r0, [sp, #48]	; 0x30
  343b90:	e5950020 	ldr	r0, [r5, #32]
  343b94:	e58d002c 	str	r0, [sp, #44]	; 0x2c
  343b98:	e5950024 	ldr	r0, [r5, #36]	; 0x24
  343b9c:	e58d0028 	str	r0, [sp, #40]	; 0x28
  343ba0:	e1a0000a 	mov	r0, sl
  343ba4:	eb006ca5 	bl	0x35ee40
  343ba8:	e1a04000 	mov	r4, r0
  343bac:	e3a00a01 	mov	r0, #4096	; 0x1000
  343bb0:	e3540000 	cmp	r4, #0
  343bb4:	e50b0020 	str	r0, [fp, #-32]	; 0xffffffe0
  343bb8:	0a000048 	beq	0x343ce0
  343bbc:	e5950090 	ldr	r0, [r5, #144]	; 0x90
  343bc0:	e3a07000 	mov	r7, #0
  343bc4:	e3500002 	cmp	r0, #2
  343bc8:	1a000014 	bne	0x343c20
  343bcc:	e5950098 	ldr	r0, [r5, #152]	; 0x98
  343bd0:	e3500000 	cmp	r0, #0
  343bd4:	0a000011 	beq	0x343c20
  343bd8:	e3a01000 	mov	r1, #0
  343bdc:	e50b1024 	str	r1, [fp, #-36]	; 0xffffffdc
  343be0:	e5951004 	ldr	r1, [r5, #4]
  343be4:	e3510000 	cmp	r1, #0
  343be8:	0a000003 	beq	0x343bfc
  343bec:	e1a00001 	mov	r0, r1
  343bf0:	e1a01006 	mov	r1, r6
  343bf4:	eb006e05 	bl	0x35f410
  343bf8:	e5950098 	ldr	r0, [r5, #152]	; 0x98
  343bfc:	e24b1024 	sub	r1, fp, #36	; 0x24
  343c00:	e1a02004 	mov	r2, r4
  343c04:	eb0071c4 	bl	0x36031c
  343c08:	e1a07000 	mov	r7, r0
  343c0c:	e3570000 	cmp	r7, #0
  343c10:	1a000002 	bne	0x343c20
  343c14:	e5950098 	ldr	r0, [r5, #152]	; 0x98
  343c18:	e51b1024 	ldr	r1, [fp, #-36]	; 0xffffffdc
  343c1c:	eb006e07 	bl	0x35f440
  343c20:	e24b0020 	sub	r0, fp, #32
  343c24:	e1a01007 	mov	r1, r7
  343c28:	eb006c5d 	bl	0x35eda4
  343c2c:	e51b4020 	ldr	r4, [fp, #-32]	; 0xffffffe0
  343c30:	e3540000 	cmp	r4, #0
  343c34:	e50b4028 	str	r4, [fp, #-40]	; 0xffffffd8
  343c38:	1a0000d7 	bne	0x343f9c
  343c3c:	e5950098 	ldr	r0, [r5, #152]	; 0x98
  343c40:	e3500000 	cmp	r0, #0
  343c44:	0a000070 	beq	0x343e0c
  343c48:	e28d1030 	add	r1, sp, #48	; 0x30
  343c4c:	e28d202c 	add	r2, sp, #44	; 0x2c
  343c50:	e28d3028 	add	r3, sp, #40	; 0x28
  343c54:	eb006dfc 	bl	0x35f44c
  343c58:	e0860086 	add	r0, r6, r6, lsl #1
  343c5c:	e59d1030 	ldr	r1, [sp, #48]	; 0x30
  343c60:	e0880180 	add	r0, r8, r0, lsl #3
  343c64:	e5801004 	str	r1, [r0, #4]
  343c68:	e59d102c 	ldr	r1, [sp, #44]	; 0x2c
  343c6c:	e5801008 	str	r1, [r0, #8]
  343c70:	e59d1028 	ldr	r1, [sp, #40]	; 0x28
  343c74:	e580100c 	str	r1, [r0, #12]
  343c78:	e51b4028 	ldr	r4, [fp, #-40]	; 0xffffffd8
  343c7c:	ea0000c6 	b	0x343f9c
  343c80:	e51b0030 	ldr	r0, [fp, #-48]	; 0xffffffd0
  343c84:	e3500000 	cmp	r0, #0
  343c88:	0affff97 	beq	0x343aec
  343c8c:	e590601c 	ldr	r6, [r0, #28]
  343c90:	e5904020 	ldr	r4, [r0, #32]
  343c94:	e1a0000a 	mov	r0, sl
  343c98:	e1a01006 	mov	r1, r6
  343c9c:	e1a02004 	mov	r2, r4
  343ca0:	eb006c78 	bl	0x35ee88
  343ca4:	e3a07000 	mov	r7, #0
  343ca8:	e3540000 	cmp	r4, #0
  343cac:	0affff92 	beq	0x343afc
  343cb0:	e5d50028 	ldrb	r0, [r5, #40]	; 0x28
  343cb4:	e3500000 	cmp	r0, #0
  343cb8:	0a00000b 	beq	0x343cec
  343cbc:	e1a0000a 	mov	r0, sl
  343cc0:	eb006c5e 	bl	0x35ee40
  343cc4:	e51b1030 	ldr	r1, [fp, #-48]	; 0xffffffd0
  343cc8:	e0800006 	add	r0, r0, r6
  343ccc:	e1a02004 	mov	r2, r4
  343cd0:	e5911014 	ldr	r1, [r1, #20]
  343cd4:	e0811006 	add	r1, r1, r6
  343cd8:	eb002b24 	bl	0x34e970
  343cdc:	eaffff86 	b	0x343afc
  343ce0:	e301400b 	movw	r4, #4107	; 0x100b
  343ce4:	e50b4028 	str	r4, [fp, #-40]	; 0xffffffd8
  343ce8:	ea0000ab 	b	0x343f9c
  343cec:	e59f02b8 	ldr	r0, [pc, #696]	; 0x343fac
  343cf0:	e28d4034 	add	r4, sp, #52	; 0x34
  343cf4:	e3a08000 	mov	r8, #0
  343cf8:	e24b2020 	sub	r2, fp, #32
  343cfc:	e50b8020 	str	r8, [fp, #-32]	; 0xffffffe0
  343d00:	e50b8024 	str	r8, [fp, #-36]	; 0xffffffdc
  343d04:	e58d8030 	str	r8, [sp, #48]	; 0x30
  343d08:	e58d802c 	str	r8, [sp, #44]	; 0x2c
  343d0c:	e08f1000 	add	r1, pc, r0
  343d10:	e1a00004 	mov	r0, r4
  343d14:	eb006d96 	bl	0x35f374
  343d18:	e59f0290 	ldr	r0, [pc, #656]	; 0x343fb0
  343d1c:	e24b2024 	sub	r2, fp, #36	; 0x24
  343d20:	e08f1000 	add	r1, pc, r0
  343d24:	e1a00004 	mov	r0, r4
  343d28:	eb006d91 	bl	0x35f374
  343d2c:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  343d30:	e3500001 	cmp	r0, #1
  343d34:	ba000036 	blt	0x343e14
  343d38:	e51b0024 	ldr	r0, [fp, #-36]	; 0xffffffdc
  343d3c:	e3a07000 	mov	r7, #0
  343d40:	e3500001 	cmp	r0, #1
  343d44:	ba000091 	blt	0x343f90
  343d48:	e59f0264 	ldr	r0, [pc, #612]	; 0x343fb4
  343d4c:	e28d2030 	add	r2, sp, #48	; 0x30
  343d50:	e08f1000 	add	r1, pc, r0
  343d54:	e28d0034 	add	r0, sp, #52	; 0x34
  343d58:	eb006d85 	bl	0x35f374
  343d5c:	e3500000 	cmp	r0, #0
  343d60:	1a000003 	bne	0x343d74
  343d64:	e51b0020 	ldr	r0, [fp, #-32]	; 0xffffffe0
  343d68:	e280000f 	add	r0, r0, #15
  343d6c:	e7c3001f 	bfc	r0, #0, #4
  343d70:	e58d0030 	str	r0, [sp, #48]	; 0x30
  343d74:	e59f023c 	ldr	r0, [pc, #572]	; 0x343fb8
  343d78:	e28d202c 	add	r2, sp, #44	; 0x2c
  343d7c:	e08f1000 	add	r1, pc, r0
  343d80:	e28d0034 	add	r0, sp, #52	; 0x34
  343d84:	eb006d7a 	bl	0x35f374
  343d88:	e51b7024 	ldr	r7, [fp, #-36]	; 0xffffffdc
  343d8c:	e3500000 	cmp	r0, #0
  343d90:	e51b8020 	ldr	r8, [fp, #-32]	; 0xffffffe0
  343d94:	0287000f 	addeq	r0, r7, #15
  343d98:	07c3001f 	bfceq	r0, #0, #4
  343d9c:	058d002c 	streq	r0, [sp, #44]	; 0x2c
  343da0:	e3580000 	cmp	r8, #0
  343da4:	13570000 	cmpne	r7, #0
  343da8:	0a00001b 	beq	0x343e1c
  343dac:	e51b0030 	ldr	r0, [fp, #-48]	; 0xffffffd0
  343db0:	e59d9030 	ldr	r9, [sp, #48]	; 0x30
  343db4:	e5904014 	ldr	r4, [r0, #20]
  343db8:	e59d002c 	ldr	r0, [sp, #44]	; 0x2c
  343dbc:	e58d0020 	str	r0, [sp, #32]
  343dc0:	e1a0000a 	mov	r0, sl
  343dc4:	eb006c1d 	bl	0x35ee40
  343dc8:	e58d6024 	str	r6, [sp, #36]	; 0x24
  343dcc:	e0801006 	add	r1, r0, r6
  343dd0:	e0843006 	add	r3, r4, r6
  343dd4:	e5950088 	ldr	r0, [r5, #136]	; 0x88
  343dd8:	e3500004 	cmp	r0, #4
  343ddc:	0a000014 	beq	0x343e34
  343de0:	e3a02000 	mov	r2, #0
  343de4:	e3500002 	cmp	r0, #2
  343de8:	1a000063 	bne	0x343f7c
  343dec:	e24b002c 	sub	r0, fp, #44	; 0x2c
  343df0:	e1a02008 	mov	r2, r8
  343df4:	e58d000c 	str	r0, [sp, #12]
  343df8:	e58d3000 	str	r3, [sp]
  343dfc:	e1a03007 	mov	r3, r7
  343e00:	eb007142 	bl	0x360310
  343e04:	e51b202c 	ldr	r2, [fp, #-44]	; 0xffffffd4
  343e08:	ea00005b 	b	0x343f7c
  343e0c:	e3a04000 	mov	r4, #0
  343e10:	ea000061 	b	0x343f9c
  343e14:	e3a07000 	mov	r7, #0
  343e18:	ea00005c 	b	0x343f90
  343e1c:	e1a0000a 	mov	r0, sl
  343e20:	e3a01000 	mov	r1, #0
  343e24:	e3a02000 	mov	r2, #0
  343e28:	eb006c16 	bl	0x35ee88
  343e2c:	e3a07102 	mov	r7, #-2147483648	; 0x80000000
  343e30:	ea000055 	b	0x343f8c
  343e34:	e2470001 	sub	r0, r7, #1
  343e38:	e2172003 	ands	r2, r7, #3
  343e3c:	e3a06000 	mov	r6, #0
  343e40:	e1a04001 	mov	r4, r1
  343e44:	e1a05003 	mov	r5, r3
  343e48:	e58d701c 	str	r7, [sp, #28]
  343e4c:	e58d1010 	str	r1, [sp, #16]
  343e50:	e58d3014 	str	r3, [sp, #20]
  343e54:	e58d0018 	str	r0, [sp, #24]
  343e58:	0a000009 	beq	0x343e84
  343e5c:	e1a07002 	mov	r7, r2
  343e60:	e1a00004 	mov	r0, r4
  343e64:	e1a01005 	mov	r1, r5
  343e68:	e1a02008 	mov	r2, r8
  343e6c:	eb002abf 	bl	0x34e970
  343e70:	e2866001 	add	r6, r6, #1
  343e74:	e0844008 	add	r4, r4, r8
  343e78:	e0855009 	add	r5, r5, r9
  343e7c:	e1570006 	cmp	r7, r6
  343e80:	1afffff6 	bne	0x343e60
  343e84:	e59d0018 	ldr	r0, [sp, #24]
  343e88:	e3500003 	cmp	r0, #3
  343e8c:	3a00001b 	bcc	0x343f00
  343e90:	e59d001c 	ldr	r0, [sp, #28]
  343e94:	e0406006 	sub	r6, r0, r6
  343e98:	e1a00004 	mov	r0, r4
  343e9c:	e1a01005 	mov	r1, r5
  343ea0:	e1a02008 	mov	r2, r8
  343ea4:	eb002ab1 	bl	0x34e970
  343ea8:	e0844008 	add	r4, r4, r8
  343eac:	e0855009 	add	r5, r5, r9
  343eb0:	e1a02008 	mov	r2, r8
  343eb4:	e1a00004 	mov	r0, r4
  343eb8:	e1a01005 	mov	r1, r5
  343ebc:	eb002aab 	bl	0x34e970
  343ec0:	e0844008 	add	r4, r4, r8
  343ec4:	e0855009 	add	r5, r5, r9
  343ec8:	e1a02008 	mov	r2, r8
  343ecc:	e1a00004 	mov	r0, r4
  343ed0:	e1a01005 	mov	r1, r5
  343ed4:	eb002aa5 	bl	0x34e970
  343ed8:	e0844008 	add	r4, r4, r8
  343edc:	e0855009 	add	r5, r5, r9
  343ee0:	e1a02008 	mov	r2, r8
  343ee4:	e1a00004 	mov	r0, r4
  343ee8:	e1a01005 	mov	r1, r5
  343eec:	eb002a9f 	bl	0x34e970
  343ef0:	e0855009 	add	r5, r5, r9
  343ef4:	e0844008 	add	r4, r4, r8
  343ef8:	e2566004 	subs	r6, r6, #4
  343efc:	1affffe5 	bne	0x343e98
  343f00:	e59d101c 	ldr	r1, [sp, #28]
  343f04:	e59d2014 	ldr	r2, [sp, #20]
  343f08:	e0000891 	mul	r0, r1, r8
  343f0c:	e58d0018 	str	r0, [sp, #24]
  343f10:	e0810fa1 	add	r0, r1, r1, lsr #31
  343f14:	e1a070c0 	asr	r7, r0, #1
  343f18:	e2810001 	add	r0, r1, #1
  343f1c:	e3500003 	cmp	r0, #3
  343f20:	3a00000f 	bcc	0x343f64
  343f24:	e59d0020 	ldr	r0, [sp, #32]
  343f28:	e59d1010 	ldr	r1, [sp, #16]
  343f2c:	e59d3018 	ldr	r3, [sp, #24]
  343f30:	e3a06000 	mov	r6, #0
  343f34:	e0000990 	mul	r0, r0, r9
  343f38:	e0814003 	add	r4, r1, r3
  343f3c:	e0825000 	add	r5, r2, r0
  343f40:	e1a00004 	mov	r0, r4
  343f44:	e1a01005 	mov	r1, r5
  343f48:	e1a02008 	mov	r2, r8
  343f4c:	eb002a87 	bl	0x34e970
  343f50:	e2866001 	add	r6, r6, #1
  343f54:	e0844008 	add	r4, r4, r8
  343f58:	e0855009 	add	r5, r5, r9
  343f5c:	e1560007 	cmp	r6, r7
  343f60:	3afffff6 	bcc	0x343f40
  343f64:	e0880fa8 	add	r0, r8, r8, lsr #31
  343f68:	e59d1018 	ldr	r1, [sp, #24]
  343f6c:	e1a000a0 	lsr	r0, r0, #1
  343f70:	e0000790 	mul	r0, r0, r7
  343f74:	e0812080 	add	r2, r1, r0, lsl #1
  343f78:	e50b202c 	str	r2, [fp, #-44]	; 0xffffffd4
  343f7c:	e59d1024 	ldr	r1, [sp, #36]	; 0x24
  343f80:	e1a0000a 	mov	r0, sl
  343f84:	eb006bbf 	bl	0x35ee88
  343f88:	e3a07000 	mov	r7, #0
  343f8c:	e3a08001 	mov	r8, #1
  343f90:	e301400b 	movw	r4, #4107	; 0x100b
  343f94:	e3580000 	cmp	r8, #0
  343f98:	1afffed7 	bne	0x343afc
  343f9c:	e28d0034 	add	r0, sp, #52	; 0x34
  343fa0:	eb006c30 	bl	0x35f068
  343fa4:	eafffee1 	b	0x343b30
  343fa8:	eb004cb7 	bl	0x35728c
  343fac:	0012dbb4 			; <UNDEFINED> instruction: 0x0012dbb4
  343fb0:	0012dba6 	andseq	sp, r2, r6, lsr #23
  343fb4:	001477f2 			; <UNDEFINED> instruction: 0x001477f2
  343fb8:	001478ba 			; <UNDEFINED> instruction: 0x001478ba
