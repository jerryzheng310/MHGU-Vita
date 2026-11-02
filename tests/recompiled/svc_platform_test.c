/* Controlled host tests for the recovered native platform glue.
 *
 * WHAT THESE TESTS ARE
 *   Fixtures.  Every callback below is a deliberate test double owned by this
 *   file: it records what the recovered function passed it and returns a value
 *   the test chose.  No test allocates a handle, starts a service, touches a
 *   real kernel object or claims that a production Service Manager binding
 *   exists.  An accepted handle value is accepted only as the ABI word some
 *   future real binding would provide.
 *
 * WHAT THEY OBSERVE
 *   Real control flow: callback invocation counts, the exact pointers handed out,
 *   the order in which the request words and the caller's out word are committed
 *   relative to the callback, the returned outcome words, and the untouched
 *   opaque remainder of the 512-byte thread-local region.  Expected values are
 *   derived from the recovered instruction provenance (0x00010002 / 0x20 / bit
 *   31), never read back out of a buffer after the call to be compared with
 *   itself.
 *
 * NOT CLAIMED
 *   These are not production-service, engine or gameplay acceptance tests, and
 *   passing them proves nothing about the still-interpreter-linked Vita build.
 */
#include "svc_platform.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Protocol/provenance derived expectations. */
#define TEST_INITIAL_OUT_WORD 0xAAAAAAAAu /* the caller's pre-existing word       */
#define TEST_PROVIDED_OUT_WORD 0x12345678u
#define TEST_PROVIDED_OUT_WORD_2 0x00000000u
#define TEST_PROVIDED_HANDLE_FFFF 0xFFFFFFFFu
#define TEST_REPLY_HEADER 0x00010040u
#define TEST_REPLY_SENTINEL 0xAAAAAAAAu
#define TEST_SERVICE_RESULT_ZERO 0x00000000u
#define TEST_SERVICE_RESULT_NONZERO 0x00000010u
#define TEST_SERVICE_RESULT_ONE 0x00000001u
#define TEST_SERVICE_RESULT_NEGATIVE 0xC0001234u
#define TEST_SERVICE_RESULT_HIGH 0x80000001u
#define TEST_SERVICE_RESULT_FFFF 0xFFFFFFFFu
#define TEST_TRANSPORT_OK 0x00000000u
#define TEST_TRANSPORT_FAIL_FFFF 0xFFFFFFFFu
#define TEST_TRANSPORT_FAIL_MIN 0x80000000u
#define TEST_TRANSPORT_FAIL_TYPICAL 0xC0000034u
#define TEST_SESSION_ZERO 0x00000000u
#define TEST_SESSION_A 0x0000002Au
#define TEST_SESSION_B 0xFFFFFFFFu
#define TEST_TLS_FILL 0xC7u
#define TEST_CANARY_HEAD 0xA5A5A5A5u
#define TEST_CANARY_TAIL 0x5A5A5A5Au

static unsigned g_checks;
static unsigned g_failures;

static void check_condition(int line, const char *what, int ok)
{
    g_checks += 1u;
    if (ok == 0) {
        g_failures += 1u;
        (void)printf("FAIL %s:%d: %s\n", "svc_platform_test.c", line, what);
    }
}

static void check_u32(int line, const char *what, uint32_t actual, uint32_t expected)
{
    g_checks += 1u;
    if (actual != expected) {
        g_failures += 1u;
        (void)printf("FAIL svc_platform_test.c:%d: %s: got 0x%08lX expected 0x%08lX\n",
                     line, what, (unsigned long)actual, (unsigned long)expected);
    }
}

#define CHECK(cond) check_condition(__LINE__, #cond, (cond) ? 1 : 0)
#define CHECK_U32(actual, expected) check_u32(__LINE__, #actual, (uint32_t)(actual), (uint32_t)(expected))

/* ------------------------------------------------------------------------- */
/* ConnectToPort fixture                                                     */
/* ------------------------------------------------------------------------- */

typedef struct connect_fixture {
    unsigned calls;
    const char *last_name; /* pointer identity the recovered function passed    */
    char name_copy[8];
    int observed_out_word_valid;
    uint32_t observed_out_word; /* value of the caller word DURING the callback */
    uint32_t *watch_out;        /* test-only alias arranged by the fixture       */
    mhxx_native_status status;
    uint32_t transport_result;
    uint32_t output_word;
    int return_zero_reply; /* 1: hand back a zero-initialised reply struct     */
} connect_fixture;

static void connect_fixture_init(connect_fixture *fixture)
{
    (void)memset(fixture, 0, sizeof *fixture);
    fixture->status = MHXX_NATIVE_STATUS_COMPLETE;
    fixture->transport_result = TEST_TRANSPORT_OK;
    fixture->output_word = TEST_PROVIDED_OUT_WORD;
}

