#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conntrack.h"

#define IP4(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define H1_IP IP4(192, 168, 10, 11)
#define SRV_IP IP4(203, 0, 113, 10)
#define PUB_IP IP4(203, 0, 113, 1)

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "  %s:%d: check failed: %s\n", __FILE__,       \
                    __LINE__, #cond);                                       \
            return 1;                                                       \
        }                                                                   \
    } while (0)

static void reset_ct(void)
{
    setenv("NAT_UDP_TIMEOUT_SEC", "5", 1);
    setenv("NAT_TCP_SYN_TIMEOUT_SEC", "3", 1);
    setenv("NAT_TCP_EST_TIMEOUT_SEC", "30", 1);
    setenv("NAT_TCP_FIN_TIMEOUT_SEC", "3", 1);
    setenv("NAT_TCP_CLOSED_TIMEOUT_SEC", "3", 1);
    setenv("NAT_TCP_RST_TIMEOUT_SEC", "2", 1);
    ct_init();
}

static struct conntrack_entry *new_entry(uint8_t proto, enum ct_state state,
                                         uint16_t local_port,
                                         uint16_t public_port)
{
    struct conntrack_entry *e = ct_alloc();
    struct flow_tuple translated;

    if (e == NULL)
        return NULL;

    memset(&e->original, 0, sizeof(e->original));
    e->original.proto = proto;
    e->original.src_ip = H1_IP;
    e->original.dst_ip = SRV_IP;
    e->original.src_port = local_port;
    e->original.dst_port = (proto == IPPROTO_TCP) ? 8080 : 9070;

    translated = e->original;
    translated.src_ip = PUB_IP;
    translated.src_port = public_port;

    e->reply = translated;
    e->reply.src_ip = translated.dst_ip;
    e->reply.src_port = translated.dst_port;
    e->reply.dst_ip = translated.src_ip;
    e->reply.dst_port = translated.src_port;

    e->nat.public_ip = PUB_IP;
    e->nat.public_port = public_port;
    e->state = state;
    e->original_fin_seen = false;
    e->reply_fin_seen = false;
    e->last_seen_ms = 0;
    e->expires_at_ms = 0;
    return e;
}

/*
 * Sweep every other port and multiple host addresses so a lookup that only
 * compares a subset of the reply tuple is caught even if it still hashes the
 * full tuple (colliding keys reach the same bucket).
 */
static int test_reply_lookup_full_tuple_filter(const struct flow_tuple *key)
{
    struct flow_tuple miss;
    uint32_t i;

    for (i = 1; i <= 65535; i++) {
        if ((uint16_t)i != key->src_port) {
            miss = *key;
            miss.src_port = (uint16_t)i;
            CHECK(ct_lookup_reply(&miss) == NULL);
        }
        if ((uint16_t)i != key->dst_port) {
            miss = *key;
            miss.dst_port = (uint16_t)i;
            CHECK(ct_lookup_reply(&miss) == NULL);
        }
    }
    for (i = 0; i < 256; i++) {
        uint32_t candidate = (key->src_ip & 0xffffff00u) | i;

        if (candidate != key->src_ip) {
            miss = *key;
            miss.src_ip = candidate;
            CHECK(ct_lookup_reply(&miss) == NULL);
        }
        candidate = (key->dst_ip & 0xffffff00u) | i;
        if (candidate != key->dst_ip) {
            miss = *key;
            miss.dst_ip = candidate;
            CHECK(ct_lookup_reply(&miss) == NULL);
        }
    }
    miss = *key;
    miss.proto = (key->proto == IPPROTO_TCP) ? IPPROTO_UDP : IPPROTO_TCP;
    CHECK(ct_lookup_reply(&miss) == NULL);
    return 0;
}

static int test_lookup_insert_remove_both_indexes(void)
{
    struct conntrack_entry *e;
    struct flow_tuple orig_key;
    struct flow_tuple reply_key;
    struct flow_tuple miss;
    struct conntrack_entry snap[4];

    reset_ct();
    e = new_entry(IPPROTO_TCP, CT_STATE_NEW, 42000, 42000);
    CHECK(e != NULL);
    orig_key = e->original;
    reply_key = e->reply;

    ct_insert(e);
    CHECK(ct_lookup_original(&orig_key) == e);
    CHECK(ct_lookup_reply(&reply_key) == e);

    miss = orig_key;
    miss.src_port = (uint16_t)(miss.src_port + 1);
    CHECK(ct_lookup_original(&miss) == NULL);
    CHECK(test_reply_lookup_full_tuple_filter(&reply_key) == 0);

    ct_remove(e);
    CHECK(ct_lookup_original(&orig_key) == NULL);
    CHECK(ct_lookup_reply(&reply_key) == NULL);
    CHECK(ct_snapshot(snap, 4) == 0);
    return 0;
}

