/* Recovered original 0x0083FD00 - class-descriptor registration, plus its three
 * own supporting bodies 0x0083FAF4 (name hash), 0x0083FB44 (ID lookup) and
 * 0x002E8738 (name compare), and the two COMPLETE tree-sort bodies
 * 0x0083FB80..0x0083FC38 (default-root child list) and
 * 0x0083FC40..0x0083FCFC (recursive subtree child list).  This is a
 * class-METADATA registry: it links descriptors into a parent/child tree and into
 * a 256-bucket ID hash chain.  It allocates nothing, calls no factory and
 * executes no original ARM code.
 *
 * WHAT THE ORIGINAL DOES (0x0083FD00..0x0083FE04, ARM, COMPLETE; the body ends
 * with pop {r4,r5,r6,r7,r8,pc} and its three literals are the words at
 * 0x0083FE08 / 0x0083FE0C / 0x0083FE10)
 *   f(r0 = this, r1 = name, r2 = parent, r3 = size;
 *     after push {r4,r5,r6,r7,r8,lr}: LDM [sp+24] -> {explicit id, flags, kind})
 *     ip = size & ~0x1F800000                    (83FD18 BIC #0x1F800000)
 *     temp  = [this+0x18] & 0x1F800000           (83FD1C/83FD28)
 *     temp |= ip                                 (83FD2C)
 *     temp  = (temp & ~0xE0000000) | (flags << 29)   (83FD30 / 83FD34)
 *     [this+0x18] = temp                         (83FD38)
 *     [this+0x14] = 0                            (83FD3C) - bucket link cleared
 *     [this+0x00] = 0x00CE9CF0, [this+0x04] = name  (83FD40 STM {r3,r6})
 *     if (explicit id != 0)  [this+0x1C] = explicit id     (83FD44..83FD4C)
 *     else [this+0x1C] = f_hash(name, ~0) & 0x7FFFFFFF     (83FD50..83FD60)
 *     [this+0x18] = ([this+0x18] & ~0x1F800000) | ((kind << 23) & 0x1F800000)
 *                                                (83FD64..83FD7C, SECOND pack)
 *     parent = (parent != 0) ? parent : 0x00D84F6C          (83FD78..83FD88)
 *     if (parent->first_child == 0)                        (83FD90..83FD9C)
 *         parent->first_child = this       (this->next_sibling NOT written here)
 *     else walk next_sibling to the tail, tail->next_sibling = this,
 *          this->next_sibling = 0                          (83FDA0..83FDB4)
 *     bucket = buckets[low byte of [this+0x1C]]            (83FDB8..83FDC0 LDRB)
 *     if (bucket empty) bucket = this                      (83FDC8)
 *     else walk bucket_next; on a FULL 32-bit ID match call 0x0083FDE8 ->
 *          0x002E8738(name, other->name) and IGNORE the result (the original
 *          falls through at 0x0083FDEC: no duplicate rejection, no early return,
 *          no update of the existing node); finally tail->bucket_next = this
 *     r0 = this                                            (83FE00)
 *   The constructor touches NOTHING else: it never writes [this+0x0C]
 *   (first_child) and never writes [this+0x08] in the empty-sibling branch.
 *
 * SUPPORTING BODIES (all COMPLETE captures, not partial)
 *   0x0083FAF4..0x0083FB3C name hash: reflected table walk, seed in r1, literal
 *     0x0083FB40 = table 0x00C84E6C.  Per non-NUL byte:
 *     state = table[byte ^ (state & 0xFF)] ^ (state >> 8); NO final XOR; an empty
 *     name returns the seed unchanged (the 83FAF8 first-byte test skips the loop).
 *   0x0083FB44..0x0083FB78 ID lookup: buckets[id & 255], then compare the full
 *     32-bit ID at +0x1C and follow bucket_next (+0x14) while non-null; returns
 *     the node or 0.  "Not found" really returns 0.
 *   0x002E8738..0x002E8824 name compare: see mhxx_type_name_compare below.  Every
 *     branch inside it (0x002E87F8, 0x002E8798, 0x002E87D0, 0x002E8820) returns
 *     inside the captured range, so the body is complete.
 *   0x0083FB80..0x0083FC38 default-root child-list sort: COMPLETE capture.  Its
 *     literal at 0x0083FC3C is 0x00D84F6C (the original default-root sentinel).
 *     The body selection-sorts the default root's child list and then calls
 *     0x0083FC40 on each sorted child.
 *   0x0083FC40..0x0083FCFC recursive subtree sort: COMPLETE capture.  It
 *     selection-sorts one node's child list, commits the sorted list to that
 *     node's first_child, then recurses into every child.  Both captured bodies
 *     use the SAME selection/mutation/recursion order, so one static helper
 *     serves both levels; this is the algorithm behind
 *     mhxx_type_registry_sort_default_root().
 *   0x0030B618 remains a separate, unrelated capture: its tail is only BX LR, so
 *     there is NO proven unregister/destructor path and none is modelled.
 *
 * PROVEN, NOT ASSUMED
 *   The 256-word table at 0x00C84E6C (1024 bytes) was matched entry by entry to
 *   the bitwise recurrence with the polynomial 0x00C84E6C[128] = 0xEDB88320
 *   (docs/evidence/static-native/engine-entry-chain-v1/type-registry-code-
 *   preflight-v1/facts.json).  This file therefore derives the table from that
 *   polynomial instead of copying 256 constants.
 *   NOT proven, and therefore not claimed: the official class or symbol name of
 *   0x00CE9CF0 / of the descriptor type.  0x00CE9CF0 is stored as an IDENTITY
 *   WORD only - it is NOT a native function pointer, NOT a vtable to call, and no
 *   virtual/factory call is restored here.  1783 constructor entries are traced
 *   statically (their descriptor names, parents and sizes appear as TEXT in the
 *   parent's static trace) and only entries 0..7 have bounded 0x80 captures, so
 *   not even those 8 are fully recovered and NO constructor - let alone all 1783
 *   - has been executed natively.  The game entry point, resources, GXM, CG audio
 *   and the menu are all still unrecovered; nothing here initialises the game.
 */