static mhxx_native_connect_reply connect_fixture_cb(const char *port_name, void *userdata)
{
    connect_fixture *fixture = (connect_fixture *)userdata;
    mhxx_native_connect_reply reply;

    fixture->calls += 1u;
    fixture->last_name = port_name;
    if (port_name != NULL) {
        size_t i = 0u;
        while (((i + 1u) < sizeof fixture->name_copy) && (port_name[i] != '\0')) {
            fixture->name_copy[i] = port_name[i];
            i += 1u;
        }
        fixture->name_copy[i] = '\0';
    }
    if (fixture->watch_out != NULL) {
        fixture->observed_out_word = *fixture->watch_out;
        fixture->observed_out_word_valid = 1;
    }
    if (fixture->return_zero_reply != 0) {
        /* Regression fixture: a binding that ran and filled nothing in.  Every
         * field is zero, so `status` is MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE
         * (the enum's zero value) and must not read as completion. */
        mhxx_native_connect_reply zero_reply = {0};

        return zero_reply;
    }
    reply.status = fixture->status;
    reply.transport_result = fixture->transport_result;
    reply.output_word = fixture->output_word;
    return reply;
}

/* ------------------------------------------------------------------------- */
/* SendSyncRequest32 fixture                                                 */
/* ------------------------------------------------------------------------- */

typedef struct ipc_fixture {
    unsigned calls;
    void *last_userdata;
    uint32_t seen_session_word;
    int pair_pointer_matches;
    mhxx_native_command_pair *expected_pair; /* test-set: &env->tls->command_pair */
    uint32_t seen_header;
    uint32_t seen_word1;
    mhxx_native_status status;
    uint32_t transport_result;
    int write_reply;
    uint32_t reply_header;
    uint32_t reply_word1;
    int return_zero_reply; /* 1: hand back a zero-initialised reply struct     */
} ipc_fixture;

static void ipc_fixture_init(ipc_fixture *fixture)
{
    (void)memset(fixture, 0, sizeof *fixture);
    fixture->status = MHXX_NATIVE_STATUS_COMPLETE;
    fixture->transport_result = TEST_TRANSPORT_OK;
    fixture->write_reply = 1;
    fixture->reply_header = TEST_REPLY_HEADER;
    fixture->reply_word1 = TEST_SERVICE_RESULT_NONZERO;
}

static mhxx_native_ipc_reply ipc_fixture_cb(void *userdata, uint32_t session_word,
                                            mhxx_native_command_pair *reply_pair)
{
    ipc_fixture *fixture = (ipc_fixture *)userdata;
    mhxx_native_ipc_reply reply;

    fixture->calls += 1u;
    fixture->last_userdata = userdata;
    fixture->seen_session_word = session_word;
    fixture->pair_pointer_matches = (reply_pair == fixture->expected_pair) ? 1 : 0;
    if (reply_pair != NULL) {
        /* Whatever the recovered function committed before this call. */
        fixture->seen_header = reply_pair->header;
        fixture->seen_word1 = reply_pair->word1;
        if ((fixture->write_reply != 0) && (fixture->status == MHXX_NATIVE_STATUS_COMPLETE)) {
            /* The binding owns both output words on completion. */
            reply_pair->header = fixture->reply_header;
            reply_pair->word1 = fixture->reply_word1;
        }
    }
    if (fixture->return_zero_reply != 0) {
        /* Same shape as the ConnectToPort fixture: the call really happened, the
         * pair was observed, but the reply struct comes back all zero. */
        mhxx_native_ipc_reply zero_reply = {0};

        return zero_reply;
    }
    reply.status = fixture->status;
    reply.transport_result = fixture->transport_result;
    return reply;
}

/* ------------------------------------------------------------------------- */
/* Thread-local region helpers                                               */
/* ------------------------------------------------------------------------- */

typedef struct tls_canary_region {
    uint32_t head;
    mhxx_native_tls tls;
    uint32_t tail;
} tls_canary_region;

static void tls_poison(mhxx_native_tls *tls, uint8_t *snapshot)
{
    (void)memset(tls, (int)TEST_TLS_FILL, sizeof *tls);
    tls->placeholder = MHXX_NATIVE_PLACEHOLDER_POISON;
    (void)memcpy(snapshot, tls, sizeof *tls);
}

/* Compare every byte of the region EXCEPT the 8-byte command pair, which the
 * binding legitimately rewrites.  *compared receives the number of bytes
 * actually examined (must be 504). */