static int test_udp_touch_timeout(void)
{
    struct conntrack_entry *e;

    reset_ct();
    e = new_entry(IPPROTO_UDP, CT_STATE_UDP, 41000, 41000);
    CHECK(e != NULL);
    ct_insert(e);

    ct_update(e, CT_DIRECTION_ORIGINAL, 0, 1000);
    CHECK(e->state == CT_STATE_UDP);
    CHECK(e->last_seen_ms == 1000);
    CHECK(e->expires_at_ms == 6000);

    ct_update(e, CT_DIRECTION_REPLY, 0, 3000);
    CHECK(e->state == CT_STATE_UDP);
    CHECK(e->last_seen_ms == 3000);
    CHECK(e->expires_at_ms == 8000);
    return 0;
}

static int test_tcp_state_machine(void)
{
    struct conntrack_entry *e;
    struct flow_tuple orig_key;
    struct flow_tuple reply_key;

    reset_ct();
    e = new_entry(IPPROTO_TCP, CT_STATE_NEW, 42000, 42000);
    CHECK(e != NULL);
    orig_key = e->original;
    reply_key = e->reply;
    ct_insert(e);

    /* Reply SYN-ACK completes the handshake. */
    CHECK(ct_update(e, CT_DIRECTION_REPLY, CT_TCP_SYN | CT_TCP_ACK, 2000));
    CHECK(e->state == CT_STATE_ESTABLISHED);
    CHECK(e->last_seen_ms == 2000);
    CHECK(e->expires_at_ms == 2000 + 30000);

    /* One direction FIN moves to FIN_SEEN and keeps the entry. */
    CHECK(ct_update(e, CT_DIRECTION_ORIGINAL, CT_TCP_FIN | CT_TCP_ACK, 3000));
    CHECK(e->state == CT_STATE_FIN_SEEN);
    CHECK(e->original_fin_seen);
    CHECK(!e->reply_fin_seen);
    CHECK(e->last_seen_ms == 3000);
    CHECK(e->expires_at_ms == 3000 + 3000);
    CHECK(ct_lookup_original(&orig_key) == e);
    CHECK(ct_lookup_reply(&reply_key) == e);

    /* The second FIN closes the connection. */
    CHECK(ct_update(e, CT_DIRECTION_REPLY, CT_TCP_FIN | CT_TCP_ACK, 4000));
    CHECK(e->state == CT_STATE_CLOSED);
    CHECK(e->original_fin_seen);
    CHECK(e->reply_fin_seen);
    CHECK(e->last_seen_ms == 4000);
    CHECK(e->expires_at_ms == 4000 + 3000);
    CHECK(ct_lookup_original(&orig_key) == e);
    CHECK(ct_lookup_reply(&reply_key) == e);
    return 0;
}

static int test_syn_retransmit_keeps_entry(void)
{
    struct conntrack_entry *e;
    struct flow_tuple orig_key;
    struct conntrack_entry snap[4];

    reset_ct();
    e = new_entry(IPPROTO_TCP, CT_STATE_NEW, 42000, 42000);
    CHECK(e != NULL);
    orig_key = e->original;
    ct_insert(e);

    /* Initial SYN refreshes timers and stays CT_STATE_NEW. */
    CHECK(!ct_update(e, CT_DIRECTION_ORIGINAL, CT_TCP_SYN, 1000));
    CHECK(e->state == CT_STATE_NEW);
    CHECK(e->last_seen_ms == 1000);
    CHECK(e->expires_at_ms == 1000 + 3000);

    /* A retransmitted SYN must find the same entry instead of making a new one. */
    CHECK(ct_lookup_original(&orig_key) == e);
    CHECK(!ct_update(e, CT_DIRECTION_ORIGINAL, CT_TCP_SYN, 2000));
    CHECK(e->state == CT_STATE_NEW);
    CHECK(e->last_seen_ms == 2000);
    CHECK(e->expires_at_ms == 2000 + 3000);
    CHECK(ct_snapshot(snap, 4) == 1);
    return 0;
}

