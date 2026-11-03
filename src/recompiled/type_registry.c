/* Native re-engineering of the recovered class-descriptor registry.  All six
 * bodies are reimplemented from COMPLETE captures of the original ARM, with their
 * own instruction order preserved, and nothing else is called:
 *   0x0083FD00..0x0083FE04  constructor / registration  (registry-complete)
 *   0x0083FAF4..0x0083FB3C  name hash                   (name-id)
 *   0x0083FB44..0x0083FB78  ID lookup                   (name-id)
 *   0x002E8738..0x002E8824  name compare                (static-name-compare)
 *   0x0083FB80..0x0083FC38  default-root child sort     (sort-default-complete)
 *   0x0083FC40..0x0083FCFC  recursive subtree sort      (sort-subtree-complete)
 * Evidence: docs/evidence/static-native/engine-entry-chain-v1/
 * static-type-registry-complete-v1/, static-name-compare-complete-v1/,
 * static-festa-base-sort-dependencies-v1/ and
 * type-registry-code-preflight-v1/facts.json.  The structural rules, the exact
 * masks and the ownership contract are documented in type_registry.h; this file
 * only adds the bodies and the address-by-address mapping.
 *
 * What is deliberately NOT here: no factory or virtual call (0x00CE9CF0 is an
 * identity word, not a function pointer), no unregister (the captured 0x0030B618
 * tail is only BX LR, so no at_exit/destructor path is proven), no lock, no
 * static mutable global, no original ARM execution and no game initialisation.
 * The sort is ordinary native C over the owned pointer tree, not an SDK wrapper,
 * and it does not connect a runtime game root or the 1783 constructors.
 */
#include "type_registry.h"

#include <stddef.h>

/* One byte of the original table walk of 0x0083FB24/0x0083FB2C:
 *     state = table[byte ^ (state & 0xFF)] ^ (state >> 8)     (no final XOR)
 * over the table at 0x00C84E6C.  Instead of copying 256 constants, the table
 * entry is expanded bitwise with the polynomial that facts.json derives from
 * table[128] = 0xEDB88320.  That equivalence is taken from the capture, not from
 * world knowledge: facts.json reports all256entries_matched_bitwise_recurrence
 * for exactly this update rule, and both ends of the 256-entry table can be
 * re-derived by hand from the single polynomial:
 *   index 128: 0x00000080 -> 0x00000040 -> 0x00000020 -> 0x00000010 -> 0x00000008
 *     -> 0x00000004 -> 0x00000002 -> 0x00000001, then the 8th step is odd and
 *     gives 0x00000000 ^ 0xEDB88320 = 0xEDB88320 = facts.json
 *     polynomial_derived_from_entry128.
 *   index 1: 0x00000001 -> 0xEDB88320 -> 0x76DC4190 -> 0x3B6E20C8 -> 0x1DB71064
 *     -> 0x0EDB8832 -> 0x076DC419 -> (odd: 0x03B6E20C ^ 0xEDB88320) = 0xEE0E612C
 *     -> 0x77073096 = facts.json words[1].
 * So table[i] is this loop, and the caller-visible state update below is the
 * original's own expression.  No metadata framework, no table copy. */
static uint32_t mhxx_type_crc8(uint32_t byte, uint32_t state)
{
    uint32_t crc = byte ^ (state & 0xFFu);
    uint32_t bit;

    for (bit = 0u; bit < 8u; ++bit) {
        /* Reflected step; ~(x & 1) + 1 is the unsigned 0 / all-ones mask, so no
         * signed negation and no implementation-defined behaviour. */
        crc = (crc >> 1) ^ (MHXX_TYPE_NAME_HASH_POLY & (~(crc & 1u) + 1u));
    }

    return crc ^ (state >> 8);
}

/* "Fresh" means never registered.  The recovered constructor always writes BOTH
 * the identity word and the name (83FD40 STM {r3,r6}), so either one being set
 * proves the descriptor already sits in a child list and in a bucket chain, and
 * registering it again would double-link it.  packed_word and id are NOT part of
 * this test on purpose: the original READS packed_word (83FD1C) before writing
 * it, so pre-set packed content is legal input and must not be refused. */
static int mhxx_type_descriptor_is_fresh(const mhxx_type_descriptor *self)
{
    return (self->identity_word == 0u) && (self->name == NULL);
}

