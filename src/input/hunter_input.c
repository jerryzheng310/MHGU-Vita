/*
 * hunter_input.c - context-aware action mapping for the PSV pad.
 *
 * Binding table (context whitelist). Face buttons keep the physical Switch
 * X/A/B/Y correspondence (TRIANGLE->attack_x, CIRCLE->attack_a,
 * CROSS->attack_b, SQUARE->attack_y). D-pad drives the three hunt skills and
 * target in FIELD/AIM, but only navigation in MENU/QUEST_BOARD so that
 * closing a menu never releases a skill. Sticks use a 0.18 deadzone, then a
 * linear rescale of the remaining range to -1..1.
 *
 * Context-switch edge rule: any digital key still held at the moment of a
 * context switch stays inactive in the new context until the user releases it
 * and presses it again (no stale activate). A key that is pressed fresh on or
 * after the switch fires its edge normally - fresh presses are never swallowed.
 * The guard persists per key only while the key remains held (held_at_switch
 * is AND-ed with the current pad each update).
 */
#include "hunter_input.h"

#include <stdio.h>
#include <string.h>

enum { AX_L = 1u, AX_R = 2u };

typedef struct {
  unsigned mask;  /* physical key bits for this action in this context */
  unsigned axes;  /* AX_L / AX_R stick ownership */
} ActionBinding;

static const ActionBinding g_bind[HIA_COUNT][HIC_COUNT] = {
  [HIA_MOVE]         = { [HIC_FIELD] = { 0, AX_L },        [HIC_AIM] = { 0, AX_L } },
  [HIA_CAMERA]       = { [HIC_FIELD] = { 0, AX_R },        [HIC_AIM] = { 0, AX_R } },
  [HIA_ATTACK_A]     = { [HIC_FIELD] = { HI_RAW_CIRCLE, 0 },    [HIC_AIM] = { HI_RAW_CIRCLE, 0 } },
  [HIA_ATTACK_B]     = { [HIC_FIELD] = { HI_RAW_CROSS, 0 },     [HIC_AIM] = { HI_RAW_CROSS, 0 } },
  [HIA_ATTACK_X]     = { [HIC_FIELD] = { HI_RAW_TRIANGLE, 0 },  [HIC_AIM] = { HI_RAW_TRIANGLE, 0 } },
  [HIA_ATTACK_Y]     = { [HIC_FIELD] = { HI_RAW_SQUARE, 0 },    [HIC_AIM] = { HI_RAW_SQUARE, 0 } },
  [HIA_DODGE]        = { [HIC_FIELD] = { HI_RAW_R, 0 },    [HIC_AIM] = { HI_RAW_R, 0 } },
  [HIA_SPRINT]       = { [HIC_FIELD] = { HI_RAW_L, 0 },    [HIC_AIM] = { HI_RAW_L, 0 } },
  [HIA_ITEM_USE]     = { [HIC_FIELD] = { HI_RAW_SELECT, 0 },    [HIC_MENU] = { HI_RAW_TRIANGLE, 0 }, [HIC_AIM] = { HI_RAW_SELECT, 0 } },
  [HIA_ITEM_CYCLE]   = { [HIC_MENU]  = { HI_RAW_SQUARE, 0 } },
  [HIA_SKILL_1]      = { [HIC_FIELD] = { HI_RAW_UP, 0 },     [HIC_AIM] = { HI_RAW_UP, 0 } },
  [HIA_SKILL_2]      = { [HIC_FIELD] = { HI_RAW_RIGHT, 0 },  [HIC_AIM] = { HI_RAW_RIGHT, 0 } },
  [HIA_SKILL_3]      = { [HIC_FIELD] = { HI_RAW_DOWN, 0 },   [HIC_AIM] = { HI_RAW_DOWN, 0 } },
  [HIA_MAP]          = { [HIC_MENU]  = { HI_RAW_SELECT, 0 } },
  [HIA_TARGET]       = { [HIC_FIELD] = { HI_RAW_LEFT, 0 },   [HIC_AIM] = { HI_RAW_LEFT, 0 } },
  [HIA_START]        = { [HIC_FIELD] = { HI_RAW_START, 0 },  [HIC_AIM] = { HI_RAW_START, 0 },
                          [HIC_MENU] = { HI_RAW_START, 0 }, [HIC_QUEST_BOARD] = { HI_RAW_START, 0 } },
  [HIA_MENU_UP]      = { [HIC_MENU] = { HI_RAW_UP, 0 },    [HIC_QUEST_BOARD] = { HI_RAW_UP, 0 } },
  [HIA_MENU_DOWN]    = { [HIC_MENU] = { HI_RAW_DOWN, 0 },   [HIC_QUEST_BOARD] = { HI_RAW_DOWN, 0 } },
  [HIA_MENU_LEFT]    = { [HIC_MENU] = { HI_RAW_LEFT, 0 },   [HIC_QUEST_BOARD] = { HI_RAW_LEFT, 0 } },
  [HIA_MENU_RIGHT]   = { [HIC_MENU] = { HI_RAW_RIGHT, 0 },  [HIC_QUEST_BOARD] = { HI_RAW_RIGHT, 0 } },
  [HIA_MENU_CONFIRM] = { [HIC_MENU] = { HI_RAW_CIRCLE, 0 }, [HIC_QUEST_BOARD] = { HI_RAW_CIRCLE, 0 } },
  [HIA_MENU_CANCEL]  = { [HIC_MENU] = { HI_RAW_CROSS, 0 },  [HIC_QUEST_BOARD] = { HI_RAW_CROSS, 0 } },
};

