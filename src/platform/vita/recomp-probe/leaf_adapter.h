/* Local narrow adapter; not the upstream runtime. See NOTICE. */
#ifndef MHXX_LEAF_ADAPTER_H
#define MHXX_LEAF_ADAPTER_H
#include <stdint.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdio.h>
#define WINDOW_BASE UINT32_C(0x02000000)
#define WINDOW_SIZE 0x1000u
#define APSR_MASK UINT32_C(0xf80f0000)
typedef struct { uint32_t r[15], apsr; } Cpu;
typedef struct { uint32_t addr, size, value; } Write;
typedef enum { NormalReturn, MemoryFault, UnsupportedThumb } ReturnKind;
typedef struct { ReturnKind kind; uint32_t target, t; } Result;
typedef struct {
    uint8_t bytes[WINDOW_SIZE];
    int registered, fault;
    size_t write_count;
    Write writes[16];
    jmp_buf escape;
} Memory;
uint32_t checked_ld32(Memory *m, uint32_t addr);
void checked_st8(Memory *m, uint32_t addr, uint32_t value);
Result execute_leaf(Cpu *c, Memory *m); /* Generated body, build directory only. */
/* Build-only definitions are generated from the independent Unicorn oracle. */
extern const uint32_t oracle_r[9][15], oracle_apsr[9], oracle_target[9], oracle_t[9], oracle_write_addr[9];
extern const uint8_t oracle_memory[9][4096];
int run_suite(FILE *out, const char *platform);
#endif