static int test_tcp_rst(void)
{
    struct conntrack_entry *e;
    struct flow_tuple orig_key;

    reset_ct();
    e = new_entry(IPPROTO_TCP, CT_STATE_NEW, 42001, 42001);
    CHECK(e != NULL);
    orig_key = e->original;
    ct_insert(e);

    CHECK(ct_update(e, CT_DIRECTION_REPLY, CT_TCP_SYN | CT_TCP_ACK, 1000));
    CHECK(ct_update(e, CT_DIRECTION_ORIGINAL, CT_TCP_RST, 5000));
    CHECK(e->state == CT_STATE_RESET);
    CHECK(e->last_seen_ms == 5000);
    CHECK(e->expires_at_ms == 5000 + 2000);
    CHECK(ct_timeout_ms(e) == 2000);
    CHECK(ct_lookup_original(&orig_key) == e);
    return 0;
}

static int test_expire_removes_both_indexes(void)
{
    struct conntrack_entry *e;
    struct flow_tuple orig_key;
    struct flow_tuple reply_key;
    struct conntrack_entry snap[4];

    reset_ct();
    e = new_entry(IPPROTO_UDP, CT_STATE_UDP, 41000, 41000);
    CHECK(e != NULL);
    orig_key = e->original;
    reply_key = e->reply;
    ct_insert(e);
    ct_update(e, CT_DIRECTION_ORIGINAL, 0, 1000);
    CHECK(e->expires_at_ms == 6000);

    ct_expire(5999);
    CHECK(ct_snapshot(snap, 4) == 1);
    CHECK(ct_lookup_original(&orig_key) == e);
    CHECK(ct_lookup_reply(&reply_key) == e);

    ct_expire(6000);
    CHECK(ct_snapshot(snap, 4) == 0);
    CHECK(ct_lookup_original(&orig_key) == NULL);
    CHECK(ct_lookup_reply(&reply_key) == NULL);
    return 0;
}

static int test_timeout_table(void)
{
    struct conntrack_entry e;

    reset_ct();
    memset(&e, 0, sizeof(e));
    e.original.proto = IPPROTO_TCP;

    e.state = CT_STATE_NEW;
    CHECK(ct_timeout_ms(&e) == 3000);
    e.state = CT_STATE_ESTABLISHED;
    CHECK(ct_timeout_ms(&e) == 30000);
    e.state = CT_STATE_FIN_SEEN;
    CHECK(ct_timeout_ms(&e) == 3000);
    e.state = CT_STATE_CLOSED;
    CHECK(ct_timeout_ms(&e) == 3000);
    e.state = CT_STATE_RESET;
    CHECK(ct_timeout_ms(&e) == 2000);

    e.original.proto = IPPROTO_UDP;
    e.state = CT_STATE_UDP;
    CHECK(ct_timeout_ms(&e) == 5000);
    return 0;
}

typedef int (*test_fn)(void);

static int run_test(const char *name, test_fn fn)
{
    int rc = fn();

    if (rc == 0) {
        printf("ok - %s\n", name);
    } else {
        fprintf(stderr, "not ok - %s\n", name);
    }
    return rc;
}

int main(void)
{
    int failed = 0;

    failed += run_test("test_lookup_insert_remove_both_indexes",
                       test_lookup_insert_remove_both_indexes);
    failed += run_test("test_udp_touch_timeout",
                       test_udp_touch_timeout);
    failed += run_test("test_tcp_state_machine",
                       test_tcp_state_machine);
    failed += run_test("test_syn_retransmit_keeps_entry",
                       test_syn_retransmit_keeps_entry);
    failed += run_test("test_tcp_rst",
                       test_tcp_rst);
    failed += run_test("test_expire_removes_both_indexes",
                       test_expire_removes_both_indexes);
    failed += run_test("test_timeout_table",
                       test_timeout_table);

    if (failed != 0) {
        fprintf(stderr, "%d test(s) failed\n", failed);
        return 1;
    }
    printf("conntrack test ok\n");
    return 0;
}