static const char *const g_name[HIA_COUNT] = {
  [HIA_MOVE] = "move", [HIA_CAMERA] = "camera",
  [HIA_ATTACK_A] = "attack_a", [HIA_ATTACK_B] = "attack_b",
  [HIA_ATTACK_X] = "attack_x", [HIA_ATTACK_Y] = "attack_y",
  [HIA_DODGE] = "dodge", [HIA_SPRINT] = "sprint",
  [HIA_ITEM_USE] = "item_use", [HIA_ITEM_CYCLE] = "item_cycle",
  [HIA_SKILL_1] = "skill_1", [HIA_SKILL_2] = "skill_2", [HIA_SKILL_3] = "skill_3",
  [HIA_MAP] = "map", [HIA_TARGET] = "target", [HIA_START] = "start",
  [HIA_MENU_UP] = "menu_up", [HIA_MENU_DOWN] = "menu_down",
  [HIA_MENU_LEFT] = "menu_left", [HIA_MENU_RIGHT] = "menu_right",
  [HIA_MENU_CONFIRM] = "menu_confirm", [HIA_MENU_CANCEL] = "menu_cancel",
};

/* Core actions that must be reachable with physical keys (self-check list). */
static const HunterAction g_core[] = {
  HIA_MOVE, HIA_CAMERA,
  HIA_ATTACK_A, HIA_ATTACK_B, HIA_ATTACK_X, HIA_ATTACK_Y,
  HIA_DODGE, HIA_SPRINT, HIA_ITEM_USE,
  HIA_SKILL_1, HIA_SKILL_2, HIA_SKILL_3,
  HIA_MAP, HIA_TARGET, HIA_START,
  HIA_MENU_CONFIRM, HIA_MENU_CANCEL
};

static const char *const g_ctx_name[HIC_COUNT] = { "FIELD", "MENU", "AIM", "QUEST_BOARD" };
static const char *const g_key_name[12] = {
  "TRIANGLE", "CIRCLE", "CROSS", "SQUARE",
  "UP", "RIGHT", "DOWN", "LEFT", "L", "R", "START", "SELECT"
};

typedef struct {
  HunterContext ctx;
  HunterActionState st[HIA_COUNT];
  unsigned held_prev;      /* held bits seen on the previous update */
  unsigned held_at_switch; /* keys held at the last context switch: need release+press */
  int conflict_n;
  char conflict[32][96];
} InputCore;

static InputCore g;

static float stick_rescale(float v) {
  const float DZ = 0.18f;
  if (v > 0.0f) return v <= DZ ? 0.0f : (v - DZ) / (1.0f - DZ);
  if (v < 0.0f) return v >= -DZ ? 0.0f : (v + DZ) / (1.0f - DZ);
  return 0.0f;
}

static void record_conflict(const char *fmt, const char *a, const char *b) {
  if (g.conflict_n >= 32) return;
  snprintf(g.conflict[g.conflict_n], sizeof g.conflict[g.conflict_n], fmt, a, b);
  g.conflict_n++;
}

/* Built-in self-check: one table scan over every context. Records a conflict
 * when a physical key is claimed by two enabled actions in one context, and
 * when a core action has no physical binding in any context. */