static int tls_opaque_matches(const mhxx_native_tls *tls, const uint8_t *snapshot,
                              unsigned *compared)
{
    const uint8_t *now = (const uint8_t *)tls;
    int ok = 1;
    unsigned n = 0u;
    size_t i;

    for (i = 0u; i < MHXX_NATIVE_TLS_PAIR_OFFSET; i += 1u) {
        n += 1u;
        if (now[i] != snapshot[i]) {
            ok = 0;
        }
    }
    for (i = (size_t)MHXX_NATIVE_TLS_PAIR_OFFSET + (size_t)MHXX_NATIVE_PAIR_BYTES;
         i < (size_t)MHXX_NATIVE_TLS_BYTES; i += 1u) {
        n += 1u;
        if (now[i] != snapshot[i]) {
            ok = 0;
        }
    }
    if (compared != NULL) {
        *compared = n;
    }
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Layout contract                                                           */
/* ------------------------------------------------------------------------- */

static void test_layout_contract(void)
{
    (void)printf("== layout contract\n");
    CHECK_U32((uint32_t)sizeof(mhxx_native_tls), MHXX_NATIVE_TLS_BYTES);
    CHECK_U32((uint32_t)offsetof(mhxx_native_tls, command_pair), MHXX_NATIVE_TLS_PAIR_OFFSET);
    CHECK_U32((uint32_t)offsetof(mhxx_native_tls, placeholder), MHXX_NATIVE_TLS_PLACEHOLDER_OFFSET);
    CHECK_U32((uint32_t)sizeof(mhxx_native_command_pair), MHXX_NATIVE_PAIR_BYTES);
    CHECK_U32((uint32_t)offsetof(mhxx_native_command_pair, word1), 4u);
    CHECK_U32((uint32_t)MHXX_NATIVE_TLS_PAIR_OFFSET, 0x80u);
    CHECK_U32((uint32_t)MHXX_NATIVE_TLS_PLACEHOLDER_OFFSET, 0x88u);
    CHECK_U32((uint32_t)MHXX_NATIVE_TLS_OPAQUE_BYTES, 504u);
    CHECK_U32((uint32_t)MHXX_NATIVE_REQUEST_HEADER, 0x00010002u);
    CHECK_U32((uint32_t)MHXX_NATIVE_REQUEST_DESCRIPTOR, 32u); /* 0x20 is 32 decimal */
    CHECK_U32((uint32_t)MHXX_NATIVE_TRANSPORT_FAILURE_BIT, 0x80000000u);
}

/* ------------------------------------------------------------------------- */
/* ConnectToPort: success path                                               */
/* ------------------------------------------------------------------------- */

static void test_connect_success_stores_after_callback(void)
{
    static const char port_name[] = "srv:";
    connect_fixture fixture;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    uint32_t out_word = TEST_INITIAL_OUT_WORD;

    (void)printf("== connect: complete reply stores the provided word after the callback\n");
    connect_fixture_init(&fixture);
    fixture.transport_result = TEST_TRANSPORT_OK;
    fixture.output_word = TEST_PROVIDED_OUT_WORD;
    fixture.watch_out = &out_word;

    (void)memset(&env, 0, sizeof env);
    env.tls = NULL; /* ConnectToPort does not touch the thread-local pair */
    env.published_session = NULL;
    env.userdata = &fixture;
    env.connect_port = connect_fixture_cb;

    outcome = mhxx_native_connect_port(&env, &out_word, port_name);

    CHECK_U32(fixture.calls, 1u);
    CHECK(fixture.last_name == port_name); /* name pointer passed through unchanged */
    CHECK(strcmp(fixture.name_copy, "srv:") == 0);
    CHECK_U32(fixture.observed_out_word_valid, 1u);
    /* The callback saw the caller's ORIGINAL word, so the store happens after. */
    CHECK_U32(fixture.observed_out_word, TEST_INITIAL_OUT_WORD);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_COMPLETE);
    CHECK_U32(outcome.has_result, 1u);
    CHECK_U32(outcome.result, TEST_TRANSPORT_OK);
    CHECK_U32(out_word, TEST_PROVIDED_OUT_WORD);
}

static void test_connect_negative_transport_still_stores(void)
{
    static const char port_name[] = "srv:";
    connect_fixture fixture;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    uint32_t out_word;

    (void)printf("== connect: negative transport Result does NOT suppress the store\n");
    connect_fixture_init(&fixture);
    fixture.transport_result = TEST_TRANSPORT_FAIL_TYPICAL;
    fixture.output_word = TEST_PROVIDED_OUT_WORD_2;

    (void)memset(&env, 0, sizeof env);
    env.userdata = &fixture;
    env.connect_port = connect_fixture_cb;

    out_word = TEST_INITIAL_OUT_WORD;
    outcome = mhxx_native_connect_port(&env, &out_word, port_name);
    CHECK_U32(fixture.calls, 1u);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_COMPLETE);
    CHECK_U32(outcome.has_result, 1u);
    CHECK_U32(outcome.result, TEST_TRANSPORT_FAIL_TYPICAL); /* 32-bit word, not an error code */
    CHECK_U32(out_word, TEST_PROVIDED_OUT_WORD_2); /* unconditional store happened */

    /* 0xFFFFFFFF is valid data in both directions. */
    connect_fixture_init(&fixture);
    fixture.transport_result = TEST_TRANSPORT_FAIL_FFFF;
    fixture.output_word = TEST_PROVIDED_HANDLE_FFFF;
    out_word = TEST_INITIAL_OUT_WORD;
    outcome = mhxx_native_connect_port(&env, &out_word, port_name);
    CHECK_U32(outcome.has_result, 1u);
    CHECK_U32(outcome.result, TEST_TRANSPORT_FAIL_FFFF);
    CHECK_U32(out_word, TEST_PROVIDED_HANDLE_FFFF);
}

