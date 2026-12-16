#!/usr/bin/env python3
"""Specialize the read-only position fetch in the reviewed Vita AOT unit.

Run after gen_game.py generate. Compile the output with the original
main_219.c flags in place of that unit. Never edit the upstream output.
"""
import argparse
import hashlib
from pathlib import Path

SOURCE = '30e527222b899b495d61032961f829b1c5c9c2e81dbfca382eba2710dd722b14'
LOOP = 'L_dcf68c:;\n'
BACK_EDGE = '    if (COND_NE) { goto L_dcf68c; }\n'
LOADS = """    c->v.s[4] = LD32(c->r[0] - 4u);
    c->v.s[2] = LD32(c->r[0]);
    c->v.s[0] = LD32(c->r[0] + 4u);
"""

# The generated inner loop advances r0 by 12 and decrements r1 on every
# path. No calls, early exits or outside branches enter this loop. The
# normal accumulation, comparisons, stores and flag updates stay intact.
OPEN = """    {
    mhgu_aot_borrow *position_pin = NULL;
    void *position_base = NULL;
    const uint32_t position_first = c->r[0] - 4u;
    if (c->r[1] && c->r[1] <= UINT32_MAX / 12u) {
        mhgu_aot_result pin_status = mhgu_aot_borrow_open(
            position_first, c->r[1] * 12u, MHGU_AOT_PERM_R,
            &position_pin, &position_base);
        if (pin_status.status != MHGU_AOT_OK &&
            pin_status.status != MHGU_AOT_ERR_RANGE &&
            pin_status.status != MHGU_AOT_ERR_FULL)
            mhgu_aot_fatal(position_first, 12u, -(int)pin_status.status, "position pin");
    }
"""
READ = """    if (position_pin) {
        const uint8_t *p = (const uint8_t *)position_base +
                           (c->r[0] - 4u - position_first);
        memcpy(&c->v.s[4], p, 4u);
        memcpy(&c->v.s[2], p + 4u, 4u);
        memcpy(&c->v.s[0], p + 8u, 4u);
    } else {
""" + LOADS + """    }
"""
CLOSE = """    if (position_pin) {
        mhgu_aot_result closed = mhgu_aot_borrow_close(&position_pin);
        if (closed.status != MHGU_AOT_OK)
            mhgu_aot_fatal(position_first, 12u, -(int)closed.status, "position unpin");
    }
    }
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    raw = args.source.read_bytes()
    if hashlib.sha256(raw).hexdigest() != SOURCE:
        parser.error('unreviewed main_219.c')
    text = raw.decode('utf-8')
    if text.count(LOOP + LOADS) != 1 or text.count(BACK_EDGE) != 1:
        parser.error('unexpected position scan layout')
    text = text.replace(LOOP + LOADS, OPEN + LOOP + READ)
    text = text.replace(BACK_EDGE, BACK_EDGE + CLOSE)
    with args.output.open('xb') as out:
        out.write(text.encode('utf-8'))


if __name__ == '__main__':
    main()