/* One-time clear of the native form of the original BSS state.  The original
 * needed no such call - the 32-byte sentinel at 0x00D84F6C and the 256 pointer
 * words at 0x00D84F8C are simply zero before the first constructor runs - so this
 * maps that BSS precondition and is legal only in the quiescent phase before the
 * constructor phase, never per registration. */
mhxx_type_status mhxx_type_registry_init(mhxx_type_registry *registry)
{
    size_t i;

    if (registry == NULL) {
        return MHXX_TYPE_STATUS_ERR_NULL_REGISTRY;
    }
    if (registry->magic == MHXX_TYPE_REGISTRY_MAGIC) {
        /* Clearing an initialised context would drop every node already linked
         * under default_root and in every bucket.  Refused: no registration data
         * is touched - magic, default_root, all 256 buckets and the linked graph
         * keep their content and stay usable - but the NATIVE init_status field
         * IS written, since that is this context's diagnostic slot and records
         * the refusal for a caller that ignores the return value. */
        registry->init_status = MHXX_TYPE_STATUS_ERR_ALREADY_INIT;
        return MHXX_TYPE_STATUS_ERR_ALREADY_INIT;
    }
    if (registry->magic != 0u) {
        /* Neither untouched (zero) storage nor ours: the caller handed in storage
         * whose content is not the documented zero-initialised starting state.
         * Refusing is honest; guessing over it is not. */
        registry->init_status = MHXX_TYPE_STATUS_ERR_NOT_INITIALISED;
        return MHXX_TYPE_STATUS_ERR_NOT_INITIALISED;
    }

    /* The default root is the original BSS sentinel: all zero.  It carries no
     * identity word, no name, no self-parent and no packed word - it is NOT a
     * fake "initialised class" and NOT a factory, and it is never registered. */
    registry->magic = 0u;
    registry->init_status = MHXX_TYPE_STATUS_OK;
    registry->last_status = MHXX_TYPE_STATUS_OK;
    registry->reserved0 = 0u;
    registry->default_root.identity_word = 0u;
    registry->default_root.name = NULL;
    registry->default_root.next_sibling = NULL;
    registry->default_root.first_child = NULL;
    registry->default_root.parent = NULL;
    registry->default_root.bucket_next = NULL;
    registry->default_root.packed_word = 0u;
    registry->default_root.id = 0u;
    for (i = 0u; i < (size_t)MHXX_TYPE_BUCKET_COUNT; ++i) {
        registry->buckets[i] = NULL;
    }

    /* The sentinel goes up last: a context is never observable as initialised
     * while it is only half cleared. */
    registry->magic = MHXX_TYPE_REGISTRY_MAGIC;
    return MHXX_TYPE_STATUS_OK;
}

mhxx_type_status mhxx_type_registry_last_status(const mhxx_type_registry *registry)
{
    if (registry == NULL) {
        return MHXX_TYPE_STATUS_ERR_REGISTRY_UNSET;
    }
    return registry->last_status;
}

const char *mhxx_type_status_name(mhxx_type_status status)
{
    switch (status) {
    case MHXX_TYPE_STATUS_OK:
        return "MHXX_TYPE_STATUS_OK";
    case MHXX_TYPE_STATUS_ERR_NULL_REGISTRY:
        return "MHXX_TYPE_STATUS_ERR_NULL_REGISTRY";
    case MHXX_TYPE_STATUS_ERR_NOT_INITIALISED:
        return "MHXX_TYPE_STATUS_ERR_NOT_INITIALISED";
    case MHXX_TYPE_STATUS_ERR_ALREADY_INIT:
        return "MHXX_TYPE_STATUS_ERR_ALREADY_INIT";
    case MHXX_TYPE_STATUS_ERR_NULL_DESCRIPTOR:
        return "MHXX_TYPE_STATUS_ERR_NULL_DESCRIPTOR";
    case MHXX_TYPE_STATUS_ERR_NULL_NAME:
        return "MHXX_TYPE_STATUS_ERR_NULL_NAME";
    case MHXX_TYPE_STATUS_ERR_DESCRIPTOR_DIRTY:
        return "MHXX_TYPE_STATUS_ERR_DESCRIPTOR_DIRTY";
    case MHXX_TYPE_STATUS_ERR_REGISTRY_UNSET:
        return "MHXX_TYPE_STATUS_ERR_REGISTRY_UNSET";
    }
    /* Outside the enum: reported as such instead of being renamed into a known
     * value. */
    return "MHXX_TYPE_STATUS_OUT_OF_RANGE";
}

