/*
 * single_screen.c - 960x544 single-screen HUD/menu prototype (P1D).
 *
 * Everything (HP/stamina, 3 skill cooldown slots, 8 item slots, map panel,
 * target hint, 5-item menu with focus) renders into one static RGBA8888
 * framebuffer; there is no second screen. This is a MOCK UI: the SAVE menu
 * item only produces simulated on-screen feedback ("SAVE OK (MOCK)") and no
 * real save/archive I/O happens here. Menu items are drawn with distinct
 * self-drawn 5x7 glyphs plus English labels so they are identifiable without
 * any external font or image assets.
 *
 * Input contract: SingleScreenInput.pressed carries 1u << HunterAction bits
 * for this frame (see hunter_input.h). START toggles the menu; MENU_UP/DOWN/
 * LEFT/RIGHT move the focus; ITEM_CYCLE/ITEM_USE/MAP work inside the menu
 * (item-slot selection, item use, map toggle - all mock); MENU_CONFIRM
 * records the confirmed menu action in last_menu_action and runs its
 * simulated effect; MENU_CANCEL closes the menu. In field state the hunt
 * skill / target / item / map actions perform testable simulated state
 * updates.
 */
#include "single_screen.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ state */

#define MENU_COUNT 5

typedef struct {
  int hp, hp_max;
  int st, st_max;
  int items[8];
  int item_sel;        /* focused item slot 0..7 */
  int items_used;      /* total consumed items */
  int skill_cd[3];     /* frames remaining, 0 = ready */
  int map_open;        /* map detail view toggle (map itself always visible) */
  int target_active;   /* target hint toggle */
  int menu_open;       /* menu overlay active */
  int menu_focus;      /* focused menu item 0..4 */
  int last_menu_action; /* -1 = none, else confirmed menu index 0..4 */
  int flash;           /* frames left showing flash_msg */
  char flash_msg[28];
} SSState;

static unsigned char g_rgba[(size_t)SS_WIDTH * SS_HEIGHT * 4];
static SSState s;

/* ------------------------------------------------------------- 5x7 glyphs */
/* Row bits: bit4 = leftmost pixel. Unknown characters render as space. */

typedef struct {
  char c;
  unsigned char r[7];
} Glyph;

