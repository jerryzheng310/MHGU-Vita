#!/usr/bin/env python3
"""Bound and retire the original video queues in the Vita AOT units.

After gen_game.py generate, run this once each on generated/main/main_302.c,
main_165.c and main_221.c. Use fresh output paths. Compile all results in
place of their original translation units. Each input is
pinned because the index arithmetic is specific to the MHGU 1.4.0 lift.
"""
import argparse
import hashlib
from pathlib import Path

SOURCE = "cc3b2b52e36611f7067c15ba22e4fc8176a1d58c74856d2cd47dd0a8928a5b1c"
AUDIO_SOURCE = "0561efe2f3b7fc7ab19eb32b2eae44c57fd82aeaef0e253f3ee6ac5a1e09cb4f"
PLAYER_SOURCE = "9874b9e76085b74292043cbcfa198722a62288e3537454fcb9e6d496e2b00459"
SLOTS = 6


def retire_player(data):
    # f_b5c708 allocates 16 Y and UV pairs of w*h and (w*h)>>1 bytes.
    # f_b5c61c tears down the decoder before freeing those pairs. Discard
    # only whole, unpinned interior blocks immediately BEFORE each free.
    # Do not touch the allocator's headers or change any guest register.
    text = data.decode("utf-8")
    start = text.index("void f_b5c61c(Cpu *restrict c)")
    end = text.index("void f_b5c708(Cpu *restrict c)", start)
    body = text[start:end]
    for lr, shift in (("b5c690", 0), ("b5c6a8", 1)):
        call = f"    c->pc = c->r[2]; c->r[14] = 0x{lr}u; rt_dispatch(c);"
        if body.count(call) != 1:
            raise ValueError("unexpected player plane deallocation")
        size = "(LD32(c->r[8] + 0x10u) * LD32(c->r[8] + 0x14u))"
        discard = f"    if (c->r[1]) (void)mhgu_aot_discard_scratch(c->r[1], {size} >> {shift});"
        body = body.replace(call, discard + "\n" + call)
    # Repack cold pages which the movie's allocations brought back in.
    branch = "    if (COND_NE) { goto L_b5c674; }"
    if body.count(branch) != 1:
        raise ValueError("unexpected player release loop")
    body = body.replace(branch, branch + "\n    (void)mhgu_aot_compact_pools();")
    return ('#include "os_mem.h"\n' + text[:start] + body + text[end:]).encode("utf-8")


def audio_preroll(data):
    # At 48 kHz stereo PCM16 the original 0x3f001-byte threshold needs
    # 64 AAC packets. With 16 player frames and 5 queued NV12 frames the
    # interleaved reader blocks on video after only 46 packets in movie06.
    # Request 32 packets (~683 ms). Keep the ring size, wrap, PTS, read
    # position and the player's separate video readiness test unchanged.
    text = data.decode("utf-8")
    start = text.index("void f_e05358(Cpu *restrict c)")
    end = text.index("void f_e05388(Cpu *restrict c)", start)
    ready = text[start:end]
    if ready.count("0xf001u") != 1 or ready.count("0x30000u") != 1:
        raise ValueError("unexpected PCM threshold")
    ready = ready.replace("0x30000u", "0x10000u")
    return (text[:start] + ready + text[end:]).encode("utf-8")


def specialize(data):
    digest = hashlib.sha256(data).hexdigest()
    if digest == PLAYER_SOURCE:
        return retire_player(data)
    if digest == AUDIO_SOURCE:
        return audio_preroll(data)
    if digest != SOURCE:
        raise ValueError("unexpected AOT unit, review the video queue before applying")
    text = data.decode("utf-8")
    start = text.index("void f_15c0d08(Cpu *restrict c)")
    end = text.index("void f_15c106c(Cpu *restrict c)", start)
    queue = text[start:end]
    # The 24-byte descriptors stay at +0x2b8. Read/write indices +0x948,
    # +0x94c and the count at +0x950 keep their ABI. Change both walks
    # (allocation and destruction) and all five unsigned mod-70 sites
    # (peek, pop, full check, output slot selection and publish).
    # Replace the quotient of the original reciprocal multiply with n / N
    # using the still-live numerator. The existing subtract computes n % N.
    edits = [
        ("0x690u", f"0x{24 * SLOTS:x}u", 2),
        ("= 0x46u;", f"= {SLOTS}u;", 4),
        ("c->r[12] = (c->r[12] >> 5);", f"c->r[12] = c->r[14] / {SLOTS}u;", 1),
        ("c->r[2] = (c->r[3] >> 5);", f"c->r[2] = c->r[1] / {SLOTS}u;", 2),
        ("c->r[1] = (c->r[2] >> 5);", f"c->r[1] = c->r[0] / {SLOTS}u;", 2),
    ]
    for old, new, count in edits:
        if queue.count(old) != count:
            raise ValueError(f"unexpected occurrence count for {old}")
        queue = queue.replace(old, new)
    # f_15c0d08 saves the actual per-slot allocation size at +0x120.
    # At f_15c0e94 the decoder exclusively owns each dead output slot.
    call = "    c->r[14] = 0x15c0eb0u; f_15c3018(c);"
    if queue.count(call) != 1:
        raise ValueError("unexpected NV12 deallocation")
    discard = "    if (c->r[1]) (void)mhgu_aot_discard_scratch(c->r[1], LD32(c->r[4] + 0x120u));"
    queue = queue.replace(call, discard + "\n" + call)
    return ('#include "os_mem.h"\n' + text[:start] + queue + text[end:]).encode("utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    result = specialize(args.source.read_bytes())
    with args.output.open("xb") as out:
        out.write(result)
    print(f"{args.source.name}, NV12 slots {SLOTS}, PCM threshold 0x1f001, output SHA-256 {hashlib.sha256(result).hexdigest()}")


if __name__ == "__main__":
    main()