static void test_connect_unsupported_leaves_out_word(void)
{
    static const char port_name[] = "srv:";
    connect_fixture fixture;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    uint32_t out_word;

    (void)printf("== connect: unsupported / incomplete binding -> has_result 0, no store\n");
    (void)memset(&env, 0, sizeof env);
    env.userdata = &fixture;

    connect_fixture_init(&fixture);
    fixture.status = MHXX_NATIVE_STATUS_UNSUPPORTED;
    fixture.output_word = TEST_PROVIDED_OUT_WORD;
    env.connect_port = connect_fixture_cb;
    out_word = TEST_INITIAL_OUT_WORD;
    outcome = mhxx_native_connect_port(&env, &out_word, port_name);
    CHECK_U32(fixture.calls, 1u);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_UNSUPPORTED);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(outcome.result, 0u); /* documented N/A, never consumable */
    CHECK_U32(out_word, TEST_INITIAL_OUT_WORD); /* untouched */

    connect_fixture_init(&fixture);
    fixture.status = MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    fixture.transport_result = TEST_TRANSPORT_FAIL_TYPICAL;
    fixture.output_word = TEST_PROVIDED_OUT_WORD;
    out_word = TEST_INITIAL_OUT_WORD;
    outcome = mhxx_native_connect_port(&env, &out_word, port_name);
    CHECK_U32(fixture.calls, 1u);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(out_word, TEST_INITIAL_OUT_WORD);
}

static void test_connect_missing_binding_and_preconditions(void)
{
    static const char port_name[] = "srv:";
    connect_fixture fixture;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    uint32_t out_word = TEST_INITIAL_OUT_WORD;

    (void)printf("== connect: missing binding and null preconditions\n");
    connect_fixture_init(&fixture);
    (void)memset(&env, 0, sizeof env);
    env.userdata = &fixture;
    env.connect_port = NULL;

    outcome = mhxx_native_connect_port(&env, &out_word, port_name);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_UNSUPPORTED);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(fixture.calls, 0u); /* no default success path exists */
    CHECK_U32(out_word, TEST_INITIAL_OUT_WORD);

    env.connect_port = connect_fixture_cb;
    outcome = mhxx_native_connect_port(NULL, &out_word, port_name);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_INVALID_PRECONDITION);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(fixture.calls, 0u);

    outcome = mhxx_native_connect_port(&env, NULL, port_name);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_INVALID_PRECONDITION);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(fixture.calls, 0u);

    outcome = mhxx_native_connect_port(&env, &out_word, NULL);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_INVALID_PRECONDITION);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(fixture.calls, 0u);
    CHECK_U32(out_word, TEST_INITIAL_OUT_WORD);
}

/* ------------------------------------------------------------------------- */
/* Client register: request words, session word, reply selection              */
/* ------------------------------------------------------------------------- */

static void test_register_commits_request_before_callback(void)
{
    ipc_fixture fixture;
    mhxx_native_tls tls;
    uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
    uint32_t session_slot = TEST_SESSION_ZERO;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    unsigned compared = 0u;

    (void)printf("== register: header/descriptor committed before the call; reply word1 returned\n");
    ipc_fixture_init(&fixture);
    fixture.transport_result = TEST_TRANSPORT_OK;
    fixture.reply_header = TEST_REPLY_HEADER;
    fixture.reply_word1 = TEST_SERVICE_RESULT_NEGATIVE; /* service Result bit 31 is data */

    tls_poison(&tls, snapshot);
    fixture.expected_pair = &tls.command_pair;

    (void)memset(&env, 0, sizeof env);
    env.tls = &tls;
    env.published_session = &session_slot;
    env.userdata = &fixture;
    env.send_sync = ipc_fixture_cb;

    outcome = mhxx_native_register_client(&env);

    CHECK_U32(fixture.calls, 1u);
    CHECK(fixture.last_userdata == &fixture);
    CHECK_U32(fixture.pair_pointer_matches, 1u); /* only the 8-byte pair is exposed */
    CHECK_U32(fixture.seen_header, MHXX_NATIVE_REQUEST_HEADER);   /* 0x00010002 first */
    CHECK_U32(fixture.seen_word1, MHXX_NATIVE_REQUEST_DESCRIPTOR); /* 32 decimal first */
    CHECK_U32(fixture.seen_session_word, TEST_SESSION_ZERO); /* 0 stays 0, not forced to 2 */
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_COMPLETE);
    CHECK_U32(outcome.has_result, 1u);
    CHECK_U32(outcome.result, TEST_SERVICE_RESULT_NEGATIVE); /* reply word1, not transport */
    CHECK_U32(tls.command_pair.header, TEST_REPLY_HEADER);
    CHECK_U32(tls.command_pair.word1, TEST_SERVICE_RESULT_NEGATIVE);
    CHECK_U32(tls.placeholder, MHXX_NATIVE_PLACEHOLDER_POISON);
    CHECK(tls_opaque_matches(&tls, snapshot, &compared));
    CHECK_U32(compared, MHXX_NATIVE_TLS_OPAQUE_BYTES);
}

