/*
 * test_ui.c - UI behavior through the full raw pad -> hunter_input ->
 * single_screen chain (harness.h), so nothing here injects action bits
 * behind the input layer.
 *
 * Coverage: field PPM render; menu navigation by raw directions with no
 * skill firing; raw confirm/cancel full path; menu item-slot selection
 * (ITEM_CYCLE, SQUARE in MENU) and item use / map via the real raw->action
 *->UI path (MAP/ITEM_USE bound in MENU, ITEM_USE also in FIELD); target;
 * the three hunt skills; SAVE mock with last_menu_action==4; and the
 * held-confirm-across-switch non-attack check observed at the UI. Menu PPM
 * render to tests/out/.
 */
#include "harness.h"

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

static void reset_all(void) {
  hunter_input_init();
  single_screen_init();
  const int items[8] = {3, 0, 2, 1, 5, 0, 1, 0};
  single_screen_set_items(items);
}

int main(void) {
  /* T01: field state renders a real frame and saves field.ppm. */
  reset_all();
  single_screen_render();
  CHECK(single_screen_width() == 960);
  CHECK(single_screen_height() == 544);
  CHECK(single_screen_rgba() != NULL);
  CHECK(single_screen_save_ppm("out/field.ppm") == 1);
  {
    FILE *f = fopen("out/field.ppm", "rb");
    CHECK(f != NULL);
    if (f != NULL) {
      char hdr[32];
      size_t n = fread(hdr, 1, sizeof hdr - 1, f);
      hdr[n] = '\0';
      fclose(f);
      CHECK(n >= 2 && hdr[0] == 'P' && hdr[1] == '6');
    }
  }

  /* T02: raw directions navigate the menu only; no skill may fire. */
  reset_all();
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 1);
  CHECK(hunter_input_context() == HIC_MENU);
  harness_press_once(HI_RAW_UP, 0.0f, 0.0f);
  CHECK(single_screen_menu_focus() == 4);
  harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f);
  CHECK(single_screen_menu_focus() == 0);
  CHECK(single_screen_skill_cooldown(0) == 0);
  CHECK(single_screen_skill_cooldown(1) == 0);
  CHECK(single_screen_skill_cooldown(2) == 0);
  CHECK(single_screen_target_active() == 0);
  single_screen_render();
  CHECK(single_screen_menu_open() == 1);
  CHECK(single_screen_save_ppm("out/menu.ppm") == 1);

  /* T03: raw confirm/cancel full path: confirm MAP (focus 2), then cancel. */
  harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f);
  harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f);
  CHECK(single_screen_menu_focus() == 2);
  CHECK(single_screen_map_open() == 0);
  harness_press_once(HI_RAW_CIRCLE, 0.0f, 0.0f);
  CHECK(single_screen_last_menu_action() == 2);
  CHECK(single_screen_map_open() == 1);
  harness_press_once(HI_RAW_CROSS, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 0);
  CHECK(single_screen_last_menu_action() == 2);

  /* T04: item selection + use through the real path.
   * In MENU: SQUARE = ITEM_CYCLE selects the slot; SELECT = MAP is bound in
   * MENU too, so item use in the menu goes through TRIANGLE = ITEM_USE. */
  CHECK(single_screen_item_selected() == 0);
  harness_press_once(HI_RAW_START, 0.0f, 0.0f); /* open menu */
  CHECK(single_screen_menu_open() == 1);
  harness_press_once(HI_RAW_SQUARE, 0.0f, 0.0f); /* cycle 0 -> 1 */
  CHECK(single_screen_item_selected() == 1);
  harness_press_once(HI_RAW_SQUARE, 0.0f, 0.0f); /* cycle 1 -> 2 */
  CHECK(single_screen_item_selected() == 2);
  harness_press_once(HI_RAW_TRIANGLE, 0.0f, 0.0f); /* ITEM_USE in menu: slot 2 has 2 */
  CHECK(single_screen_items_used() == 1);
  CHECK(single_screen_last_menu_action() == 2);    /* item use did not record a menu confirm */
  harness_press_once(HI_RAW_CROSS, 0.0f, 0.0f);    /* back to field */
  CHECK(single_screen_menu_open() == 0);
  /* FIELD: SELECT = ITEM_USE consumes the still-selected slot 2 (now 1 left). */
  harness_press_once(HI_RAW_SELECT, 0.0f, 0.0f);
  CHECK(single_screen_items_used() == 2);
  harness_press_once(HI_RAW_SELECT, 0.0f, 0.0f);   /* slot 2 empty now -> no consume */
  CHECK(single_screen_items_used() == 2);

  /* T05: MAP reachable via the real MENU binding (SELECT in MENU). */
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 1);
  CHECK(single_screen_map_open() == 1);
  harness_press_once(HI_RAW_SELECT, 0.0f, 0.0f);   /* toggle off */
  CHECK(single_screen_map_open() == 0);
  harness_press_once(HI_RAW_SELECT, 0.0f, 0.0f);   /* toggle on */
  CHECK(single_screen_map_open() == 1);
  harness_press_once(HI_RAW_CROSS, 0.0f, 0.0f);

  /* T06: target via raw LEFT in FIELD. */
  harness_press_once(HI_RAW_LEFT, 0.0f, 0.0f);
  CHECK(single_screen_target_active() == 1);
  harness_press_once(HI_RAW_LEFT, 0.0f, 0.0f);
  CHECK(single_screen_target_active() == 0);

  /* T07: three hunt skills via raw UP/RIGHT/DOWN in FIELD. */
  harness_press_once(HI_RAW_UP, 0.0f, 0.0f);
  CHECK(single_screen_skill_cooldown(0) > 0);
  harness_press_once(HI_RAW_RIGHT, 0.0f, 0.0f);
  CHECK(single_screen_skill_cooldown(1) > 0);
  harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f);
  CHECK(single_screen_skill_cooldown(2) > 0);
  CHECK(single_screen_menu_open() == 0); /* skills did not open the menu */

  /* T08: SAVE through the menu is a mock; last_menu_action must be 4. */
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 1);
  for (int i = 0; i < 4; ++i) harness_press_once(HI_RAW_DOWN, 0.0f, 0.0f); /* focus 0 -> 4 */
  CHECK(single_screen_menu_focus() == 4);
  harness_press_once(HI_RAW_CIRCLE, 0.0f, 0.0f);
  CHECK(single_screen_last_menu_action() == 4);
  harness_press_once(HI_RAW_CROSS, 0.0f, 0.0f);
  CHECK(single_screen_menu_open() == 0);

  /* T09: held confirm across the MENU->FIELD switch must not reach the UI
   * as an attack; observed through the real chain. */
  reset_all();
  harness_press_once(HI_RAW_START, 0.0f, 0.0f);
  {
    const HunterRawPad confirm_hold = { HI_RAW_CIRCLE, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&confirm_hold);
    const HunterRawPad confirm_exit = { HI_RAW_CIRCLE | HI_RAW_START, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&confirm_exit); /* closes the menu */
    const HunterRawPad still_held = { HI_RAW_CIRCLE, 0.0f, 0.0f, 0.0f, 0.0f };
    harness_frame(&still_held);   /* FIELD frame, confirm still held */
  }
  CHECK(single_screen_menu_open() == 0);
  CHECK(hunter_input_action(HIA_ATTACK_A)->active == 0);
  CHECK(single_screen_skill_cooldown(0) == 0);
  CHECK(single_screen_target_active() == 0);

  printf(fails ? "== %d FAILURES ==\n" : "== ALL PASS ==\n", fails);
  return fails ? 1 : 0;
}