static void build_conflicts(void) {
  int c;
  for (c = 0; c < HIC_COUNT; ++c) {
    int k;
    for (k = 0; k < 12; ++k) {
      unsigned m = 1u << k;
      int owner = -1, a;
      for (a = 0; a < HIA_COUNT; ++a) {
        if (g_bind[a][c].mask & m) {
          if (owner >= 0) {
            char where[48], pair[64];
            snprintf(where, sizeof where, "%s: %s", g_ctx_name[c], g_key_name[k]);
            snprintf(pair, sizeof pair, "%s and %s", g_name[owner], g_name[a]);
            record_conflict("%.32s claimed by %.47s", where, pair); /* bounded: 32+11+47+1 <= 96 */
          } else {
            owner = a;
          }
        }
      }
    }
  }
  {
    size_t i;
    for (i = 0; i < sizeof g_core / sizeof g_core[0]; ++i) {
      HunterAction a = g_core[i];
      int reach = 0;
      for (c = 0; c < HIC_COUNT && !reach; ++c)
        reach = g_bind[a][c].mask != 0 || g_bind[a][c].axes != 0;
      if (!reach)
        record_conflict("core action %s unreachable: no physical binding in any context (%s)",
                        g_name[a], "missing");
    }
  }
}

void hunter_input_init(void) {
  memset(&g, 0, sizeof g);
  g.ctx = HIC_FIELD;
  build_conflicts();
}

void hunter_input_set_context(HunterContext ctx) {
  if ((unsigned)ctx >= (unsigned)HIC_COUNT) return;
  if (ctx == g.ctx) return;
  g.ctx = ctx;
  memset(g.st, 0, sizeof g.st);      /* clear pressed/released/held_frames */
  g.held_at_switch = g.held_prev;    /* keys still held must be released before they act here */
}

HunterContext hunter_input_context(void) {
  return g.ctx;
}

void hunter_input_update(const HunterRawPad *pad) {
  if (!pad) return;
  {
    unsigned cur = pad->held;
    unsigned a;
    for (a = 0; a < HIA_COUNT; ++a) {
      HunterActionState *s = &g.st[a];
      const ActionBinding *b = &g_bind[a][g.ctx];
      s->pressed = 0;
      s->released = 0;
      if (b->axes != 0) {
        float x = 0.0f, y = 0.0f;
        if (b->axes & AX_L) { x = stick_rescale(pad->lx); y = stick_rescale(pad->ly); }
        if (b->axes & AX_R) { x = stick_rescale(pad->rx); y = stick_rescale(pad->ry); }
        {
          int act = (x != 0.0f || y != 0.0f);
          if (act && !s->active) s->pressed = 1;
          if (!act && s->active) s->released = 1;
          s->active = act;
          s->held_frames = act ? s->held_frames + 1 : 0;
          s->x = x;
          s->y = y;
        }
      } else if (b->mask != 0) {
        unsigned gm = b->mask & ~g.held_at_switch; /* keys held across the switch need a fresh press */
        int act = (cur & gm) != 0;
        int was = (g.held_prev & gm) != 0;
        if (act && !was) s->pressed = 1;
        if (!act && was) s->released = 1;
        s->active = act;
        s->held_frames = act ? s->held_frames + 1 : 0;
        s->x = 0.0f;
        s->y = 0.0f;
      } else {
        s->active = 0;
        s->held_frames = 0;
        s->x = 0.0f;
        s->y = 0.0f;
      }
    }
    g.held_prev = cur;
    g.held_at_switch &= cur;
  }
}

const HunterActionState *hunter_input_action(HunterAction a) {
  if ((unsigned)a >= (unsigned)HIA_COUNT) return &g.st[0];
  return &g.st[a];
}

int hunter_input_action_enabled(HunterAction a) {
  const ActionBinding *b;
  if ((unsigned)a >= (unsigned)HIA_COUNT) return 0;
  b = &g_bind[a][g.ctx];
  return b->mask != 0 || b->axes != 0;
}

int hunter_input_conflict_count(void) {
  return g.conflict_n;
}

const char *hunter_input_conflict(int index) {
  if (index < 0 || index >= g.conflict_n) return "";
  return g.conflict[index];
}

const char *hunter_input_action_name(HunterAction a) {
  if ((unsigned)a >= (unsigned)HIA_COUNT) return "?";
  return g_name[a];
}

unsigned hunter_input_action_mask(HunterAction a) {
  if ((unsigned)a >= (unsigned)HIA_COUNT) return 0;
  return g_bind[a][g.ctx].mask;
}