#ifndef MHXX_RECOMPILED_TYPE_REGISTRY_H
#define MHXX_RECOMPILED_TYPE_REGISTRY_H

#include <stdint.h>

/* ---------------------------------------------------------------------------
 * NATIVE WORD-TARGET CONTRACT
 *   The three packed fields and the ID are 32-bit unsigned, and every shift in
 *   the recovered bodies is an UNSIGNED logical shift/truncation; no C bitfield
 *   is used anywhere, because bitfield lane order is implementation-defined.
 * ------------------------------------------------------------------------- */
_Static_assert(sizeof(uint32_t) == 4u, "type registry needs a 32-bit unsigned word");
_Static_assert((uint32_t)1u >> 1u == 0u, "type registry needs logical right shift");
_Static_assert(sizeof(uint32_t) == sizeof(void *) ||
                   sizeof(uint32_t) < sizeof(void *),
               "uint32_t must not be wider than a native pointer");

/* Source-identity word stored at descriptor +0x00 (literal 0x0083FE08).  Trace
 * metadata ONLY: never dereferenced, never cast to a function pointer, and no
 * original virtual call is routed through it. */
#define MHXX_TYPE_VTABLE_IDENTITY_TAG 0x00CE9CF0u

/* Genuine BSS originals of the registry state: the 32-byte default-parent
 * sentinel at 0x00D84F6C (literal 0x0083FE0C) and the 256 pointer words at
 * 0x00D84F8C (literal 0x0083FE10, and the literal of the lookup at 0x0083FB7C).
 * 0x00D84F6C + 32 == 0x00D84F8C, i.e. the two are adjacent in the original BSS.
 * Both are initially ZERO in BSS: the default root is NOT a fake "initialised
 * class" and carries no tag, name or self-parent. */
#define MHXX_TYPE_DEFAULT_PARENT_VA 0x00D84F6Cu
#define MHXX_TYPE_BUCKETS_VA 0x00D84F8Cu
#define MHXX_TYPE_BUCKET_COUNT 256u

/* Reflected polynomial behind the original 0x00C84E6C table, from table[128]. */
#define MHXX_TYPE_NAME_HASH_POLY 0xEDB88320u
/* The constructor's own auto-ID seed: 83FD54 is MVN R1,#0, i.e. ~0u. */
#define MHXX_TYPE_NAME_HASH_SEED 0xFFFFFFFFu
/* 83FD5C is BIC R0,#0x80000000 - the auto ID drops only the top bit.  An
 * EXPLICIT non-zero ID is stored unchanged, high bits included. */
#define MHXX_TYPE_AUTO_ID_HIGH_MASK 0x80000000u

/* Packed word (descriptor +0x18) lane split, taken literally from the ARM
 * masks/shifts.  These three names are DESCRIPTIVE ONLY: the capture proves the
 * bit arithmetic, not any world meaning, version number or allocator flag. */