static const Glyph glyphs[] = {
  {'A', {0x0E,0x1B,0x1F,0x1B,0x1B,0x1B,0x00}},
  {'B', {0x1E,0x19,0x19,0x1E,0x19,0x19,0x00}},
  {'C', {0x0E,0x18,0x10,0x10,0x10,0x18,0x0E}},
  {'D', {0x1E,0x19,0x19,0x19,0x19,0x1E,0x00}},
  {'E', {0x1F,0x10,0x1E,0x10,0x10,0x10,0x1F}},
  {'F', {0x1F,0x10,0x1E,0x10,0x10,0x10,0x10}},
  {'G', {0x0E,0x19,0x10,0x17,0x19,0x19,0x0E}},
  {'H', {0x1B,0x1B,0x1F,0x1B,0x1B,0x1B,0x00}},
  {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
  {'J', {0x07,0x02,0x02,0x02,0x02,0x1A,0x0E}},
  {'K', {0x19,0x1A,0x1C,0x1A,0x19,0x00,0x00}},
  {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
  {'M', {0x11,0x1B,0x1F,0x15,0x11,0x11,0x00}},
  {'N', {0x11,0x19,0x1D,0x17,0x13,0x11,0x00}},
  {'O', {0x0E,0x1B,0x1B,0x1B,0x1B,0x1B,0x0E}},
  {'P', {0x1E,0x19,0x19,0x1E,0x10,0x10,0x00}},
  {'Q', {0x0E,0x1B,0x1B,0x1B,0x1F,0x1A,0x0D}},
  {'R', {0x1E,0x19,0x19,0x1E,0x1A,0x19,0x00}},
  {'S', {0x0F,0x18,0x10,0x0E,0x01,0x02,0x1E}},
  {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
  {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
  {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
  {'W', {0x11,0x11,0x15,0x15,0x15,0x1B,0x11}},
  {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
  {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
  {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
  {'0', {0x0E,0x19,0x1B,0x1D,0x11,0x19,0x0E}},
  {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
  {'2', {0x1E,0x01,0x01,0x06,0x08,0x10,0x1F}},
  {'3', {0x1F,0x02,0x01,0x06,0x01,0x02,0x1F}},
  {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
  {'5', {0x1F,0x10,0x10,0x1E,0x01,0x01,0x1E}},
  {'6', {0x0E,0x11,0x10,0x1E,0x11,0x11,0x0E}},
  {'7', {0x1F,0x01,0x02,0x04,0x04,0x04,0x04}},
  {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
  {'9', {0x0E,0x11,0x11,0x0F,0x01,0x01,0x0E}},
  {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
  {':', {0x00,0x04,0x00,0x00,0x04,0x00,0x00}},
  {'-', {0x00,0x00,0x0E,0x00,0x00,0x00,0x00}},
  {'.', {0x00,0x00,0x00,0x00,0x00,0x00,0x04}},
  {'(', {0x02,0x04,0x08,0x08,0x08,0x04,0x02}},
  {')', {0x08,0x04,0x02,0x02,0x02,0x04,0x08}},
  {'!', {0x04,0x04,0x04,0x04,0x04,0x00,0x04}},
  {'>', {0x04,0x02,0x01,0x02,0x04,0x00,0x00}},
  {'<', {0x02,0x04,0x08,0x04,0x02,0x00,0x00}},
  {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
};
enum { GLYPH_SPACE = 36 }; /* ' ' entry index in glyphs[] */

static const unsigned char *glyph_of(char c) {
  size_t i;
  for (i = 0; i < sizeof glyphs / sizeof glyphs[0]; ++i)
    if (glyphs[i].c == c) return glyphs[i].r;
  return glyphs[GLYPH_SPACE].r;
}

/* ------------------------------------------------------- draw primitives */

static void px(int x, int y, unsigned char r, unsigned char gc, unsigned char b) {
  if ((unsigned)x >= (unsigned)SS_WIDTH || (unsigned)y >= (unsigned)SS_HEIGHT)
    return; /* clip outside pixels safely */
  unsigned char *p = g_rgba + ((size_t)y * SS_WIDTH + (size_t)x) * 4u;
  p[0] = r; p[1] = gc; p[2] = b; p[3] = 255;
}

/* Fill a rect, clipping to the screen bounds. */
static void rect(int x, int y, int w, int h, unsigned char r, unsigned char gc, unsigned char b) {
  if (w <= 0 || h <= 0) return;
  int x1 = x + w, y1 = y + h;
  if (x >= SS_WIDTH || y >= SS_HEIGHT || x1 <= 0 || y1 <= 0) return;
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x1 > SS_WIDTH) x1 = SS_WIDTH;
  if (y1 > SS_HEIGHT) y1 = SS_HEIGHT;
  for (int yy = y; yy < y1; ++yy)
    for (int xx = x; xx < x1; ++xx)
      px(xx, yy, r, gc, b);
}

/* Draw a 1px border of the given rect (clipped). */
static void border(int x, int y, int w, int h, int t, unsigned char r, unsigned char gc, unsigned char b) {
  rect(x, y, w, t, r, gc, b);
  rect(x, y + h - t, w, t, r, gc, b);
  rect(x, y, t, h, r, gc, b);
  rect(x + w - t, y, t, h, r, gc, b);
}

static void text(const char *str, int x, int y, unsigned char r, unsigned char gc, unsigned char b) {
  for (; *str; ++str, x += 6) {
    const unsigned char *gl = glyph_of(*str);
    for (int ry = 0; ry < 7; ++ry)
      for (int rx = 0; rx < 5; ++rx)
        if ((gl[ry] >> (4 - rx)) & 1u)
          px(x + rx, y + ry, r, gc, b);
  }
}

static void text_cx(const char *str, int cy, unsigned char r, unsigned char gc, unsigned char b) {
  size_t n = 0;
  while (str[n]) ++n;
  int x = (SS_WIDTH - (int)(n * 6 - 1)) / 2;
  text(str, x, cy, r, gc, b);
}

static void draw_num(const char *prefix, int x, int y, int value, unsigned char r, unsigned char gc, unsigned char b) {
  char buf[32];
  snprintf(buf, sizeof buf, "%s%d", prefix, value);
  text(buf, x, y, r, gc, b);
}

/* ------------------------------------------------------ menu item icons */

static void icon_items(int x, int y, unsigned char r, unsigned char gc, unsigned char b) {
  rect(x + 8, y + 2, 8, 6, r, gc, b);     /* neck */
  rect(x + 4, y + 8, 16, 10, r, gc, b);   /* body */
  rect(x + 6, y + 18, 12, 4, r, gc, b);   /* rounded bottom */
}

static void icon_equip(int x, int y, unsigned char r, unsigned char gc, unsigned char b) {
  int i;
  rect(x + 4, y + 2, 16, 10, r, gc, b);   /* shield top */
  for (i = 0; i < 6; ++i) {               /* pointed bottom */
    int w = 12 - 2 * i;
    if (w < 1) break;
    rect(x + 4 + i, y + 12 + i, w, 1, r, gc, b);
  }
}

static void icon_map(int x, int y, unsigned char r, unsigned char gc, unsigned char b) {
  int i;
  rect(x + 2, y + 2, 18, 18, r, gc, b);
  rect(x + 4, y + 4, 14, 14, 20, 22, 30); /* interior (panel bg color) */
  for (i = 0; i < 2; ++i) {
    rect(x + 2 + 6 * (i + 1), y + 2, 1, 18, r, gc, b);
    rect(x + 2, y + 2 + 6 * (i + 1), 18, 1, r, gc, b);
  }
}

static void icon_quests(int x, int y, unsigned char r, unsigned char gc, unsigned char b) {
  int i;
  rect(x + 2, y + 2, 20, 4, r, gc, b);    /* rolled top */
  rect(x + 4, y + 6, 16, 14, r, gc, b);   /* page */
  for (i = 0; i < 3; ++i)
    rect(x + 6, y + 9 + 4 * i, 12, 1, 20, 22, 30); /* text lines (bg color) */
}

static void icon_save(int x, int y, unsigned char r, unsigned char gc, unsigned char b) {
  rect(x + 2, y + 2, 20, 20, r, gc, b);        /* disk body */
  rect(x + 5, y + 12, 12, 7, 20, 22, 30);      /* label area (bg color) */
  rect(x + 8, y + 4, 8, 5, 20, 22, 30);        /* shutter (bg color) */
}

/* ------------------------------------------------------------- UI logic */

static const char *const menu_labels[MENU_COUNT] = { "ITEMS", "EQUIP", "MAP", "QUESTS", "SAVE" };

static void set_flash(const char *msg) {
  size_t n = strlen(msg);
  if (n >= sizeof s.flash_msg) n = sizeof s.flash_msg - 1;
  memcpy(s.flash_msg, msg, n);
  s.flash_msg[n] = '\0';
  s.flash = 150;
}

static void use_selected_item(void) {
  if (s.items[s.item_sel] > 0) {
    s.items[s.item_sel]--;
    s.items_used++;
    s.hp += 30;
    if (s.hp > s.hp_max) s.hp = s.hp_max;
    set_flash("ITEM USED (MOCK)");
  } else {
    set_flash("ITEM EMPTY");
  }
}

static void confirm_menu(void) {
  s.last_menu_action = s.menu_focus;
  switch (s.menu_focus) {
    case 0: use_selected_item(); break;
    case 1: set_flash("EQUIP OK (MOCK)"); break;
    case 2:
      s.map_open = s.map_open ? 0 : 1;
      set_flash(s.map_open ? "MAP ON" : "MAP OFF");
      break;
    case 3: set_flash("QUESTS (MOCK)"); break;
    case 4: set_flash("SAVE OK (MOCK)"); break; /* mock feedback only: no real save I/O */
    default: break;
  }
}

void single_screen_init(void) {
  int i;
  memset(&s, 0, sizeof s);
  s.hp = s.hp_max = 100;
  s.st = s.st_max = 100;
  for (i = 0; i < 8; ++i) s.items[i] = 1;
  s.item_sel = 0;
  s.last_menu_action = -1;
}

void single_screen_update(const SingleScreenInput *in) {
  unsigned p = in ? in->pressed : 0;
  int i;
  for (i = 0; i < 3; ++i)
    if (s.skill_cd[i] > 0) s.skill_cd[i]--;
  if (s.flash > 0) s.flash--;

  if (s.menu_open) {
    if (p & (1u << HIA_START)) { s.menu_open = 0; return; }
    if (p & (1u << HIA_MENU_UP)) s.menu_focus = (s.menu_focus + MENU_COUNT - 1) % MENU_COUNT;
    if (p & (1u << HIA_MENU_DOWN)) s.menu_focus = (s.menu_focus + 1) % MENU_COUNT;
    if (p & (1u << HIA_MENU_LEFT)) s.menu_focus = (s.menu_focus + MENU_COUNT - 1) % MENU_COUNT;
    if (p & (1u << HIA_MENU_RIGHT)) s.menu_focus = (s.menu_focus + 1) % MENU_COUNT;
    if (p & (1u << HIA_ITEM_CYCLE)) s.item_sel = (s.item_sel + 1) % 8; /* menu item-slot selection */
    if (p & (1u << HIA_ITEM_USE)) use_selected_item();
    if (p & (1u << HIA_MAP)) s.map_open = s.map_open ? 0 : 1;
    if (p & (1u << HIA_MENU_CONFIRM)) confirm_menu();
    if (p & (1u << HIA_MENU_CANCEL)) s.menu_open = 0;
  } else {
    if (p & (1u << HIA_START)) { s.menu_open = 1; s.menu_focus = 0; }
    if (p & (1u << HIA_SKILL_1)) { if (s.skill_cd[0] == 0) s.skill_cd[0] = 180; }
    if (p & (1u << HIA_SKILL_2)) { if (s.skill_cd[1] == 0) s.skill_cd[1] = 180; }
    if (p & (1u << HIA_SKILL_3)) { if (s.skill_cd[2] == 0) s.skill_cd[2] = 180; }
    if (p & (1u << HIA_TARGET)) s.target_active = s.target_active ? 0 : 1;
    if (p & (1u << HIA_ITEM_USE)) use_selected_item();
    if (p & (1u << HIA_ITEM_CYCLE)) s.item_sel = (s.item_sel + 1) % 8;
    if (p & (1u << HIA_MAP)) s.map_open = s.map_open ? 0 : 1;
  }
}

/* --------------------------------------------------------------- render */

static void render_bar(int x, int y, int w, int h, int val, int max,
                       unsigned char fr, unsigned char fg, unsigned char fb,
                       unsigned char br, unsigned char bg, unsigned char bb) {
  int m = max > 0 ? max : 1;
  int v = val < 0 ? 0 : (val > m ? m : val);
  int fill = w * v / m;
  rect(x, y, w, h, br, bg, bb);
  if (fill > 0) rect(x, y, fill, h, fr, fg, fb);
  border(x, y, w, h, 1, br, bg, bb);
}

static void render_map_panel(void) {
  const int mx = 664, my = 12, mw = 284, mh = 190;
  static const int pois[12][2] = {
    {40, 50}, {150, 30}, {200, 120}, {80, 140}, {240, 70}, {120, 95}
  };
  unsigned char bc = s.map_open ? 200 : 70;
  rect(mx, my, mw, mh, 30, 40, 55);
  for (int i = 0; i < 6; ++i) {
    rect(mx + 35 * i, my, 1, mh, 50, 65, 90);
    rect(mx, my + 38 * i, mw, 1, 50, 65, 90);
  }
  for (int i = 0; i < 6; ++i) {
    int px_ = mx + pois[i][0], py_ = my + pois[i][1];
    rect(px_ - 4, py_, 8, 1, 230, 180, 60);
    rect(px_, py_ - 4, 1, 8, 230, 180, 60);
  }
  rect(mx + 134, my + 95, 16, 2, 240, 90, 90); /* player cross */
  rect(mx + 141, my + 88, 2, 16, 240, 90, 90);
  rect(mx + 140, my + 94, 4, 4, 240, 90, 90);
  text("MAP", mx + 6, my + 4, bc, bc + (bc < 60 ? 20 : 0), 255 - (bc < 60 ? 0 : 40));
  if (s.map_open) {
    text("MAP: ACTIVE", mx + 6, my + mh - 18, 200, 230, 255);
    border(mx, my, mw, mh, 2, 150, 190, 255);
  } else {
    border(mx, my, mw, mh, 1, 70, 90, 120);
  }
}

static void render_target_hint(void) {
  const int tx = 664, ty = 214, tw = 284, th = 26;
  rect(tx, ty, tw, th, 24, 26, 34);
  border(tx, ty, tw, th, 1, 70, 90, 120);
  if (s.target_active)
    text("TARGET: ACTIVE", tx + 8, ty + 6, 120, 230, 140);
  else
    text("TARGET: NONE", tx + 8, ty + 6, 150, 155, 170);
}

static void render_menu(void) {
  int i;
  text("MENU", 12, 170, 200, 210, 235);
  if (s.menu_open) text("OPEN", 72, 170, 240, 220, 120);
  for (i = 0; i < MENU_COUNT; ++i) {
    int x = 12, y = 190 + i * 36, w = 200, h = 32;
    int focused = (s.menu_focus == i);
    if (s.menu_open) rect(x, y, w, h, focused ? 60 : 30, focused ? 90 : 36, focused ? 140 : 54);
    else rect(x, y, w, h, focused ? 40 : 22, focused ? 46 : 24, focused ? 66 : 32);
    switch (i) {
      case 0: icon_items(x + 5, y + 7, 220, 120, 140); break;
      case 1: icon_equip(x + 5, y + 7, 140, 170, 230); break;
      case 2: icon_map(x + 5, y + 7, 120, 220, 160); break;
      case 3: icon_quests(x + 5, y + 7, 230, 190, 120); break;
      case 4: icon_save(x + 5, y + 7, 200, 120, 220); break;
      default: break;
    }
    text(menu_labels[i], x + 38, y + 9, focused ? 255 : 200, focused ? 240 : 205, focused ? 245 : 215);
    if (focused) text(">", x + 38 + 30 + (int)strlen(menu_labels[i]) * 6, y + 9, 240, 220, 120);
    if (s.menu_open && focused) border(x, y, w, h, 2, 190, 215, 255);
    else border(x, y, w, h, 1, 70, 80, 100);
  }
}

static void render_items(void) {
  int i;
  text("ITEMS", 12, 462, 200, 205, 220);
  for (i = 0; i < 8; ++i) {
    int x = 12 + i * 112, y = 482, w = 108, h = 46;
    int sel = (s.item_sel == i);
    char buf[8];
    snprintf(buf, sizeof buf, "x%d", s.items[i]);
    rect(x, y, w, h, sel ? 40 : 26, sel ? 38 : 28, sel ? 60 : 36);
    draw_num("S", x + 8, y + 4, i + 1, 130, 135, 150);
    text(buf, x + 30, y + 14, s.items[i] > 0 ? (sel ? 250 : 210) : 90,
         s.items[i] > 0 ? (sel ? 240 : 215) : 94,
         s.items[i] > 0 ? (sel ? 235 : 225) : 100);
    border(x, y, w, h, sel ? 2 : 1, sel ? 240 : 70, sel ? 200 : 78, sel ? 80 : 100);
  }
}

static void render_skills(void) {
  static const char *names[3] = { "SK1", "SK2", "SK3" };
  int i;
  for (i = 0; i < 3; ++i) {
    int x = 12 + i * 100, y = 112, w = 96, h = 44;
    int cd = s.skill_cd[i];
    rect(x, y, w, h, 26, 28, 38);
    text(names[i], x + 8, y + 6, 140, 160, 220);
    if (cd == 0) text("READY", x + 52, y + 8, 120, 230, 140);
    else draw_num("CD", x + 52, y + 8, cd, 240, 190, 60);
    render_bar(x + 8, y + 26, 80, 10, cd == 0 ? 180 : 180 - cd, 180, 240, 190, 60, 40, 44, 60);
  }
}

void single_screen_render(void) {
  rect(0, 0, SS_WIDTH, SS_HEIGHT, 20, 22, 30);
  /* HP + stamina */
  text("HP", 12, 14, 230, 90, 80);
  draw_num("", 44, 16, s.hp, 235, 235, 245);
  text("/", 44 + 12, 16, 235, 235, 245);
  draw_num("", 44 + 18, 16, s.hp_max, 235, 235, 245);
  render_bar(12, 30, 300, 16, s.hp, s.hp_max, 210, 60, 50, 40, 30, 30);
  text("STAMINA", 12, 54, 140, 210, 140);
  draw_num("", 100, 56, s.st, 235, 235, 245);
  render_bar(12, 70, 300, 16, s.st, s.st_max, 90, 190, 90, 30, 40, 30);
  render_skills();
  render_map_panel();
  render_target_hint();
  render_menu();
  render_items();
  if (s.flash > 0) text_cx(s.flash_msg, 438, 250, 230, 140);
  text("MOCK UI - SAVE IS SIMULATED", 960 - 26 * 6 + 1, 528, 120, 125, 140);
}

/* --------------------------------------------------------------- access */

const unsigned char *single_screen_rgba(void) { return g_rgba; }

int single_screen_save_ppm(const char *path) {
  static unsigned char rgb[(size_t)SS_WIDTH * SS_HEIGHT * 3];
  size_t i, npx = (size_t)SS_WIDTH * SS_HEIGHT;
  FILE *f;
  int ok;
  if (path == NULL) return 0;
  for (i = 0; i < npx; ++i) {
    rgb[i * 3 + 0] = g_rgba[i * 4 + 0];
    rgb[i * 3 + 1] = g_rgba[i * 4 + 1];
    rgb[i * 3 + 2] = g_rgba[i * 4 + 2];
  }
  f = fopen(path, "wb");
  if (f == NULL) return 0;
  ok = fprintf(f, "P6\n%d %d\n255\n", SS_WIDTH, SS_HEIGHT) >= 0;
  if (ok) ok = (fwrite(rgb, 1, sizeof rgb, f) == sizeof rgb);
  if (fclose(f) != 0) ok = 0;
  return ok ? 1 : 0;
}

void single_screen_set_hp(int hp, int hp_max) {
  s.hp_max = hp_max;
  if (s.hp_max < 1) s.hp_max = 1;
  s.hp = hp;
  if (s.hp < 0) s.hp = 0;
  if (s.hp > s.hp_max) s.hp = s.hp_max;
}

void single_screen_set_stamina(int st, int st_max) {
  s.st_max = st_max;
  if (s.st_max < 1) s.st_max = 1;
  s.st = st;
  if (s.st < 0) s.st = 0;
  if (s.st > s.st_max) s.st = s.st_max;
}

void single_screen_set_items(const int items8[8]) {
  int i;
  if (items8 == NULL) return;
  for (i = 0; i < 8; ++i) s.items[i] = items8[i] < 0 ? 0 : items8[i];
}

int single_screen_item_selected(void) { return s.item_sel; }
int single_screen_skill_cooldown(int slot) {
  if (slot < 0 || slot >= 3) return 0;
  return s.skill_cd[slot];
}
int single_screen_menu_open(void) { return s.menu_open; }
int single_screen_menu_focus(void) { return s.menu_focus; }
int single_screen_map_open(void) { return s.map_open; }
int single_screen_target_active(void) { return s.target_active; }
int single_screen_last_menu_action(void) { return s.last_menu_action; }
int single_screen_items_used(void) { return s.items_used; }
int single_screen_width(void) { return SS_WIDTH; }
int single_screen_height(void) { return SS_HEIGHT; }