static void test_register_session_word_passthrough(void)
{
    static const uint32_t session_words[] = {TEST_SESSION_ZERO, TEST_SESSION_A, TEST_SESSION_B};
    size_t i;

    (void)printf("== register: actual published session word passed through unchanged\n");
    for (i = 0u; i < (sizeof session_words / sizeof session_words[0]); i += 1u) {
        ipc_fixture fixture;
        mhxx_native_tls tls;
        uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
        uint32_t session_slot = session_words[i];
        mhxx_native_env env;
        mhxx_native_outcome outcome;

        ipc_fixture_init(&fixture);
        fixture.reply_word1 = TEST_SERVICE_RESULT_ONE;
        tls_poison(&tls, snapshot);
        fixture.expected_pair = &tls.command_pair;

        (void)memset(&env, 0, sizeof env);
        env.tls = &tls;
        env.published_session = &session_slot;
        env.userdata = &fixture;
        env.send_sync = ipc_fixture_cb;

        outcome = mhxx_native_register_client(&env);
        CHECK_U32(fixture.calls, 1u);
        CHECK_U32(fixture.seen_session_word, session_words[i]);
        CHECK_U32(outcome.result, TEST_SERVICE_RESULT_ONE);
    }
}

static void test_register_service_result_values(void)
{
    static const uint32_t expected[] = {TEST_SERVICE_RESULT_ZERO, TEST_SERVICE_RESULT_NONZERO,
                                        TEST_SERVICE_RESULT_ONE, TEST_SERVICE_RESULT_HIGH,
                                        TEST_SERVICE_RESULT_FFFF};
    size_t i;

    (void)printf("== register: service Result returned as data, independent of transport\n");
    for (i = 0u; i < (sizeof expected / sizeof expected[0]); i += 1u) {
        ipc_fixture fixture;
        mhxx_native_tls tls;
        uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
        uint32_t session_slot = TEST_SESSION_A;
        mhxx_native_env env;
        mhxx_native_outcome outcome;

        ipc_fixture_init(&fixture);
        fixture.transport_result = TEST_TRANSPORT_OK;
        fixture.reply_word1 = expected[i];
        tls_poison(&tls, snapshot);
        fixture.expected_pair = &tls.command_pair;

        (void)memset(&env, 0, sizeof env);
        env.tls = &tls;
        env.published_session = &session_slot;
        env.userdata = &fixture;
        env.send_sync = ipc_fixture_cb;

        outcome = mhxx_native_register_client(&env);
        CHECK_U32(outcome.has_result, 1u);
        CHECK_U32(outcome.result, expected[i]);
        CHECK_U32(tls.command_pair.word1, expected[i]);
    }
}

static void test_register_transport_failure_returns_transport(void)
{
    static const uint32_t failures[] = {TEST_TRANSPORT_FAIL_MIN, TEST_TRANSPORT_FAIL_FFFF,
                                        TEST_TRANSPORT_FAIL_TYPICAL};
    size_t i;

    (void)printf("== register: transport bit 31 set -> transport word, reply not consumed\n");
    for (i = 0u; i < (sizeof failures / sizeof failures[0]); i += 1u) {
        ipc_fixture fixture;
        mhxx_native_tls tls;
        uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
        uint32_t session_slot = TEST_SESSION_A;
        mhxx_native_env env;
        mhxx_native_outcome outcome;
        unsigned compared = 0u;

        ipc_fixture_init(&fixture);
        fixture.transport_result = failures[i];
        /* The binding still writes a distinguishable reply word that must NOT be
         * selected, and the wrapper must not rewrite it either. */
        fixture.write_reply = 1;
        fixture.reply_header = TEST_REPLY_HEADER;
        fixture.reply_word1 = TEST_REPLY_SENTINEL;
        tls_poison(&tls, snapshot);
        fixture.expected_pair = &tls.command_pair;

        (void)memset(&env, 0, sizeof env);
        env.tls = &tls;
        env.published_session = &session_slot;
        env.userdata = &fixture;
        env.send_sync = ipc_fixture_cb;

        outcome = mhxx_native_register_client(&env);
        CHECK_U32(fixture.calls, 1u);
        CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_COMPLETE);
        CHECK_U32(outcome.has_result, 1u);
        CHECK_U32(outcome.result, failures[i]);
        CHECK_U32(tls.command_pair.word1, TEST_REPLY_SENTINEL); /* wrapper did not overwrite */
        CHECK_U32(tls.command_pair.header, TEST_REPLY_HEADER);
        CHECK_U32(tls.placeholder, MHXX_NATIVE_PLACEHOLDER_POISON);
        CHECK(tls_opaque_matches(&tls, snapshot, &compared));
        CHECK_U32(compared, MHXX_NATIVE_TLS_OPAQUE_BYTES);
    }
}

