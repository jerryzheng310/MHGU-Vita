#include "guest_layout.h"

#include <string.h>

static uint32_t read_u32(const uint8_t *p)
{
    return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* One exheader section descriptor: VA, page count, exact initialized size. */
typedef struct {
    uint32_t va;
    uint32_t pages;
    uint32_t bytes;
    uint32_t span;
} layout_section;

static gr_status read_section(const uint8_t *exheader, uint32_t offset, layout_section *out,
                              const char **why)
{
    uint64_t span;

    out->va = read_u32(exheader + offset);
    out->pages = read_u32(exheader + offset + 4u);
    out->bytes = read_u32(exheader + offset + 8u);
    span = (uint64_t)out->pages * (uint64_t)GR_LAYOUT_PAGE;
    if (out->pages == 0u || span > 0xFFFFFFFFull) {
        *why = "exheader section page count is zero or overflows the 32-bit address space";
        return GR_E_MAP_INVALID;
    }
    out->span = (uint32_t)span;
    if (out->bytes == 0u || out->bytes > out->span) {
        *why = "exheader section byte size is zero or exceeds its page span";
        return GR_E_MAP_INVALID;
    }
    if ((out->va & (GR_LAYOUT_PAGE - 1u)) != 0u) {
        *why = "exheader section base is not page aligned";
        return GR_E_MAP_INVALID;
    }
    return GR_OK;
}

gr_status gr_code_layout_parse(const uint8_t *exheader, uint32_t exheader_len, uint32_t code_len,
                               gr_code_layout *out, const char **why)
{
    layout_section text;
    layout_section ro;
    layout_section data;
    uint32_t bss_bytes;
    uint64_t data_page_end;
    uint64_t bss_va;
    uint64_t bss_end;
    const char *unused = NULL;
    gr_status status;

    if (why == NULL) {
        why = &unused;
    }
    *why = NULL;
    if (exheader == NULL || out == NULL) {
        *why = "null layout argument";
        return GR_E_INVALID_ARG;
    }
    if (exheader_len < GR_EXHEADER_MIN_BYTES) {
        *why = "exheader is shorter than the code-set descriptor table";
        return GR_E_MAP_INVALID;
    }
    memset(out, 0, sizeof(*out));

    status = read_section(exheader, GR_EXHEADER_TEXT_OFF, &text, why);
    if (status != GR_OK) {
        return status;
    }
    status = read_section(exheader, GR_EXHEADER_RO_OFF, &ro, why);
    if (status != GR_OK) {
        return status;
    }
    status = read_section(exheader, GR_EXHEADER_DATA_OFF, &data, why);
    if (status != GR_OK) {
        return status;
    }

    /* The backend's pinned entry PCs are absolute, so the text base is fixed. */
    if (text.va != GR_CODE_VA) {
        *why = "exheader text base is not the runtime's pinned .code base";
        return GR_E_MAP_INVALID;
    }
    /* Paged layout: each section starts at the previous section's page end. */
    if ((uint64_t)text.va + text.span != (uint64_t)ro.va ||
        (uint64_t)ro.va + ro.span != (uint64_t)data.va) {
        *why = "exheader sections are not laid out on consecutive page spans";
        return GR_E_MAP_INVALID;
    }
    /* Exact segments must not overlap even if a descriptor were inconsistent. */
    if (ro.va < text.va + text.bytes || data.va < ro.va + ro.bytes) {
        *why = "exheader exact section ranges overlap";
        return GR_E_MAP_INVALID;
    }
    data_page_end = (uint64_t)data.va + data.span;
    if (data_page_end - text.va != code_len) {
        *why = "decompressed code length does not equal the paged data end minus the text base";
        return GR_E_MAP_INVALID;
    }

    bss_bytes = read_u32(exheader + GR_EXHEADER_BSS_OFF);
    if (bss_bytes == 0u || (bss_bytes & 3u) != 0u || (bss_bytes / 4u) > 0xFFFFFFFFu) {
        *why = "bss byte count is zero, not word aligned, or too large";
        return GR_E_MAP_INVALID;
    }
    /* The declared main-stack size is metadata for the explicit stack launch
     * profile.  A non-zero declaration must be page aligned, because the CTR
     * kernel places it as one page-aligned allocation ending at the heap end.
     * Zero is accepted here (a profile-less launch never maps it); the stack
     * profile itself refuses a zero size. */
    out->stack_bytes = read_u32(exheader + GR_EXHEADER_STACK_SIZE_OFF);
    if (out->stack_bytes != 0u && (out->stack_bytes & (GR_LAYOUT_PAGE - 1u)) != 0u) {
        *why = "exheader declared stack size is not page aligned";
        return GR_E_MAP_INVALID;
    }
    bss_va = (uint64_t)data.va + data.bytes;
    bss_end = bss_va + bss_bytes;
    if (bss_end > 0x100000000ull) {
        *why = "bss range wraps the 32-bit guest address space";
        return GR_E_MAP_INVALID;
    }
    /* The .bss must begin exactly where the initialized data ends; it must not
     * be pulled down over the data page padding and must not swallow file
     * bytes that were never initialised data. */
    if (bss_va < (uint64_t)data.va || bss_va > data_page_end) {
        *why = "bss base lies outside the data section's page span";
        return GR_E_MAP_INVALID;
    }

    out->text_va = text.va;
    out->text_bytes = text.bytes;
    out->text_span = text.span;
    out->ro_va = ro.va;
    out->ro_bytes = ro.bytes;
    out->ro_span = ro.span;
    out->data_va = data.va;
    out->data_bytes = data.bytes;
    out->data_span = data.span;
    out->bss_va = (uint32_t)bss_va;
    out->bss_bytes = bss_bytes;
    out->bss_words = bss_bytes / 4u;
    out->text_file_off = 0u;
    out->ro_file_off = ro.va - text.va;
    out->data_file_off = data.va - text.va;
    /* The three exact segments must be readable inside the code file. */
    if ((uint64_t)out->ro_file_off + ro.bytes > code_len ||
        (uint64_t)out->data_file_off + data.bytes > code_len ||
        text.bytes > code_len) {
        *why = "an exheader section extends beyond the decompressed code file";
        return GR_E_MAP_INVALID;
    }
    return GR_OK;
}
