/* Parse and validate the original exheader's code-set layout.
 *
 * The runtime must not map the whole decompressed `.code` file as one
 * read-only blob: the file is padded to a page boundary, and the .bss range
 * begins *inside* that trailing padding.  Mapping the raw file tail would make
 * the BSS unwritable (or, worse, alias uninitialised guest data onto file
 * padding bytes and call them known).
 *
 * So the layout is read from the same facts the original loader uses, and every
 * derived range is checked before a single byte is mapped:
 *
 *   text   descriptor +0x10 (VA, page count, exact byte size)
 *   ro     descriptor +0x20
 *   data   descriptor +0x30
 *   bss    u32 at +0x3C, which starts exactly at data_va + data_bytes
 *
 * Sections are laid out on a paged basis (each section VA is the previous
 * section's page end), the exact sizes live inside their page spans, and the
 * decompressed file length equals the data section's page end minus the text
 * base.  The trailing page padding of the data section is deliberately NOT part
 * of any guest region.
 */
#ifndef MHXX_GUEST_LAYOUT_H
#define MHXX_GUEST_LAYOUT_H

#include "runtime.h"

#include <stddef.h>
#include <stdint.h>

#define GR_EXHEADER_TEXT_OFF 0x10u
#define GR_EXHEADER_RO_OFF 0x20u
#define GR_EXHEADER_DATA_OFF 0x30u
#define GR_EXHEADER_BSS_OFF 0x3cu
#define GR_EXHEADER_STACK_SIZE_OFF 0x1cu /* ARM11 kernel descriptor: stack size */
#define GR_EXHEADER_MIN_BYTES 0x40u
#define GR_LAYOUT_PAGE 0x1000u

typedef struct {
    uint32_t text_va;
    uint32_t text_bytes; /* exact initialized size */
    uint32_t text_span;  /* page-aligned span      */
    uint32_t ro_va;
    uint32_t ro_bytes;
    uint32_t ro_span;
    uint32_t data_va;
    uint32_t data_bytes;
    uint32_t data_span;
    uint32_t bss_va;
    uint32_t bss_bytes;
    uint32_t bss_words; /* bss_bytes / 4 */
    /* Main-thread stack size as declared by the exheader (+0x1C).  This is the
     * title's requested size, not a hardware measurement.  Zero means the
     * descriptor did not declare one; a launch that needs a stack must reject
     * that instead of inventing a size.  The stack top is a separate, explicit
     * launch policy (see backend_entry.h). */
    uint32_t stack_bytes;
    /* Section offsets inside the decompressed code file. */
    uint32_t text_file_off;
    uint32_t ro_file_off;
    uint32_t data_file_off;
} gr_code_layout;

/* Returns GR_OK and fills *out only for a layout that is internally consistent
 * with the exheader, the code length and this runtime's text base.  On failure
 * returns a status and, when *why is non-NULL, a static explanation string. */
gr_status gr_code_layout_parse(const uint8_t *exheader, uint32_t exheader_len, uint32_t code_len,
                               gr_code_layout *out, const char **why);

#endif /* MHXX_GUEST_LAYOUT_H */