#define MHXX_TYPE_PACKED_KIND_MASK 0x1F800000u  /* bits 23..28, 6 bits (kind<<23) */
#define MHXX_TYPE_PACKED_KIND_SHIFT 23u
#define MHXX_TYPE_PACKED_FLAGS_MASK 0xE0000000u /* bits 29..31, 3 bits (flags<<29) */
#define MHXX_TYPE_PACKED_FLAGS_SHIFT 29u
/* FINAL size field: bits 0..22 only, i.e. what the 4th argument still contributes
 * once BOTH pack stages have run, and what mhxx_type_packed_size() extracts. */
#define MHXX_TYPE_PACKED_SIZE_MASK 0x007FFFFFu
/* Constructor STAGE mask, NOT a field: 83FD18 BIC and 83FD28 AND use the same ARM
 * rotate immediate 0x1F800000, so the FIRST pack stage keeps bits 0..22 AND
 * 29..31 of the size argument (= 0xE07FFFFF) while the old packed word
 * contributes only bits 23..28.  Bits 29..31 are cleared and replaced by flags
 * two instructions later (83FD30 BIC / 83FD34 ORR), which is why this stage mask
 * must never be mixed into the final size field above. */
#define MHXX_TYPE_PACKED_SIZE_STAGE_MASK 0xE07FFFFFu

/* One recovered class descriptor.  The field ORDER is the original layout; the
 * links are real native pointers, so on a 64-bit host the offsets differ from
 * the original 32-bit word offsets.  Nothing here truncates a native pointer
 * into a u32, casts an original VA, or uses read32/guest mapping. */
typedef struct mhxx_type_descriptor {
    uint32_t identity_word;                    /* original +0x00: the tag above  */
    const char *name;                          /* original +0x04: stored, never  */
                                               /* copied - the caller owns the   */
                                               /* string for the node's whole    */
                                               /* lifetime                        */
    struct mhxx_type_descriptor *next_sibling; /* original +0x08: next child of   */
                                               /* the same parent (APPEND order)  */
    struct mhxx_type_descriptor *first_child;  /* original +0x0C: never written   */
                                               /* by the recovered constructor    */
    struct mhxx_type_descriptor *parent;       /* original +0x10                  */
    struct mhxx_type_descriptor *bucket_next;  /* original +0x14: ID chain        */
    uint32_t packed_word;                      /* original +0x18: READ first,    */
                                               /* then written twice              */
    uint32_t id;                               /* original +0x1C                  */
} mhxx_type_descriptor;

#if UINTPTR_MAX == 0xFFFFFFFFu
/* A 32-bit target reproduces the original 8-word / 32-byte record exactly:
 * u32@0, five native pointers @4 / @8 / @12 / @16 / @20, u32@24 (packed) and
 * u32@28 (id), with no padding. */
_Static_assert(sizeof(mhxx_type_descriptor) == 32u,
               "32-bit layout must match the original 32-byte descriptor");
#elif UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu
/* LP64 host layout - NATIVE layout only, NOT the original 32-byte record and
 * never a raw original ABI image: u32 identity@0 plus 4 bytes of alignment
 * padding, five native pointers @8 (name), @16 (next_sibling), @24 (first_child),
 * @32 (parent), @40 (bucket_next), then u32 packed@48 and u32 id@52 = 56 bytes.
 * Native pointers are never truncated into the original 32-bit words. */
_Static_assert(sizeof(mhxx_type_descriptor) == 56u,
               "64-bit descriptor layout changed from the documented native form");
#endif

/* Native-only status domain.  It is deliberately local: the original returns the
 * descriptor pointer (R0 = this) and has no Result at all, so no 3DS Result, no
 * guest handle and no platform error is invented here.  Out-of-band because the
 * registration itself must keep returning `this`. */
typedef enum mhxx_type_status {
    MHXX_TYPE_STATUS_OK = 0,
    MHXX_TYPE_STATUS_ERR_NULL_REGISTRY,    /* registry context argument was NULL  */
    MHXX_TYPE_STATUS_ERR_NOT_INITIALISED,  /* magic absent: init never completed  */
    MHXX_TYPE_STATUS_ERR_ALREADY_INIT,     /* context already cleared once        */
    MHXX_TYPE_STATUS_ERR_NULL_DESCRIPTOR,  /* `this` argument was NULL            */
    MHXX_TYPE_STATUS_ERR_NULL_NAME,        /* name argument was NULL              */
    MHXX_TYPE_STATUS_ERR_DESCRIPTOR_DIRTY, /* `this` already carries an identity  */
                                           /* word or a name, i.e. it is not a     */
                                           /* fresh unlinked node                 */
    MHXX_TYPE_STATUS_ERR_REGISTRY_UNSET    /* status accessor on a NULL context    */
} mhxx_type_status;

