
docs/evidence/vita-mainline-movie-v1/original-video-abi-v2/fn-342b04.bin:     file format binary


Disassembly of section .data:

00342b04 <.data>:
  342b04:	e92d4ff0 	push	{r4, r5, r6, r7, r8, r9, sl, fp, lr}
  342b08:	e28db01c 	add	fp, sp, #28
  342b0c:	e24dd014 	sub	sp, sp, #20
  342b10:	e1a08001 	mov	r8, r1
  342b14:	e1a07002 	mov	r7, r2
  342b18:	e1a04003 	mov	r4, r3
  342b1c:	e1a05000 	mov	r5, r0
  342b20:	e301900b 	movw	r9, #4107	; 0x100b
  342b24:	e3580000 	cmp	r8, #0
  342b28:	13570000 	cmpne	r7, #0
  342b2c:	0a000075 	beq	0x342d08
  342b30:	e3540000 	cmp	r4, #0
  342b34:	159ba008 	ldrne	sl, [fp, #8]
  342b38:	135a0000 	cmpne	sl, #0
  342b3c:	0a000071 	beq	0x342d08
  342b40:	e3e00000 	mvn	r0, #0
  342b44:	e2859054 	add	r9, r5, #84	; 0x54
  342b48:	e3a06000 	mov	r6, #0
  342b4c:	e5880000 	str	r0, [r8]
  342b50:	e1a00009 	mov	r0, r9
  342b54:	e5876000 	str	r6, [r7]
  342b58:	e5876004 	str	r6, [r7, #4]
  342b5c:	e5846000 	str	r6, [r4]
  342b60:	e58a6000 	str	r6, [sl]
  342b64:	eb003a73 	bl	0x351538
  342b68:	e3e0c000 	mvn	ip, #0
  342b6c:	e588c000 	str	ip, [r8]
  342b70:	e58a6000 	str	r6, [sl]
  342b74:	e5950074 	ldr	r0, [r5, #116]	; 0x74
  342b78:	e5951078 	ldr	r1, [r5, #120]	; 0x78
  342b7c:	e0411000 	sub	r1, r1, r0
  342b80:	e3510001 	cmp	r1, #1
  342b84:	ba00005c 	blt	0x342cfc
  342b88:	e5902000 	ldr	r2, [r0]
  342b8c:	e5882000 	str	r2, [r8]
  342b90:	e5902004 	ldr	r2, [r0, #4]
  342b94:	e5842000 	str	r2, [r4]
  342b98:	e5902008 	ldr	r2, [r0, #8]
  342b9c:	e590300c 	ldr	r3, [r0, #12]
  342ba0:	e08c0221 	add	r0, ip, r1, lsr #4
  342ba4:	e1c720f0 	strd	r2, [r7]
  342ba8:	e58a0000 	str	r0, [sl]
  342bac:	e5954074 	ldr	r4, [r5, #116]	; 0x74
  342bb0:	e5950078 	ldr	r0, [r5, #120]	; 0x78
  342bb4:	e2841010 	add	r1, r4, #16
  342bb8:	e0402001 	sub	r2, r0, r1
  342bbc:	e1560242 	cmp	r6, r2, asr #4
  342bc0:	e1a07242 	asr	r7, r2, #4
  342bc4:	0a000002 	beq	0x342bd4
  342bc8:	e1a00004 	mov	r0, r4
  342bcc:	eb003048 	bl	0x34ecf4
  342bd0:	e5950078 	ldr	r0, [r5, #120]	; 0x78
  342bd4:	e0841207 	add	r1, r4, r7, lsl #4
  342bd8:	e1500001 	cmp	r0, r1
  342bdc:	12402010 	subne	r2, r0, #16
  342be0:	10421001 	subne	r1, r2, r1
  342be4:	13e0200f 	mvnne	r2, #15
  342be8:	11c21001 	bicne	r1, r2, r1
  342bec:	10800001 	addne	r0, r0, r1
  342bf0:	15850078 	strne	r0, [r5, #120]	; 0x78
  342bf4:	e1a00009 	mov	r0, r9
  342bf8:	eb003a51 	bl	0x351544
  342bfc:	e5950090 	ldr	r0, [r5, #144]	; 0x90
  342c00:	e3a09000 	mov	r9, #0
  342c04:	e3500002 	cmp	r0, #2
  342c08:	1a00003e 	bne	0x342d08
  342c0c:	e28d4010 	add	r4, sp, #16
  342c10:	e1a00004 	mov	r0, r4
  342c14:	eb00710d 	bl	0x35f050
  342c18:	e5981000 	ldr	r1, [r8]
  342c1c:	e1a00005 	mov	r0, r5
  342c20:	e1a02004 	mov	r2, r4
  342c24:	eb0075b6 	bl	0x360304
  342c28:	e1a09000 	mov	r9, r0
  342c2c:	e3590000 	cmp	r9, #0
  342c30:	1a00002b 	bne	0x342ce4
  342c34:	e1a00005 	mov	r0, r5
  342c38:	e30a2aab 	movw	r2, #43691	; 0xaaab
  342c3c:	e5984000 	ldr	r4, [r8]
  342c40:	e5b070a0 	ldr	r7, [r0, #160]!	; 0xa0
  342c44:	e34a2aaa 	movt	r2, #43690	; 0xaaaa
  342c48:	e5901004 	ldr	r1, [r0, #4]
  342c4c:	e0411007 	sub	r1, r1, r7
  342c50:	e1a011c1 	asr	r1, r1, #3
  342c54:	e0010291 	mul	r1, r1, r2
  342c58:	e1510004 	cmp	r1, r4
  342c5c:	9a00002c 	bls	0x342d14
  342c60:	e595001c 	ldr	r0, [r5, #28]
  342c64:	e28d200c 	add	r2, sp, #12
  342c68:	e58d000c 	str	r0, [sp, #12]
  342c6c:	e5950020 	ldr	r0, [r5, #32]
  342c70:	e58d0008 	str	r0, [sp, #8]
  342c74:	e5950024 	ldr	r0, [r5, #36]	; 0x24
  342c78:	e28d5010 	add	r5, sp, #16
  342c7c:	e58d0004 	str	r0, [sp, #4]
  342c80:	e59f0090 	ldr	r0, [pc, #144]	; 0x342d18
  342c84:	e08f1000 	add	r1, pc, r0
  342c88:	e1a00005 	mov	r0, r5
  342c8c:	eb0071b8 	bl	0x35f374
  342c90:	e59f0084 	ldr	r0, [pc, #132]	; 0x342d1c
  342c94:	e28d2008 	add	r2, sp, #8
  342c98:	e08f1000 	add	r1, pc, r0
  342c9c:	e1a00005 	mov	r0, r5
  342ca0:	eb0071b3 	bl	0x35f374
  342ca4:	e59f0074 	ldr	r0, [pc, #116]	; 0x342d20
  342ca8:	e28d2004 	add	r2, sp, #4
  342cac:	e08f1000 	add	r1, pc, r0
  342cb0:	e1a00005 	mov	r0, r5
  342cb4:	eb0071ae 	bl	0x35f374
  342cb8:	e5980000 	ldr	r0, [r8]
  342cbc:	e0841084 	add	r1, r4, r4, lsl #1
  342cc0:	e7a70181 	str	r0, [r7, r1, lsl #3]!
  342cc4:	e59d000c 	ldr	r0, [sp, #12]
  342cc8:	e5870004 	str	r0, [r7, #4]
  342ccc:	e59d1008 	ldr	r1, [sp, #8]
  342cd0:	e5871008 	str	r1, [r7, #8]
  342cd4:	e59d2004 	ldr	r2, [sp, #4]
  342cd8:	e587200c 	str	r2, [r7, #12]
  342cdc:	e5870010 	str	r0, [r7, #16]
  342ce0:	e5871014 	str	r1, [r7, #20]
  342ce4:	e28d4010 	add	r4, sp, #16
  342ce8:	e1a00004 	mov	r0, r4
  342cec:	eb0071e8 	bl	0x35f494
  342cf0:	e1a00004 	mov	r0, r4
  342cf4:	eb0070db 	bl	0x35f068
  342cf8:	ea000002 	b	0x342d08
  342cfc:	e1a00009 	mov	r0, r9
  342d00:	eb003a0f 	bl	0x351544
  342d04:	e301900e 	movw	r9, #4110	; 0x100e
  342d08:	e1a00009 	mov	r0, r9
  342d0c:	e24bd01c 	sub	sp, fp, #28
  342d10:	e8bd8ff0 	pop	{r4, r5, r6, r7, r8, r9, sl, fp, pc}
  342d14:	eb00515c 	bl	0x35728c
  342d18:	0012ec3c 	andseq	lr, r2, ip, lsr ip
  342d1c:	0012ec2e 	andseq	lr, r2, lr, lsr #24
  342d20:	00148896 	mulseq	r4, r6, r8
