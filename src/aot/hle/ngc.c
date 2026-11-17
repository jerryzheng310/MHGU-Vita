/* nn::ngc::ProfanityFilter -- symbol-level HLE replacement, mirroring the accepted baseline
 * references/MHGURecomp/runtime/hle/ngc.c.
 *
 * Why the whole class is replaced instead of answering the fsp-srv request: the SDK's real
 * ProfanityFilter::Initialize queries and mounts the CONSOLE system data archive 0x0100000000000823
 * (the "ngcu" word list, a Switch system title, not part of the game files) and ASSERTS on the
 * result.  The first-boot log proves that path is reached (fsp-srv cmd 202 data_id=0100000000000823,
 * then nn::diag::AbortImpl from the QueryMountSystemDataCacheSize chain): any honest
 * not-found answer aborts the title, and there is no Switch system partition behind this runtime to
 * serve it.  The baseline solved the same gap by replacing the class at symbol level with an honest
 * no-data filter (every word allowed); this file reuses that replacement unchanged in semantics.
 *
 * Recorded honestly: with this HLE the title runs with NO profanity filtering.  That is a host
 * environment substitution for one Nintendo system data archive, decided at boot, not a per-call
 * fallback.  The guest object memory is untouched by the no-op members (same as the baseline).
 */
#include "../../aot/include/hle.h"

HLE_FUNC("_ZN2nn3ngc15ProfanityFilterC1Ev", ngc_ctor) { (void)c; }  /* AEABI ctor returns this: r0 kept */
HLE_FUNC("_ZN2nn3ngc15ProfanityFilterD1Ev", ngc_dtor) { (void)c; }
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter10InitializeEPvj", ngc_initialize) { RET(0); }
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE", ngc_set_mask_mode) { (void)c; }
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter17GetContentVersionEv", ngc_content_version) { RET(1); }
/* CheckProfanityWords(this, u32 *results, u32 pattern_mask, const char **words, size_t count):
 * results is a caller-owned guest array of `count` words; zeroing it (checked words, not a raw G2H
 * memset -- mhgu_aot_g2h only works inside a borrow this thread opened) means "no word is flagged". */
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcj", ngc_check_words) {
    uint32_t results = ARG(1), count = STK(0), i;
    if (results) {
        for (i = 0u; i < count; i++) ST32(results + 4u * i, 0u);
    }
    RET(0);
}
/* MaskProfanityWordsInText(this, int *masked_count, char *text, u32 pattern_mask): nothing masked. */
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj", ngc_mask_text) {
    if (ARG(1)) ST32(ARG(1), 0);
    RET(0);
}
