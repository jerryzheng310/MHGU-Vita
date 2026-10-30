/*
 * harness.h - shared 60Hz frame driver for the input<->UI integration tests.
 *
 * Both test_input.c and test_ui.c drive the *same* chain the Vita demo uses,
 * so they cannot be two self-referential mocks: context is derived from the
 * previous frame's menu state, a real raw pad sample goes through
 * hunter_input_update(), the pressed mask is built exactly like main.c, and
 * the result is fed to single_screen_update().
 */
#ifndef HARN_H
#define HARN_H

#include <stddef.h>

#include "input/hunter_input.h"
#include "ui/single_screen.h"

/* Build the pressed action mask exactly like the demo's pressed_mask(). */
static unsigned harness_pressed_mask(void) {
  unsigned m = 0;
  for (int a = 0; a < HIA_COUNT; ++a) {
    const HunterActionState *st = hunter_input_action((HunterAction)a);
    if (st != NULL && st->pressed) m |= 1u << (unsigned)a;
  }
  return m;
}

/* One frame: context <- previous menu state, raw pad -> hunter_input_update,
 * pressed mask + left stick -> single_screen_update. Mirrors main.c. */
static void harness_frame(const HunterRawPad *raw) {
  hunter_input_set_context(single_screen_menu_open() ? HIC_MENU : HIC_FIELD);
  hunter_input_update(raw);
  SingleScreenInput in;
  const HunterActionState *move = hunter_input_action(HIA_MOVE);
  in.pressed = harness_pressed_mask();
  in.lx = (move != NULL) ? move->x : 0.0f;
  in.ly = (move != NULL) ? move->y : 0.0f;
  single_screen_update(&in);
}

/* Feed one press and then a release frame so the edge is captured once. */
static void harness_press_once(unsigned bits, float lx, float ly) {
  HunterRawPad pad = { bits, lx, ly, 0.0f, 0.0f };
  harness_frame(&pad);
  const HunterRawPad zero = { 0, 0.0f, 0.0f, 0.0f, 0.0f };
  harness_frame(&zero);
}

#endif /* HARN_H */