/* The registry context: the native form of the original BSS pair
 * (0x00D84F6C sentinel + 0x00D84F8C buckets).  It has NO static mutable global
 * state - the owner (the start-up state that runs the constructor phase) holds
 * this object, and the module owns no storage of its own.
 *   init_status is written by mhxx_type_registry_init() so a caller that ignores
 * the return value can still see why nothing was initialised. */
typedef struct mhxx_type_registry {
    uint32_t magic;                  /* native-only sentinel, NOT original data  */
    mhxx_type_status init_status;    /* last mhxx_type_registry_init() outcome   */
    mhxx_type_status last_status;    /* last register() result, not lookup/init  */
    uint32_t reserved0;              /* keeps the record word-aligned            */
    mhxx_type_descriptor default_root; /* original 0x00D84F6C sentinel: all zero  */
    mhxx_type_descriptor *buckets[MHXX_TYPE_BUCKET_COUNT]; /* 0x00D84F8C         */
} mhxx_type_registry;

/* Native sentinel written by init.  A project-local tag, never original bytes. */
#define MHXX_TYPE_REGISTRY_MAGIC 0x4D545952u /* "MTYR" */

/* One-time, quiescent-phase clear of the native equivalent of the original BSS
 * state: zeroes the default root and all 256 buckets and writes the magic.
 * The original needed no such call (BSS starts zero), so this maps the BSS
 * precondition, not a recovered function.  Therefore:
 *   - it must run BEFORE the constructor phase and never per registration;
 *   - it refuses to clear a context that is already initialised (a mid-phase
 *     clear would drop every registered node), reporting
 *     MHXX_TYPE_STATUS_ERR_ALREADY_INIT: the registration data - magic,
 *     default_root, all 256 buckets and the linked graph - is left unchanged and
 *     stays usable, and only the init_status diagnostic field records the
 *     refusal;
 *   - it takes no lock: the captured bodies contain no lock, and the
 *     constructor phase is single-threaded by caller contract.
 * The storage handed in must be EXPLICITLY ZERO-INITIALISED native storage
 * before the call: a .bss/.data object, calloc, an = {0} initialiser, or a buffer
 * the caller cleared word by word.  A freshly malloc'd, uninitialised object is
 * INSUFFICIENT - this function reads magic first, and indeterminate storage would
 * be judged instead of refused; it never assumes an unknown word is 0.
 * (Descriptor storage is covered separately by mhxx_type_register().) */
mhxx_type_status mhxx_type_registry_init(mhxx_type_registry *registry);

/* Last REGISTRATION outcome of this context: the reason of the most recent
 * refused mhxx_type_register(), or MHXX_TYPE_STATUS_OK after one that actually
 * registered; a successful mhxx_type_registry_init() resets it to OK.  It is NOT
 * the result of a lookup - that body is const and never writes it - NOT the init
 * result (init reports through its return value and through init_status), and NOT
 * a readiness flag: readiness is the magic, observed through mhxx_type_registry_
 * init()'s return or through a registration/lookup attempt.  It requires defined
 * context storage, i.e. a context that is at least zero-initialised; this accessor
 * adds no state, no new API and no guard of its own - a caller that must prove a
 * FULLY initialised context uses the magic or the init return value, not this
 * field. */
mhxx_type_status mhxx_type_registry_last_status(const mhxx_type_registry *registry);

/* Textual name of a status value, for native diagnostics only. */
const char *mhxx_type_status_name(mhxx_type_status status);

