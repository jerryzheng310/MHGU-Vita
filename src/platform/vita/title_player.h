#pragma once
#include <stdint.h>

/* Called only for clean skinned, indexed 16-bit strips. The original
 * command, buffer and constants are borrowed just for this call. */
void title_player_discard(void);
void title_player_capture(uint32_t body, uint32_t vb, uint32_t stride,
                          uint32_t count, uint32_t first_ib_address);