uint32_t mhxx_type_name_hash(const char *name, uint32_t seed)
{
    const unsigned char *bytes = (const unsigned char *)name;
    uint32_t state = seed;
    uint32_t index = 0u;

    /* 83FAF8 loads the first byte BEFORE the loop and 83FB0C skips the body when
     * it is NUL, so an EMPTY name returns the seed unchanged: not 0, not hashed.
     * 83FB20 reads the following byte and 83FB30 loops while that byte is non-NUL,
     * so exactly the non-NUL bytes are folded in and the terminator is never
     * processed.  There is no final XOR anywhere in the body. */
    while (bytes[index] != 0u) {
        state = mhxx_type_crc8((uint32_t)bytes[index], state);
        ++index;
    }

    return state;
}

uint32_t mhxx_type_auto_id(const char *name)
{
    /* 83FD50..83FD60: MVN R1,#0 -> seed ~0u, the hash call, then
     * BIC R0,#0x80000000 - the top bit ONLY is dropped.  An explicit non-zero ID
     * never comes through here and keeps every high bit. */
    return mhxx_type_name_hash(name, MHXX_TYPE_NAME_HASH_SEED) &
           ~MHXX_TYPE_AUTO_ID_HIGH_MASK;
}

/* 0x002E8738..0x002E8824, byte-path semantics portably: the native unsigned-byte
 * comparison helper for the recovered registry, NOT a universal raw-ABI
 * replacement for 0x002E8738 at every alignment (the header documents both
 * original paths, the word path's alignment-dependent scaled magnitude, and why
 * only the byte path has an alignment-independent one).  Nothing of the original
 * call is skipped: the collision walk still calls this on every full-ID match. */
int mhxx_type_name_compare(const char *a, const char *b)
{
    const unsigned char *ba = (const unsigned char *)a;
    const unsigned char *bb = (const unsigned char *)b;
    uint32_t index = 0u;

    /* 2E87F8..2E881C is the original's own unaligned path: both pointers advance
     * one UNSIGNED byte at a time while the a-byte is non-NUL and equal to the
     * b-byte (CMP R2,#1 / CMPCS R2,R3).  The single exit at 2E8820 is
     * SUBS R0,R2,R3 over those two loaded bytes, so the returned value is the
     * plain 32-bit difference of the first significant byte pair: 0 only when
     * both are the terminator, negative when a ends first or a's byte is smaller,
     * positive otherwise.  Bytes are read as unsigned char, exactly like LDRB. */
    while ((ba[index] != 0u) && (ba[index] == bb[index])) {
        ++index;
    }

    return (int)ba[index] - (int)bb[index];
}

/* 0x0083FB44..0x0083FB78 - the ID lookup, instruction for instruction. */
mhxx_type_descriptor *mhxx_type_lookup(const mhxx_type_registry *registry,
                                       uint32_t id)
{
    const mhxx_type_descriptor *node;

    if ((registry == NULL) || (registry->magic != MHXX_TYPE_REGISTRY_MAGIC)) {
        return NULL;
    }

    /* 83FB4C AND R0,R0,#255 then 83FB50 LDR [R2,R0,LSL #2]: the bucket is chosen
     * from the low byte of the FULL id - the same byte the constructor stored the
     * ID into at 83FDB8 with LDRB.  Little-endian byte order is not used here:
     * masking is enough on any target. */
    node = registry->buckets[id & (MHXX_TYPE_BUCKET_COUNT - 1u)];
    while (node != NULL) {
        /* 83FB5C/83FB60 compare the complete 32-bit ID at +0x1C; a name is never
         * consulted by the lookup. */
        if (node->id == id) {
            /* 83FB78: R0 is the node itself - the native pointer, no handle and
             * no copy. */
            return (mhxx_type_descriptor *)node;
        }
        node = node->bucket_next; /* 83FB68, loop while non-null (83FB70) */
    }

    /* 83FB74 MOV R0,#0: "absent" is a real NULL return, not a stubbed failure. */
    return NULL;
}