/* Recovered 0x0083FD00..0x0083FE04 - the real native registration body.  The
 * seven semantic inputs of the original ABI are kept exactly (r0 this, r1 name,
 * r2 parent, r3 size, then the three caller-stack words: explicit ID, flags,
 * kind); only the registry context is added, because the native code has no
 * 0x00D84Fxx globals.  Returns `this` on actual registration - the original's
 * own R0 - and NULL only when a native precondition refused the call before any
 * mutation.  There is no rollback machinery: the original mutates in place.
 * Preconditions of the native interface:
 *   - CHECKED here (before any write): registry non-NULL and initialised, this
 *     non-NULL and fresh (identity word and name both still zero), name non-NULL.
 *   - CALLER contract, NOT checked (exactly as in the original, which cannot
 *     check it either): `name` is a valid NUL-terminated string that outlives the
 *     node; `parent` - and every node already linked into a child, sibling or
 *     bucket chain - must be live, valid, INITIALIZED descriptor storage (or the
 *     context's default root), but it need NOT be registered already: a source
 *     constructor legitimately runs before its own parent's constructor, and
 *     this body neither verifies the parent nor clears self->first_child.  Such a
 *     not-yet-registered parent is a real zero-initialised descriptor, NOT a fake
 *     "initialised parent class" invented here.  The child, sibling and bucket
 *     links must be defined, acyclic and tail-terminated, and the whole node set
 *     must stay valid for the registry's lifetime; the descriptor's own storage
 *     must be defined - the original reads [this+0x18] BEFORE writing it and the
 *     freshness test reads identity_word and name, so a zero-initialised (BSS or
 *     explicitly cleared) descriptor is the documented input and no unknown value
 *     is assumed to be 0.  first_child and next_sibling keep what they held: the
 *     recovered constructor never writes [this+0x0C], and skips [this+0x08] in
 *     the empty-sibling branch.
 *   - A NULL parent is NOT an error: in the original it means the default root.
 *   - flags and kind are masked by shifts exactly as the ARM does (3 and 6
 *     bits); extra high bits are dropped, not refused. */
mhxx_type_descriptor *mhxx_type_register(mhxx_type_registry *registry,
                                         mhxx_type_descriptor *self,
                                         const char *name,
                                         mhxx_type_descriptor *parent,
                                         uint32_t size,
                                         uint32_t explicit_id,
                                         uint32_t flags,
                                         uint32_t kind);

/* Recovered 0x0083FB44..0x0083FB78 - ID lookup: buckets[id & 255], full 32-bit
 * ID compare, then follow bucket_next.  Returns the descriptor, or NULL when it
 * is absent: NULL is the original's real "not found" return, not a stub failure
 * (it carries no status either). */
mhxx_type_descriptor *mhxx_type_lookup(const mhxx_type_registry *registry,
                                       uint32_t id);

/* Recovered 0x0083FB80..0x0083FC38 + 0x0083FC40..0x0083FCFC - the complete
 * default-root tree sort.  It re-links ONLY the child lists reachable from
 * registry->default_root; no bucket is scanned, so a node reachable only through
 * a bucket chain (or a not-yet-default-root-linked parent's child) is untouched.
 * At each node the same stable selection sort is applied to the CURRENT child
 * list, repeatedly scanning it from its head:
 *   best = head, best_prev = prev = NULL; for every cur from head:
 *   replace best/best_prev only when mhxx_type_name_compare(best->name,
 *   cur->name) > 0 (a STRICT signed test: equal names keep the earlier node);
 *   unlink BEST from the remaining list (best_prev->next_sibling = best->
 *   next_sibling, or node->first_child = best->next_sibling when best is the
 *   head), set best->next_sibling = NULL, append best at the sorted tail and
 *   repeat until the remaining head is NULL; then commit
 *   node->first_child = sorted_head.  Only AFTER that commit are the sorted
 *   children visited in order and the same routine recursed into each one.  An
 *   empty child list performs no comparison, no recursion, and leaves
 *   first_child == NULL.
 *   The order is ASCENDING unsigned-byte, case-sensitive name order (the exact
 *   byte-path order of mhxx_type_name_compare, whose sign/zero result is all
 *   that strict >0 consumes) and is STABLE for equal names.  Only
 *   first_child/next_sibling of source nodes are rewritten: parent, bucket_next,
 *   id, packed_word, identity_word, every name pointer, the default root's own
 *   fields, all 256 buckets, magic and last_status are not touched.  There is no
 *   qsort, array, temporary allocation, reversal, deduplication, hash rebuild, ID
 *   sort or name normalisation, no libc string call, no callback/virtual call,
 *   no numeric address dispatch, and no guest-memory or budget access; all links
 *   stay typed native pointers (never truncated to uint32_t).
 *   Status domain (native, not a 3DS Result): a NULL registry returns
 *   MHXX_TYPE_STATUS_ERR_NULL_REGISTRY; an absent/foreign magic returns
 *   MHXX_TYPE_STATUS_ERR_NOT_INITIALISED; both are decided BEFORE any mutation.
 *   A valid context performs the real algorithm and returns
 *   MHXX_TYPE_STATUS_OK.  It does NOT write last_status (that field stays
 *   register-only) and reports only this call's status through its return value.
 *   Preconditions are the caller's, not newly validated here: an OWNED,
 *   initialised context; every name reachable from default_root is a non-NULL,
 *   NUL-terminated string valid for the registry's lifetime; the child/sibling
 *   graph reachable from default_root is FINITE and ACYCLIC (the recursive walk
 *   has no cycle or length budget); and no concurrent registration, sort or other
 *   link mutation is in flight while this rewires the lists.  Registering a child
 *   before its own parent remains legal: only what is reachable from
 *   default_root at call time is sorted, and a still-unreachable parent's child
 *   list is not probed.  Equal names and full-ID collisions are relevant only to
 *   order/stability; bucket placement and bucket order are untouched.  This is
 *   metadata-tree ordering, NOT a claim that a game root, runtime class driver or
 *   the 1783 constructors are now wired up. */
