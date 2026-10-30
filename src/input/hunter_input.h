/*
 * hunter_input.h - PSV input semantic layer (P1D single-screen interaction prototype).
 *
 * Raw Vita pad samples (key bits + normalized sticks) are mapped to Switch-style
 * game actions per context (field / menu / aim / quest board). Pressed/released
 * edges are derived from held-state transitions; context switches clear all edges
 * so closing a menu cannot fire a stale attack. See docs/psv-interaction-spec.md
 * sections 3-4. Face buttons follow the physical Switch X/A/B/Y correspondence:
 * TRIANGLE->ATTACK_X, CIRCLE->ATTACK_A, CROSS->ATTACK_B, SQUARE->ATTACK_Y.
 */
#ifndef HUNTER_INPUT_H
#define HUNTER_INPUT_H

/* Pure C11 header (host prototype + Vita integration are C). */

typedef enum {
  HIA_MOVE, HIA_CAMERA,
  HIA_ATTACK_A, HIA_ATTACK_B, HIA_ATTACK_X, HIA_ATTACK_Y,
  HIA_DODGE, HIA_SPRINT,
  HIA_ITEM_USE, HIA_ITEM_CYCLE,
  HIA_SKILL_1, HIA_SKILL_2, HIA_SKILL_3,
  HIA_MAP, HIA_TARGET, HIA_START,
  HIA_MENU_UP, HIA_MENU_DOWN, HIA_MENU_LEFT, HIA_MENU_RIGHT,
  HIA_MENU_CONFIRM, HIA_MENU_CANCEL,
  HIA_COUNT
} HunterAction;

typedef enum {
  HIC_FIELD, HIC_MENU, HIC_AIM, HIC_QUEST_BOARD, HIC_COUNT
} HunterContext;

/* Physical key bit positions (one bit per discrete control). */
enum {
  HI_RAW_TRIANGLE = 1u << 0,
  HI_RAW_CIRCLE   = 1u << 1,
  HI_RAW_CROSS    = 1u << 2,
  HI_RAW_SQUARE   = 1u << 3,
  HI_RAW_UP       = 1u << 4,
  HI_RAW_RIGHT    = 1u << 5,
  HI_RAW_DOWN     = 1u << 6,
  HI_RAW_LEFT     = 1u << 7,
  HI_RAW_L        = 1u << 8,
  HI_RAW_R        = 1u << 9,
  HI_RAW_START    = 1u << 10,
  HI_RAW_SELECT   = 1u << 11
};

typedef struct {
  unsigned held;        /* discrete key bits currently held */
  float lx, ly;         /* left stick, -1..1 normalized (move) */
  float rx, ry;         /* right stick, -1..1 normalized (camera) */
} HunterRawPad;

typedef struct {
  unsigned pressed;      /* 1 on the frame the action turned active */
  unsigned released;     /* 1 on the frame the action turned inactive */
  int held_frames;       /* consecutive active frames (0 when inactive) */
  int active;            /* 1 while held (keys) or out of stick deadzone */
  float x, y;            /* stick values, deadzoned + rescaled to -1..1 */
} HunterActionState;

void hunter_input_init(void);
void hunter_input_set_context(HunterContext ctx);
HunterContext hunter_input_context(void);
void hunter_input_update(const HunterRawPad *pad); /* call once per 60Hz tick */
const HunterActionState *hunter_input_action(HunterAction a);
int hunter_input_action_enabled(HunterAction a);          /* enabled in current context */
int hunter_input_conflict_count(void);
const char *hunter_input_conflict(int index);
const char *hunter_input_action_name(HunterAction a);
unsigned hunter_input_action_mask(HunterAction a);        /* physical key mask (no touch) */

#endif /* HUNTER_INPUT_H */