/* 0x0083FC40..0x0083FCFC - recursive subtree sort, instruction for instruction.
 * This is the COMPLETE captured body, not a partial sort: it sorts the child
 * list of `node` in place and then descends into the sorted list.
 *
 * Each pass re-scans the CURRENT remaining list from its head and selects the
 * minimum with a STRICT signed comparison.  The head is the initial best; a
 * later node replaces best only when compare(best->name, cur->name) > 0, so
 * equal names never replace and the earlier node stays first (stable).  The
 * selected node is unlinked from the remaining list (best_prev->next_sibling =
 * best->next_sibling, or node->first_child = best->next_sibling when best is the
 * head), its next_sibling is cleared BEFORE it is appended to the sorted list,
 * and the pass repeats until the remaining head is NULL.  Only then is
 * node->first_child committed to the sorted head.  The original commits at
 * 83FCDC/83FCE0 and only then walks the sorted children at 83FCE8..83FCF8.
 *
 * No qsort/array/temporary allocation and no bucket/parent/id/packed/identity
 * write: only first_child/next_sibling of the participating nodes change. */
static void mhxx_type_sort_subtree(mhxx_type_descriptor *node)
{
    mhxx_type_descriptor *sorted_head = NULL;
    mhxx_type_descriptor *sorted_tail = NULL;
    mhxx_type_descriptor *remaining = node->first_child;

    while (remaining != NULL) {
        mhxx_type_descriptor *best = remaining;
        mhxx_type_descriptor *best_prev = NULL;
        mhxx_type_descriptor *prev = NULL;
        mhxx_type_descriptor *cur = remaining;

        /* 83FC60..83FC9C (and the identical 83FBA0..83FBD8 at default-root
         * level): scan from the head on every pass.  The FIRST comparison is
         * best against itself and is 0, so the head stays best unless a
         * strictly smaller name is found later. */
        while (cur != NULL) {
            if (mhxx_type_name_compare(best->name, cur->name) > 0) {
                best = cur;                        /* 83FC88/83FC8C MOVGT */
                best_prev = prev;
            }
            prev = cur;                            /* 83FC90 MOV r6,r5 */
            cur = cur->next_sibling;               /* 83FC94 LDR r5,[r5,#8] */
        }

        /* 83FCA0..83FCB4: unlink the selected node from the CURRENT remaining
         * list.  When it is the head, the list head itself advances. */
        if (best_prev != NULL) {
            best_prev->next_sibling = best->next_sibling;
        } else {
            node->first_child = best->next_sibling;
        }

        /* 83FCB8/83FCBC: clear the selected sibling link BEFORE appending it. */
        best->next_sibling = NULL;                 /* 83FCBC STR fp(=0) */
        if (sorted_tail != NULL) {
            sorted_tail->next_sibling = best;      /* 83FCC0 STRNE */
        } else {
            sorted_head = best;                    /* 83FCC8 MOVEQ sl,r4 */
        }
        sorted_tail = best;                        /* 83FCD0 */
        remaining = node->first_child;             /* 83FCC4 reload */
    }

    /* 83FCDC/83FCE0: commit the sorted list (also writes NULL for an empty
     * list), then 83FCE8..83FCF8 recurses into every child IN SORTED ORDER.
     * Recursion only rewrites a child's own children, never its next_sibling,
     * so this walk sees the same sibling sequence as the original. */
    node->first_child = sorted_head;
    while (sorted_head != NULL) {
        mhxx_type_sort_subtree(sorted_head);
        sorted_head = sorted_head->next_sibling;
    }
}

/* 0x0083FB80..0x0083FC38 - the COMPLETE default-root sort.  Its literal at
 * 0x0083FC3C is 0x00D84F6C, the original default-root sentinel; here that root
 * is registry->default_root.  The captured body runs the same selection sort
 * over the default root's children and then calls 0x0083FC40 on each child
 * (83FC24..83FC34), which is exactly what mhxx_type_sort_subtree(&root) does:
 * 0x83FC40 sorts that child's children and recurses further.  The two captured
 * bodies therefore share one helper without changing comparison, mutation or
 * recursion order.
 *
 * The original takes no tree argument: its root is the fixed BSS literal
 * 0x00D84F6C, and the r0 seen at the 0x881FF8 caller is not a sort input.  The
 * native form instead takes the OWNED registry context explicitly, because this
 * module has no 0x00D84Fxx globals.
 *
 * Only the tree REACHABLE FROM default_root is sorted; bucket chains are not
 * scanned, parent links are not rewritten, and nodes not linked under the
 * default root are left exactly as they are.  NULL registry and absent/foreign
 * magic are rejected BEFORE any mutation; a valid context returns
 * MHXX_TYPE_STATUS_OK.  last_status is deliberately not touched: it records
 * registration outcomes only.  The preconditions (owned initialised context,
 * non-NULL NUL-terminated names valid for the registry lifetime, finite acyclic
 * child/sibling graph, no concurrent access) are documented in type_registry.h
 * and are NOT revalidated here; the original has no such validation and does not
 * allocate either. */