static void test_register_unsupported_keeps_request_words(void)
{
    ipc_fixture fixture;
    mhxx_native_tls tls;
    uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
    uint32_t session_slot = TEST_SESSION_A;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    unsigned compared = 0u;

    (void)printf("== register: refusal keeps the committed request words, has_result 0\n");
    ipc_fixture_init(&fixture);
    fixture.status = MHXX_NATIVE_STATUS_UNSUPPORTED;
    fixture.write_reply = 0;
    tls_poison(&tls, snapshot);
    fixture.expected_pair = &tls.command_pair;

    (void)memset(&env, 0, sizeof env);
    env.tls = &tls;
    env.published_session = &session_slot;
    env.userdata = &fixture;
    env.send_sync = ipc_fixture_cb;

    outcome = mhxx_native_register_client(&env);
    CHECK_U32(fixture.calls, 1u);
    /* Order held even though the platform refused. */
    CHECK_U32(fixture.seen_header, MHXX_NATIVE_REQUEST_HEADER);
    CHECK_U32(fixture.seen_word1, MHXX_NATIVE_REQUEST_DESCRIPTOR);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_UNSUPPORTED);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(outcome.result, 0u); /* N/A, not a 3DS failure Result */
    CHECK_U32(tls.command_pair.header, MHXX_NATIVE_REQUEST_HEADER);
    CHECK_U32(tls.command_pair.word1, MHXX_NATIVE_REQUEST_DESCRIPTOR);
    CHECK_U32(tls.placeholder, MHXX_NATIVE_PLACEHOLDER_POISON);
    CHECK(tls_opaque_matches(&tls, snapshot, &compared));
    CHECK_U32(compared, MHXX_NATIVE_TLS_OPAQUE_BYTES);

    /* Missing binding: request words are still committed, no reply invented. */
    ipc_fixture_init(&fixture);
    fixture.expected_pair = &tls.command_pair;
    tls_poison(&tls, snapshot);
    env.send_sync = NULL;
    outcome = mhxx_native_register_client(&env);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_UNSUPPORTED);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(fixture.calls, 0u);
    CHECK_U32(tls.command_pair.header, MHXX_NATIVE_REQUEST_HEADER);
    CHECK_U32(tls.command_pair.word1, MHXX_NATIVE_REQUEST_DESCRIPTOR);
    CHECK_U32(tls.placeholder, MHXX_NATIVE_PLACEHOLDER_POISON);
    compared = 0u;
    CHECK(tls_opaque_matches(&tls, snapshot, &compared));
    CHECK_U32(compared, MHXX_NATIVE_TLS_OPAQUE_BYTES);
}

static void test_register_preconditions(void)
{
    ipc_fixture fixture;
    mhxx_native_tls tls;
    uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
    uint32_t session_slot = TEST_SESSION_A;
    mhxx_native_env env;
    mhxx_native_outcome outcome;

    (void)printf("== register: native preconditions refuse without side effects\n");
    ipc_fixture_init(&fixture);
    tls_poison(&tls, snapshot);
    fixture.expected_pair = &tls.command_pair;

    (void)memset(&env, 0, sizeof env);
    env.tls = &tls;
    env.published_session = &session_slot;
    env.userdata = &fixture;
    env.send_sync = ipc_fixture_cb;

    outcome = mhxx_native_register_client(NULL);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_INVALID_PRECONDITION);
    CHECK_U32(outcome.has_result, 0u);

    env.tls = NULL;
    outcome = mhxx_native_register_client(&env);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_INVALID_PRECONDITION);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(fixture.calls, 0u);

    env.tls = &tls;
    env.published_session = NULL;
    outcome = mhxx_native_register_client(&env);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_INVALID_PRECONDITION);
    CHECK_U32(outcome.has_result, 0u);
    CHECK_U32(fixture.calls, 0u);
    /* Nothing was committed on a refused precondition. */
    CHECK_U32(tls.command_pair.header, 0xC7C7C7C7u);
    CHECK_U32(tls.command_pair.word1, 0xC7C7C7C7u);
}

