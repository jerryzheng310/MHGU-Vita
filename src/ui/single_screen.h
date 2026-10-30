/*
 * single_screen.h - 960x544 single-screen HUD/menu prototype (P1D).
 * Everything (scene HUD, map panel, 5-item menu overlay) renders into one
 * RGBA8888 framebuffer; the menu overlay never depends on a second screen.
 */
#ifndef SINGLE_SCREEN_H
#define SINGLE_SCREEN_H

#include "../input/hunter_input.h"

#define SS_WIDTH 960
#define SS_HEIGHT 544

typedef struct {
  unsigned pressed; /* HunterAction bits pressed this frame */
  float lx, ly;     /* left stick, -1..1 (deadzone already applied upstream) */
} SingleScreenInput;

void single_screen_init(void);
void single_screen_update(const SingleScreenInput *in);
void single_screen_render(void);
const unsigned char *single_screen_rgba(void);
int single_screen_save_ppm(const char *path); /* 1 on success */

/* State accessors / setters for host tests. */
void single_screen_set_hp(int hp, int hp_max);
void single_screen_set_stamina(int st, int st_max);
void single_screen_set_items(const int items8[8]);
int single_screen_item_selected(void);
int single_screen_skill_cooldown(int slot);
int single_screen_menu_open(void);
int single_screen_menu_focus(void);
int single_screen_map_open(void);
int single_screen_target_active(void);
int single_screen_last_menu_action(void);
int single_screen_items_used(void);
int single_screen_width(void);
int single_screen_height(void);

#endif /* SINGLE_SCREEN_H */