mhxx_type_status mhxx_type_registry_sort_default_root(mhxx_type_registry *registry);

/* Recovered 0x0083FAF4..0x0083FB3C - the name hash, and 0x0083FD50..0x0083FD60's
 * auto-ID rule.  state = table[byte ^ (state & 0xFF)] ^ (state >> 8) over the
 * non-NUL bytes only, no final XOR; an empty name returns `seed` unchanged.  The
 * table is generated on demand from MHXX_TYPE_NAME_HASH_POLY, which the capture
 * proves equals the 0x00C84E6C table.  mhxx_type_auto_id() is the constructor's
 * own rule: hash(name, ~0u) & 0x7FFFFFFF. */
uint32_t mhxx_type_name_hash(const char *name, uint32_t seed);
uint32_t mhxx_type_auto_id(const char *name);

/* Native unsigned-byte comparison helper for the recovered registry, built from
 * 0x002E8738..0x002E8824.  It is NOT a universal raw-ABI replacement for that
 * routine: the original picks between two paths on alignment and this helper
 * reproduces exactly one of them.
 *   byte path (0x002E87F8 loop, plus the three-way pre-align prologue):
 *     returns (int)a[i] - (int)b[i] as a 32-bit int, bytes read unsigned, at the
 *     first byte where a is NUL or where the two differ;
 *   word path (0x002E8798 loop with UQSUB8/QSUB8 and the 0x01010101 literal):
 *     returns the same first-lane difference saturated into the int8 lane and
 *     shifted left into the TOP byte of R0 (lsl 16/8/24 selection at
 *     0x002E87E0..0x002E87F0), i.e. a scaled/saturated magnitude that depends on
 *     how the two strings happen to be aligned.
 * GUARANTEED here, for every defined NUL-terminated pair: the EXACT byte-path
 * difference (never collapsed to strcmp's signum), and with it equality and sign.
 * NOT guaranteed: the word path's raw numeric result - the portable byte loop
 * deliberately does not emulate that scaled magnitude, and no vector-instruction
 * or word-overread emulation is claimed.  Both paths agree on zero and on sign,
 * which is all any known caller needs: the constructor ignores the value
 * (fall-through at 0x0083FDEC, while still making every collision call) and the
 * complete 0x0083FB80..0x0083FC38 / 0x0083FC40..0x0083FCFC sort bodies test it
 * against zero (strict signed >0 selection, equality keeps the earlier node), so
 * no current caller uses a magnitude.  This is an observational-contract caveat
 * about this ONE routine only: nothing here claims that all six recovered
 * routines reproduce the original raw ABI magnitudes universally.  Not standard
 * strcmp, not strcpy, and it calls nothing. */
int mhxx_type_name_compare(const char *a, const char *b);

/* Packed-word extraction: pure masking, no interpretation.  The original never
 * documents what size/flags/kind mean, and nothing here guesses. */
static inline uint32_t mhxx_type_packed_size(uint32_t packed)
{
    return packed & MHXX_TYPE_PACKED_SIZE_MASK; /* bits 0..22 only, no flags lane */
}

static inline uint32_t mhxx_type_packed_flags(uint32_t packed)
{
    return (packed & MHXX_TYPE_PACKED_FLAGS_MASK) >> MHXX_TYPE_PACKED_FLAGS_SHIFT;
}

static inline uint32_t mhxx_type_packed_kind(uint32_t packed)
{
    return (packed & MHXX_TYPE_PACKED_KIND_MASK) >> MHXX_TYPE_PACKED_KIND_SHIFT;
}

#endif /* MHXX_RECOMPILED_TYPE_REGISTRY_H */