mhxx_type_status mhxx_type_registry_sort_default_root(mhxx_type_registry *registry)
{
    if (registry == NULL) {
        return MHXX_TYPE_STATUS_ERR_NULL_REGISTRY;
    }
    if (registry->magic != MHXX_TYPE_REGISTRY_MAGIC) {
        return MHXX_TYPE_STATUS_ERR_NOT_INITIALISED;
    }

    mhxx_type_sort_subtree(&registry->default_root);
    return MHXX_TYPE_STATUS_OK;
}

/* 0x0083FD00..0x0083FE04 - the real registration body.  The original ABI's seven
 * semantic inputs are all present (this, name, parent, size, then the three
 * caller-stack words loaded by LDM [SP,#24]: explicit ID, flags, kind); only the
 * registry context is added, because the native build has no 0x00D84Fxx globals.
 * Nothing is allocated and nothing is freed: the caller owns this descriptor, its
 * name string and every node of the graph for the registry's whole lifetime. */
mhxx_type_descriptor *mhxx_type_register(mhxx_type_registry *registry,
                                         mhxx_type_descriptor *self,
                                         const char *name,
                                         mhxx_type_descriptor *parent,
                                         uint32_t size,
                                         uint32_t explicit_id,
                                         uint32_t flags,
                                         uint32_t kind)
{
    mhxx_type_descriptor *parent_node;
    mhxx_type_descriptor *sibling;
    mhxx_type_descriptor *bucket_node;
    mhxx_type_descriptor **bucket_slot;
    uint32_t stage_word;

    /* Every native precondition is settled BEFORE the first write: the original
     * mutates in place with no rollback, so a refused call must not have touched
     * anything either. */
    if (registry == NULL) {
        return NULL; /* nowhere to record a status */
    }
    if (registry->magic != MHXX_TYPE_REGISTRY_MAGIC) {
        registry->last_status = MHXX_TYPE_STATUS_ERR_NOT_INITIALISED;
        return NULL;
    }
    if (self == NULL) {
        registry->last_status = MHXX_TYPE_STATUS_ERR_NULL_DESCRIPTOR;
        return NULL;
    }
    if (name == NULL) {
        registry->last_status = MHXX_TYPE_STATUS_ERR_NULL_NAME;
        return NULL;
    }
    if (mhxx_type_descriptor_is_fresh(self) == 0) {
        registry->last_status = MHXX_TYPE_STATUS_ERR_DESCRIPTOR_DIRTY;
        return NULL;
    }

    /* --- 83FD18..83FD38, FIRST pack stage.
     *   ip    = size & 0xE07FFFFF                       (83FD18 BIC #0x1F800000)
     *   stage = [this+0x18] & 0x1F800000   (83FD1C LDR, 83FD28 AND #0x1F800000)
     *   stage = stage | ip                                              (83FD2C)
     *   stage = (stage & ~0xE0000000) | (flags << 29)  (83FD30 BIC, 83FD34 ORR)
     * The old packed word is READ before it is written, so the descriptor storage
     * must already hold defined values (the original's own descriptors are BSS or
     * already-initialised objects); no unknown word is assumed to be 0.  flags is
     * 3 bits and kind is 6 bits because the ARM shifts them into the word - extra
     * high bits are dropped by the shift, which is not an error here, and neither
     * lane's world meaning is claimed. */
    stage_word = (self->packed_word & MHXX_TYPE_PACKED_KIND_MASK) |
                 (size & MHXX_TYPE_PACKED_SIZE_STAGE_MASK);
    stage_word = (stage_word & ~MHXX_TYPE_PACKED_FLAGS_MASK) |
                 ((flags & (MHXX_TYPE_PACKED_FLAGS_MASK >>
                            MHXX_TYPE_PACKED_FLAGS_SHIFT))
                  << MHXX_TYPE_PACKED_FLAGS_SHIFT);
    self->packed_word = stage_word;                        /* 83FD38 STR */
    self->bucket_next = NULL;                              /* 83FD3C STR #0 */
    self->identity_word = MHXX_TYPE_VTABLE_IDENTITY_TAG;   /* 83FD40 STM {r3,r6} */
    self->name = name;                                     /*   +0x00 tag word,  */
                                                           /*   +0x04 name pointer */

    /* --- 83FD44..83FD60, the ID.  A non-zero explicit ID is stored UNCHANGED,
     * high bits and top bit included (STRNE [R4,#28]); only the auto ID loses the
     * top bit. */
    if (explicit_id != 0u) {
        self->id = explicit_id;
    } else {
        self->id = mhxx_type_auto_id(name);
    }

    /* --- 83FD64..83FD7C, SECOND pack stage, on the word just stored: the kind
     * lane is replaced, size and flags keep their first-stage value.  The order
     * is the original's - read, combine, store, and only then resolve the parent
     * - and it is preserved exactly rather than folded into the first stage. */
    self->packed_word =
        (self->packed_word & ~MHXX_TYPE_PACKED_KIND_MASK) |
        ((kind & (MHXX_TYPE_PACKED_KIND_MASK >> MHXX_TYPE_PACKED_KIND_SHIFT))
         << MHXX_TYPE_PACKED_KIND_SHIFT);

    /* --- 83FD78..83FD88: a NULL parent means the DEFAULT ROOT, not an error; the
     * original substitutes its BSS sentinel 0x00D84F6C, here the context's own
     * zeroed default_root. */
    parent_node = (parent != NULL) ? parent : &registry->default_root;
    self->parent = parent_node;

    /* --- 83FD8C..83FDB4: APPEND at the TAIL of the parent's child list.  This is
     * not a prepend and the tree is not rebuilt. */
    if (parent_node->first_child == NULL) {
        /* 83FD98 writes ONLY parent->first_child.  The original does NOT clear
         * this->next_sibling in this branch, so nothing here does either. */
        parent_node->first_child = self;
    } else {
        sibling = parent_node->first_child;
        while (sibling->next_sibling != NULL) { /* 83FDA0..83FDAC walk to the tail */
            sibling = sibling->next_sibling;
        }
        sibling->next_sibling = self;                    /* 83FDB0 */
        self->next_sibling = NULL;                       /* 83FDB4 */
    }

    /* --- 83FDB8..83FDC0: the bucket is indexed by the LOW BYTE of the stored ID
     * (LDRB [R4,#28] on the original little-endian ARM); id & 255 is the same
     * byte on any target, and the original lookup does exactly AND #255. */
    bucket_slot = &registry->buckets[self->id & (MHXX_TYPE_BUCKET_COUNT - 1u)];
    if (*bucket_slot == NULL) {
        /* 83FDC4 CMPs the bucket word with 0, and the same zero flag drives both
         * 83FDC8 STREQ R4,[R1,R0,LSL #2] - which stores THIS as the head of that
         * bucket - and the 83FDCC BEQ that branches straight to the return.  The
         * empty bucket really does receive the head, and nothing else: no
         * bucket-chain append, because bucket_next was already cleared at 83FD3C.
         * Without this store the call reported success while the node stayed
         * permanently invisible to the lookup at 0x0083FB44. */
        *bucket_slot = self;                             /* 83FDC8 STREQ */
        registry->last_status = MHXX_TYPE_STATUS_OK;
        return self;
    }

    /* 83FDD0..83FDF8: walk the whole bucket chain to its tail, comparing the full
     * 32-bit ID.  This chain and the parent's child list above are two separate
     * link sets and are written separately. */
    bucket_node = *bucket_slot;
    for (;;) {
        if (bucket_node->id == self->id) {
            /* 83FDE0..83FDE8 really calls the recovered 0x002E8738 comparison on
             * (this name, existing name).  The original DISCARDS the result - the
             * fall-through at 0x0083FDEC keeps walking - so there is no duplicate
             * ID/name rejection, no early return, no update of the existing node
             * and no unique-hash policy.  The call is still performed (the result
             * is dropped explicitly) instead of being skipped because it is
             * unused. */
            (void)mhxx_type_name_compare(self->name, bucket_node->name);
        }
        if (bucket_node->bucket_next == NULL) {
            break;                                       /* 83FDF4/83FDF8 exit */
        }
        bucket_node = bucket_node->bucket_next;
    }
    bucket_node->bucket_next = self;                     /* 83FDFC STR */

    /* 83FE00: R0 = this.  The registration's own success value is the descriptor
     * pointer - there is no Result and no status word in the original, so the
     * status recorded here is native-only bookkeeping. */
    registry->last_status = MHXX_TYPE_STATUS_OK;
    return self;
}
