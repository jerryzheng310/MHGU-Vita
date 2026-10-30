/*
 * test_input.c - input-layer semantics, driven through the real UI chain
 * (harness.h) so edges observed by the UI are the ones under test.
 *
 * Coverage: binding-table conflicts, reachability of every action (sticks
 * count as physical bindings), menu directions navigate only (no skills),
 * raw START toggles the menu, raw confirm/cancel full path, context-switch
 * edge clearing (held confirm/cancel/direction must not fire in FIELD, a
 * fresh press on the switch frame still fires), stick deadzone, +-1
 * rescale, and simultaneous move+camera.
 */
#include "harness.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (cond) {                                                         \
      printf("PASS  %s\n", #cond);                                      \
    } else {                                                            \
      printf("FAIL  %s  (line %d)\n", #cond, __LINE__);                \
      fails++;                                                          \
    }                                                                   \
  } while (0)

#define HAS(mask, act) (((mask) & (1u << (act))) != 0u)

int main(void) {
  hunter_input_init();
  single_screen_init();

  /* T01: no key is claimed by two actions in any context. */
  CHECK(hunter_input_conflict_count() == 0);
  if (hunter_input_conflict_count() > 0)
    printf("      conflict: %s\n", hunter_input_conflict(0));

  /* T02: every action is reachable in at least one context; sticks
   * (MOVE/CAMERA) count as physical bindings, not just key masks. */
  for (int a = 0; a < HIA_COUNT; ++a) {
    int reach = 0;
    for (int c = 0; c < HIC_COUNT && !reach; ++c) {
      hunter_input_set_context((HunterContext)c);
      reach = hunter_input_action_enabled((HunterAction)a);
    }
    CHECK(reach != 0);
    if (!reach) printf("      unreachable action: %s\n", hunter_input_action_name((HunterAction)a));
  }
  hunter_input_set_context(HIC_FIELD);
  CHECK(hunter_input_action_enabled(HIA_MOVE) == 1);
  CHECK(hunter_input_action_enabled(HIA_CAMERA) == 1);
  CHECK(hunter_input_action_mask(HIA_MOVE) == 0u); /* stick-only action: axes, not key bits */
  CHECK(hunter_input_action_mask(HIA_CAMERA) == 0u);

  /* T03: menu directions navigate only - no hunt skill may fire in MENU. */
  CHECK(single_screen_menu_open() == 0);
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 1); /* raw START opened the menu */
  CHECK(hunter_input_context() == HIC_MENU);
  CHECK(hunter_input_action_enabled(HIA_SKILL_1) == 0);
  CHECK(hunter_input_action_enabled(HIA_SKILL_2) == 0);
  CHECK(hunter_input_action_enabled(HIA_SKILL_3) == 0);
  CHECK(hunter_input_action(HIA_SKILL_1)->active == 0);
  harness_press_once(HI_RAW_UP, 0.0f, 0.0f);       /* focus 0 -> 4 */
  CHECK(single_screen_menu_focus() == 4);
  harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f);     /* 4 -> 0 */
  CHECK(single_screen_menu_focus() == 0);
  harness_press_once(HI_RAW_RIGHT, 0.0f, 0.0f);    /* 0 -> 1 */
  CHECK(single_screen_menu_focus() == 1);
  harness_press_once(HI_RAW_LEFT, 0.0f, 0.0f);     /* 1 -> 0 */
  CHECK(single_screen_menu_focus() == 0);
  CHECK(single_screen_skill_cooldown(0) == 0);     /* directions never armed a skill */
  CHECK(single_screen_skill_cooldown(1) == 0);
  CHECK(single_screen_skill_cooldown(2) == 0);

  /* T04: raw START toggles the menu open and closed. */
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 0);
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 1);
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 0);

  /* T05: raw confirm/cancel full path through MENU. */
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);    /* open the menu (T04 left it closed) */
  CHECK(single_screen_menu_open() == 1);
  harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f);     /* focus 0 -> 1 */
  harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f);     /* focus 1 -> 2 (MAP) */
  CHECK(single_screen_menu_focus() == 2);
  harness_press_once(HI_RAW_CIRCLE, 0.0f, 0.0f);   /* confirm MAP */
  CHECK(single_screen_last_menu_action() == 2);
  CHECK(single_screen_map_open() == 1);            /* confirm actually ran */
  harness_press_once(HI_RAW_CROSS, 0.0f, 0.0f);    /* cancel closes */
  CHECK(single_screen_menu_open() == 0);
  CHECK(single_screen_last_menu_action() == 2);    /* survives closing */
  harness_press_once(HI_RAW_SELECT, 0.0f, 0.0f);   /* SELECT in FIELD = ITEM_USE, not MAP */
  CHECK(single_screen_map_open() == 1);            /* map state untouched by item use */

  /* T06: context-switch edge clearing. Hold CIRCLE (confirm) across the
   * MENU->FIELD switch: it must not become ATTACK_A. A key pressed fresh on
   * the switch frame (SQUARE) must still fire in the new context. */
  hunter_input_init();
  single_screen_init();
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);    /* menu open */
  {
    const HunterRawPad confirm_hold = { HI_RAW_CIRCLE, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&confirm_hold);                   /* confirm frame, context still MENU */
    CHECK(single_screen_menu_open() == 1);
    const HunterRawPad confirm_exit = { HI_RAW_CIRCLE | HI_RAW_START,
                                        0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&confirm_exit);                   /* START closes the menu (context still MENU) */
    CHECK(single_screen_menu_open() == 0);
  }
  {
    /* first FIELD frame: context switches now; CIRCLE was held before the
     * switch, SQUARE is pressed fresh on it */
    const HunterRawPad field_frame = { HI_RAW_CIRCLE | HI_RAW_SQUARE,
                                       0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&field_frame);
    CHECK(hunter_input_context() == HIC_FIELD);
    CHECK(hunter_input_action(HIA_ATTACK_A)->active == 0);   /* held confirm must not attack */
    CHECK(hunter_input_action(HIA_ATTACK_A)->pressed == 0);
    CHECK(hunter_input_action(HIA_ATTACK_Y)->pressed == 1);  /* fresh press not swallowed */
    const HunterRawPad release = { 0, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&release);
  }
  {
    /* fresh CROSS press now must fire immediately */
    const HunterRawPad fresh = { HI_RAW_CROSS, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&fresh);
    CHECK(hunter_input_action(HIA_ATTACK_B)->pressed == 1);
    const HunterRawPad zero = { 0, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&zero);
  }
  {
    /* fresh UP press must arm SKILL_1 (direction in FIELD) */
    const HunterRawPad up = { HI_RAW_UP, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&up);
    CHECK(hunter_input_action(HIA_SKILL_1)->pressed == 1);
    CHECK(single_screen_skill_cooldown(0) > 0);
    const HunterRawPad zero = { 0, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&zero);
  }

  /* T07: stick deadzone, +-1 rescale, and simultaneous move+camera. */
  hunter_input_init();
  single_screen_init();
  {
    const HunterRawPad dz_in = { 0, 0.17f, 0.0f, 0.0f, 0.0f };
    harness_frame(&dz_in);
    CHECK(hunter_input_action(HIA_MOVE)->active == 0);       /* inside 0.18 deadzone */
    CHECK(hunter_input_action(HIA_MOVE)->x == 0.0f);
  }
  {
    const HunterRawPad dz_edge = { 0, 0.18f, 0.0f, 0.0f, 0.0f };
    harness_frame(&dz_edge);
    CHECK(hunter_input_action(HIA_MOVE)->active == 0);       /* boundary stays zero */
  }
  {
    const HunterRawPad dz_out = { 0, 0.19f, 0.0f, 0.0f, 0.0f };
    harness_frame(&dz_out);
    CHECK(hunter_input_action(HIA_MOVE)->active == 1);
    CHECK(hunter_input_action(HIA_MOVE)->x > 0.0f);
  }
  {
    const HunterRawPad full = { 0, 1.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&full);
    CHECK(fabsf(hunter_input_action(HIA_MOVE)->x - 1.0f) < 1e-6f);
  }
  {
    const HunterRawPad neg_full = { 0, -1.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&neg_full);
    CHECK(fabsf(hunter_input_action(HIA_MOVE)->x + 1.0f) < 1e-6f);
    const HunterRawPad settle = { 0, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&settle);                         /* let MOVE go inactive again */
  }
  {
    /* 0.5 -> (0.5-0.18)/0.82 = 0.3902 after rescale */
    const HunterRawPad both = { 0, 0.5f, 0.0f, 0.5f, 0.0f };
    harness_frame(&both);
    CHECK(hunter_input_action(HIA_MOVE)->active == 1);
    CHECK(hunter_input_action(HIA_CAMERA)->active == 1);     /* same frame */
    CHECK(hunter_input_action(HIA_MOVE)->pressed == 1);
    CHECK(hunter_input_action(HIA_CAMERA)->pressed == 1);
    CHECK(hunter_input_action(HIA_MOVE)->x > 0.35f);
    CHECK(hunter_input_action(HIA_CAMERA)->x > 0.35f);
  }

  printf(fails ? "== %d FAILURES ==\n" : "== ALL PASS ==\n", fails);
  return fails ? 1 : 0;
}
