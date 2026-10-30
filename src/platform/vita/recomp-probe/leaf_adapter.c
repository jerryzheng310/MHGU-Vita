/* Self-written bounds/LE adapter: no host guest-pointer cast or upstream runtime. */
#include "leaf_adapter.h"
#include <stdlib.h>
static size_t checked_offset(Memory *m, uint32_t addr, size_t size) {
    if (!m->registered || addr < WINDOW_BASE) goto fault;
    size_t off = (size_t)(addr - WINDOW_BASE);
    if (off > WINDOW_SIZE || size > WINDOW_SIZE - off) goto fault;
    return off;
fault:
    m->fault = 1;
    longjmp(m->escape, 1);
}
uint32_t checked_ld32(Memory *m, uint32_t addr) {
    size_t o = checked_offset(m, addr, 4);
    return (uint32_t)m->bytes[o] | ((uint32_t)m->bytes[o+1] << 8) |
           ((uint32_t)m->bytes[o+2] << 16) | ((uint32_t)m->bytes[o+3] << 24);
}
void checked_st8(Memory *m, uint32_t addr, uint32_t value) {
    size_t o = checked_offset(m, addr, 1);
    if (m->write_count == 16) { m->fault = 1; longjmp(m->escape, 1); }
    m->writes[m->write_count++] = (Write){addr, 1, value & 255u};
    m->bytes[o] = (uint8_t)value;
}