static void test_two_env_isolation(void)
{
    ipc_fixture fixture_a;
    ipc_fixture fixture_b;
    mhxx_native_tls tls_a;
    mhxx_native_tls tls_b;
    uint8_t snapshot_a[MHXX_NATIVE_TLS_BYTES];
    uint8_t snapshot_b[MHXX_NATIVE_TLS_BYTES];
    uint32_t slot_a = TEST_SESSION_A;
    uint32_t slot_b = TEST_SESSION_B;
    mhxx_native_env env_a;
    mhxx_native_env env_b;
    mhxx_native_outcome outcome_a;
    mhxx_native_outcome outcome_b;
    unsigned compared_a = 0u;

    (void)printf("== isolation: two environments keep their own TLS, session and bindings\n");
    ipc_fixture_init(&fixture_a);
    fixture_a.reply_header = TEST_REPLY_HEADER;
    fixture_a.reply_word1 = 0x11111111u;
    ipc_fixture_init(&fixture_b);
    fixture_b.reply_header = TEST_REPLY_HEADER;
    fixture_b.reply_word1 = 0x22222222u;

    tls_poison(&tls_a, snapshot_a);
    tls_poison(&tls_b, snapshot_b);
    fixture_a.expected_pair = &tls_a.command_pair;
    fixture_b.expected_pair = &tls_b.command_pair;

    (void)memset(&env_a, 0, sizeof env_a);
    env_a.tls = &tls_a;
    env_a.published_session = &slot_a;
    env_a.userdata = &fixture_a;
    env_a.send_sync = ipc_fixture_cb;

    (void)memset(&env_b, 0, sizeof env_b);
    env_b.tls = &tls_b;
    env_b.published_session = &slot_b;
    env_b.userdata = &fixture_b;
    env_b.send_sync = ipc_fixture_cb;

    outcome_a = mhxx_native_register_client(&env_a);
    outcome_b = mhxx_native_register_client(&env_b);

    CHECK_U32(fixture_a.calls, 1u);
    CHECK_U32(fixture_b.calls, 1u);
    CHECK_U32(fixture_a.seen_session_word, TEST_SESSION_A);
    CHECK_U32(fixture_b.seen_session_word, TEST_SESSION_B);
    CHECK_U32(fixture_a.pair_pointer_matches, 1u);
    CHECK_U32(fixture_b.pair_pointer_matches, 1u);
    CHECK_U32(outcome_a.result, 0x11111111u);
    CHECK_U32(outcome_b.result, 0x22222222u);
    CHECK_U32(tls_a.command_pair.word1, 0x11111111u);
    CHECK_U32(tls_b.command_pair.word1, 0x22222222u);
    /* B's call must not have disturbed A's opaque bytes. */
    CHECK(tls_opaque_matches(&tls_a, snapshot_a, &compared_a));
    CHECK_U32(compared_a, MHXX_NATIVE_TLS_OPAQUE_BYTES);
    compared_a = 0u;
    CHECK(tls_opaque_matches(&tls_b, snapshot_b, &compared_a));
    CHECK_U32(compared_a, MHXX_NATIVE_TLS_OPAQUE_BYTES);
}

static void test_tls_canary_bounds(void)
{
    tls_canary_region region;
    ipc_fixture fixture;
    uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
    uint32_t session_slot = TEST_SESSION_A;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    unsigned compared = 0u;

    (void)printf("== layout: guard words around the real 512-byte region\n");
    (void)memset(&region, 0, sizeof region);
    region.head = TEST_CANARY_HEAD;
    region.tail = TEST_CANARY_TAIL;
    tls_poison(&region.tls, snapshot);

    ipc_fixture_init(&fixture);
    fixture.reply_word1 = TEST_SERVICE_RESULT_ONE;
    fixture.expected_pair = &region.tls.command_pair;

    (void)memset(&env, 0, sizeof env);
    env.tls = &region.tls;
    env.published_session = &session_slot;
    env.userdata = &fixture;
    env.send_sync = ipc_fixture_cb;

    outcome = mhxx_native_register_client(&env);
    CHECK_U32(outcome.result, TEST_SERVICE_RESULT_ONE);
    CHECK_U32(region.head, TEST_CANARY_HEAD);
    CHECK_U32(region.tail, TEST_CANARY_TAIL);
    CHECK_U32((uint32_t)offsetof(tls_canary_region, tls), 4u);
    CHECK(tls_opaque_matches(&region.tls, snapshot, &compared));
    CHECK_U32(compared, MHXX_NATIVE_TLS_OPAQUE_BYTES);
}

/* ------------------------------------------------------------------------- */
/* Zero-initialised binding replies (0 must not read as completion)           */
/* ------------------------------------------------------------------------- */

