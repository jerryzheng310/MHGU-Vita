// Static binding of the recompiled game code library (runtime/gamelib.h).
// Ported from MHGURecomp runtime/gamelib.c (MIT License, Copyright (c) 2026 Rokk).
// Adapted for the Vita archive: no dlopen/LoadLibrary and no filesystem lookup.  The real
// mhgugame_tables() is linked into the same archive and checked against the compile-time
// GAMELIB_EXPECTED_ID, which gen_game.py passes with the same value as gamelib_entry.c's GAMELIB_ID.
#include "gamelib.h"

#include <stdio.h>
#include <string.h>

#ifndef GAMELIB_EXPECTED_ID
#error "GAMELIB_EXPECTED_ID must be the exact GAMELIB_ID of the generated game code compiled into this archive"
#endif

/* The real entry of the generated game code (tools/gamelib_entry.c), compiled into the same archive. */
extern const GameLibTables *mhgugame_tables(void);

static const GameLibTables *g_tables;

bool gamelib_load(char *why, size_t why_size) {
    const GameLibTables *t;
    if (g_tables) return true;
    t = mhgugame_tables();
    if (t == NULL) {
        snprintf(why, why_size, "mhgugame_tables() returned NULL: the game code is not linked");
        return false;
    }
    if (t->abi != GAMELIB_ABI) {
        snprintf(why, why_size, "game code ABI %u, this runtime expects %u", t->abi, (unsigned)GAMELIB_ABI);
        return false;
    }
    if (t->main_addrs == NULL || t->main_fns == NULL || t->main_count == NULL ||
        t->sdk_addrs == NULL || t->sdk_fns == NULL || t->sdk_count == NULL) {
        snprintf(why, why_size, "game code tables are incomplete");
        return false;
    }
    if (t->id == NULL || strcmp(t->id, GAMELIB_EXPECTED_ID) != 0) {
        snprintf(why, why_size, "game code id '%s', this runtime expects '%s': rebuild the generated code",
                 t->id != NULL ? t->id : "(null)", GAMELIB_EXPECTED_ID);
        return false;
    }
    g_tables = t;
    fprintf(stderr, "[gamelib] static tables (%u + %u functions, id %s)\n",
            (unsigned)*t->main_count, (unsigned)*t->sdk_count, t->id);
    return true;
}

const GameLibTables *gamelib_tables(void) { return g_tables; }