static void test_connect_zero_reply_is_incomplete(void)
{
    static const char port_name[] = "srv:";
    connect_fixture fixture;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    uint32_t out_word = TEST_INITIAL_OUT_WORD;

    (void)printf("== connect: an all-zero callback reply is CALLBACK_INCOMPLETE\n");
    connect_fixture_init(&fixture);
    /* Configured as a complete reply, yet the callback hands back {0}: exactly
     * what a real binding that set no field would return. */
    fixture.status = MHXX_NATIVE_STATUS_COMPLETE;
    fixture.transport_result = TEST_TRANSPORT_OK;
    fixture.output_word = TEST_PROVIDED_OUT_WORD;
    fixture.return_zero_reply = 1;
    fixture.watch_out = &out_word;

    (void)memset(&env, 0, sizeof env);
    env.userdata = &fixture;
    env.connect_port = connect_fixture_cb; /* the actual callback runs         */

    outcome = mhxx_native_connect_port(&env, &out_word, port_name);

    CHECK_U32(fixture.calls, 1u); /* ran: not a missing-binding refusal        */
    CHECK(fixture.last_name == port_name);
    CHECK_U32(fixture.observed_out_word, TEST_INITIAL_OUT_WORD);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE);
    CHECK_U32(outcome.has_result, 0u);
    /* The reply's zero transport/output words are never read or published. */
    CHECK_U32(outcome.result, 0u);
    CHECK_U32(out_word, TEST_INITIAL_OUT_WORD); /* the guarded store did not run */
}

static void test_register_zero_reply_is_incomplete(void)
{
    tls_canary_region region;
    ipc_fixture fixture;
    uint8_t snapshot[MHXX_NATIVE_TLS_BYTES];
    uint32_t session_slot = TEST_SESSION_A;
    mhxx_native_env env;
    mhxx_native_outcome outcome;
    unsigned compared = 0u;

    (void)printf("== register: an all-zero callback reply is CALLBACK_INCOMPLETE\n");
    (void)memset(&region, 0, sizeof region);
    region.head = TEST_CANARY_HEAD;
    region.tail = TEST_CANARY_TAIL;
    tls_poison(&region.tls, snapshot);

    ipc_fixture_init(&fixture);
    /* The binding runs, sees the committed request words and the actual session
     * word, and returns an all-zero reply without writing a service reply. */
    fixture.status = MHXX_NATIVE_STATUS_COMPLETE;
    fixture.transport_result = TEST_TRANSPORT_OK;
    fixture.write_reply = 0;
    fixture.return_zero_reply = 1;
    fixture.expected_pair = &region.tls.command_pair;

    (void)memset(&env, 0, sizeof env);
    env.tls = &region.tls;
    env.published_session = &session_slot;
    env.userdata = &fixture;
    env.send_sync = ipc_fixture_cb; /* the actual callback runs               */

    outcome = mhxx_native_register_client(&env);

    CHECK_U32(fixture.calls, 1u); /* ran: not a missing-binding refusal        */
    CHECK_U32(fixture.pair_pointer_matches, 1u);
    CHECK_U32(fixture.seen_session_word, TEST_SESSION_A); /* actual word       */
    /* Header 0x00010002 and descriptor word 0x20 were stored before the call. */
    CHECK_U32(fixture.seen_header, MHXX_NATIVE_REQUEST_HEADER);
    CHECK_U32(fixture.seen_word1, MHXX_NATIVE_REQUEST_DESCRIPTOR);
    CHECK_U32((uint32_t)outcome.status, (uint32_t)MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE);
    CHECK_U32(outcome.has_result, 0u);
    /* status 0 incomplete: the zero transport word is never published. */
    CHECK_U32(outcome.result, 0u);
    /* No reply was manufactured: the pair still holds the request words. */
    CHECK_U32(region.tls.command_pair.header, MHXX_NATIVE_REQUEST_HEADER);
    CHECK_U32(region.tls.command_pair.word1, MHXX_NATIVE_REQUEST_DESCRIPTOR);
    CHECK_U32(region.tls.placeholder, MHXX_NATIVE_PLACEHOLDER_POISON);
    CHECK(tls_opaque_matches(&region.tls, snapshot, &compared));
    CHECK_U32(compared, MHXX_NATIVE_TLS_OPAQUE_BYTES);
    CHECK_U32(region.head, TEST_CANARY_HEAD);
    CHECK_U32(region.tail, TEST_CANARY_TAIL);
}

int main(void)
{
    test_layout_contract();
    test_connect_success_stores_after_callback();
    test_connect_negative_transport_still_stores();
    test_connect_unsupported_leaves_out_word();
    test_connect_missing_binding_and_preconditions();
    test_connect_zero_reply_is_incomplete();
    test_register_commits_request_before_callback();
    test_register_session_word_passthrough();
    test_register_service_result_values();
    test_register_transport_failure_returns_transport();
    test_register_unsupported_keeps_request_words();
    test_register_zero_reply_is_incomplete();
    test_register_preconditions();
    test_two_env_isolation();
    test_tls_canary_bounds();

    (void)printf("%u checks, %u failure(s)\n", g_checks, g_failures);
    if (g_failures != 0u) {
        (void)printf("RESULT: FAIL\n");
        return 1;
    }
    (void)printf("RESULT: PASS\n");
    return 0;
}
