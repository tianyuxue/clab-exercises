#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conntrack.h"
#include "trace.h"

/*
 * Trace events in this reference solution are only for animation/debugging.
 * Students do NOT need to emit them in their answer, and exercise grading
 * does not check trace output.
 */

#define CT_DEFAULT_UDP_SEC 120u
#define CT_DEFAULT_SYN_SEC 30u
#define CT_DEFAULT_EST_SEC 300u
#define CT_DEFAULT_FIN_SEC 30u
#define CT_DEFAULT_CLOSED_SEC 10u
#define CT_DEFAULT_RST_SEC 5u

/* Fixed entry pool; nat.c uses ct_entries to derive stable entry_id values. */
struct conntrack_entry ct_entries[CT_MAX_ENTRIES];

static int orig_buckets[CT_HASH_BUCKETS];
static int reply_buckets[CT_HASH_BUCKETS];

static uint32_t cfg_udp_sec;
static uint32_t cfg_syn_sec;
static uint32_t cfg_est_sec;
static uint32_t cfg_fin_sec;
static uint32_t cfg_closed_sec;
static uint32_t cfg_rst_sec;

static bool parse_env_u32(const char *name, unsigned long min,
                          unsigned long max, unsigned long *out)
{
    const char *s = getenv(name);
    char *end = NULL;
    unsigned long v;

    if (s == NULL || *s == '\0')
        return false;
    if (s[0] < '0' || s[0] > '9')
        return false;
    errno = 0;
    v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0')
        return false;
    if (v < min || v > max)
        return false;
    *out = v;
    return true;
}

static bool tuple_equal(const struct flow_tuple *a,
                        const struct flow_tuple *b)
{
    return a->proto == b->proto &&
           a->src_ip == b->src_ip && a->dst_ip == b->dst_ip &&
           a->src_port == b->src_port && a->dst_port == b->dst_port;
}

static unsigned int tuple_bucket(const struct flow_tuple *t)
{
    uint8_t bytes[13];
    uint32_t h = 2166136261u;
    size_t i;

    bytes[0] = t->proto;
    bytes[1] = (uint8_t)(t->src_ip >> 24);
    bytes[2] = (uint8_t)(t->src_ip >> 16);
    bytes[3] = (uint8_t)(t->src_ip >> 8);
    bytes[4] = (uint8_t)t->src_ip;
    bytes[5] = (uint8_t)(t->dst_ip >> 24);
    bytes[6] = (uint8_t)(t->dst_ip >> 16);
    bytes[7] = (uint8_t)(t->dst_ip >> 8);
    bytes[8] = (uint8_t)t->dst_ip;
    bytes[9] = (uint8_t)(t->src_port >> 8);
    bytes[10] = (uint8_t)t->src_port;
    bytes[11] = (uint8_t)(t->dst_port >> 8);
    bytes[12] = (uint8_t)t->dst_port;

    for (i = 0; i < sizeof(bytes); i++) {
        h ^= bytes[i];
        h *= 16777619u;
    }
    return (unsigned int)(h % CT_HASH_BUCKETS);
}

static void fmt_ip(uint32_t ip, char *buf, size_t cap)
{
    snprintf(buf, cap, "%u.%u.%u.%u",
             (unsigned)((ip >> 24) & 0xff),
             (unsigned)((ip >> 16) & 0xff),
             (unsigned)((ip >> 8) & 0xff),
             (unsigned)(ip & 0xff));
}

static void fmt_tuple(const struct flow_tuple *t, char *buf, size_t cap)
{
    char proto[8];
    char src[16];
    char dst[16];

    if (t->proto == IPPROTO_UDP)
        snprintf(proto, sizeof(proto), "udp");
    else if (t->proto == IPPROTO_TCP)
        snprintf(proto, sizeof(proto), "tcp");
    else
        snprintf(proto, sizeof(proto), "%u", (unsigned)t->proto);
    fmt_ip(t->src_ip, src, sizeof(src));
    fmt_ip(t->dst_ip, dst, sizeof(dst));
    snprintf(buf, cap, "%s:%s:%u->%s:%u", proto, src,
             (unsigned)t->src_port, dst, (unsigned)t->dst_port);
}

/* @view ct_init */
void ct_init(void)
{
    const unsigned long max_sec = 0xffffffffUL / 1000UL;
    unsigned long v;
    int i;

    cfg_udp_sec = CT_DEFAULT_UDP_SEC;
    cfg_syn_sec = CT_DEFAULT_SYN_SEC;
    cfg_est_sec = CT_DEFAULT_EST_SEC;
    cfg_fin_sec = CT_DEFAULT_FIN_SEC;
    cfg_closed_sec = CT_DEFAULT_CLOSED_SEC;
    cfg_rst_sec = CT_DEFAULT_RST_SEC;

    if (parse_env_u32("NAT_UDP_TIMEOUT_SEC", 1, max_sec, &v))
        cfg_udp_sec = (uint32_t)v;
    if (parse_env_u32("NAT_TCP_SYN_TIMEOUT_SEC", 1, max_sec, &v))
        cfg_syn_sec = (uint32_t)v;
    if (parse_env_u32("NAT_TCP_EST_TIMEOUT_SEC", 1, max_sec, &v))
        cfg_est_sec = (uint32_t)v;
    if (parse_env_u32("NAT_TCP_FIN_TIMEOUT_SEC", 1, max_sec, &v))
        cfg_fin_sec = (uint32_t)v;
    if (parse_env_u32("NAT_TCP_CLOSED_TIMEOUT_SEC", 1, max_sec, &v))
        cfg_closed_sec = (uint32_t)v;
    if (parse_env_u32("NAT_TCP_RST_TIMEOUT_SEC", 1, max_sec, &v))
        cfg_rst_sec = (uint32_t)v;

    memset(ct_entries, 0, sizeof(ct_entries));
    for (i = 0; i < CT_MAX_ENTRIES; i++) {
        ct_entries[i].next_orig = -1;
        ct_entries[i].next_reply = -1;
    }
    for (i = 0; i < CT_HASH_BUCKETS; i++) {
        orig_buckets[i] = -1;
        reply_buckets[i] = -1;
    }
}
/* @endview */

/* @view ct_lookup_original */
struct conntrack_entry *ct_lookup_original(const struct flow_tuple *key)
{
    int idx;

    if (key == NULL)
        return NULL;
    idx = orig_buckets[tuple_bucket(key)];
    while (idx != -1) {
        struct conntrack_entry *e = &ct_entries[idx];

        if (e->used && tuple_equal(&e->original, key))
            return e;
        idx = e->next_orig;
    }
    return NULL;
}
/* @endview */

/* @view ct_lookup_reply */
struct conntrack_entry *ct_lookup_reply(const struct flow_tuple *key)
{
    int idx;

    if (key == NULL)
        return NULL;
    idx = reply_buckets[tuple_bucket(key)];
    while (idx != -1) {
        struct conntrack_entry *e = &ct_entries[idx];

        if (e->used && tuple_equal(&e->reply, key))
            return e;
        idx = e->next_reply;
    }
    return NULL;
}
/* @endview */

struct conntrack_entry *ct_alloc(void)
{
    int i;

    for (i = 0; i < CT_MAX_ENTRIES; i++) {
        if (!ct_entries[i].used) {
            struct conntrack_entry *e = &ct_entries[i];

            memset(e, 0, sizeof(*e));
            e->used = 1;
            e->next_orig = -1;
            e->next_reply = -1;
            return e;
        }
    }
    return NULL;
}

/* @view ct_insert */
void ct_insert(struct conntrack_entry *e)
{
    int idx;
    int bucket;

    if (e == NULL)
        return;
    idx = (int)(e - ct_entries);
    if (idx < 0 || idx >= CT_MAX_ENTRIES)
        return;

    e->used = 1;
    bucket = (int)tuple_bucket(&e->original);
    e->next_orig = orig_buckets[bucket];
    orig_buckets[bucket] = idx;

    bucket = (int)tuple_bucket(&e->reply);
    e->next_reply = reply_buckets[bucket];
    reply_buckets[bucket] = idx;
}
/* @endview */

static void unlink_entry(int *buckets, int bucket, int idx, bool forward)
{
    int *link = &buckets[bucket];

    while (*link != -1) {
        if (*link == idx) {
            *link = forward ? ct_entries[idx].next_orig
                            : ct_entries[idx].next_reply;
            return;
        }
        link = forward ? &ct_entries[*link].next_orig
                       : &ct_entries[*link].next_reply;
    }
}

/* @view ct_remove */
void ct_remove(struct conntrack_entry *e)
{
    int idx;

    if (e == NULL)
        return;
    idx = (int)(e - ct_entries);
    if (idx < 0 || idx >= CT_MAX_ENTRIES)
        return;

    unlink_entry(orig_buckets, (int)tuple_bucket(&e->original), idx, true);
    unlink_entry(reply_buckets, (int)tuple_bucket(&e->reply), idx, false);
    e->used = 0;
    e->next_orig = -1;
    e->next_reply = -1;
}
/* @endview */

/* @view ct_update */
bool ct_update(struct conntrack_entry *e, enum ct_dir dir, uint8_t tcp_flags,
               uint64_t now_ms)
{
    enum ct_state old_state;
    bool old_orig_fin;
    bool old_reply_fin;
    bool changed;

    if (e == NULL || !e->used)
        return false;

    old_state = e->state;
    old_orig_fin = e->original_fin_seen;
    old_reply_fin = e->reply_fin_seen;

    if (e->original.proto == IPPROTO_TCP && e->state != CT_UDP &&
        e->state != CT_RESET) {
        if (tcp_flags & CT_TCP_RST) {
            e->state = CT_RESET;
        } else if (tcp_flags & CT_TCP_FIN) {
            if (dir == CT_DIR_ORIGINAL)
                e->original_fin_seen = true;
            else
                e->reply_fin_seen = true;
            if (e->original_fin_seen && e->reply_fin_seen)
                e->state = CT_CLOSED;
            else
                e->state = CT_FIN_SEEN;
        } else if (dir == CT_DIR_REPLY && e->state == CT_NEW &&
                   (tcp_flags & CT_TCP_SYN) &&
                   (tcp_flags & CT_TCP_ACK)) {
            e->state = CT_ESTABLISHED;
        }
    }

    changed = old_state != e->state ||
              old_orig_fin != e->original_fin_seen ||
              old_reply_fin != e->reply_fin_seen;
    e->last_seen_ms = now_ms;
    e->expires_at_ms = now_ms + (uint64_t)ct_timeout_ms(e);
    return changed;
}
/* @endview */

uint32_t ct_timeout_ms(const struct conntrack_entry *e)
{
    if (e == NULL)
        return 0;
    if (e->original.proto == IPPROTO_UDP || e->state == CT_UDP)
        return cfg_udp_sec * 1000u;

    switch (e->state) {
    case CT_NEW:
        return cfg_syn_sec * 1000u;
    case CT_ESTABLISHED:
        return cfg_est_sec * 1000u;
    case CT_FIN_SEEN:
        return cfg_fin_sec * 1000u;
    case CT_CLOSED:
        return cfg_closed_sec * 1000u;
    case CT_RESET:
        return cfg_rst_sec * 1000u;
    case CT_UDP:
        return cfg_udp_sec * 1000u;
    }
    return cfg_udp_sec * 1000u;
}

/* @view ct_expire */
void ct_expire(uint64_t now_ms)
{
    int i;

    for (i = 0; i < CT_MAX_ENTRIES; i++) {
        struct conntrack_entry *e = &ct_entries[i];
        char tuple[96];

        if (!e->used || e->expires_at_ms > now_ms)
            continue;

        /* Trace (animation/debug only; not required in the answer). */
        fmt_tuple(&e->original, tuple, sizeof(tuple));
        trace_event("ct_expire", "ct-expire");
        trace_field_int("entry_id", (long long)i + 1);
        trace_field_int("proto", (long long)e->original.proto);
        trace_field_str("tuple", tuple);
        trace_field_str("reason", "timeout");
        trace_commit();

        ct_remove(e);

        /* Trace (animation/debug only; not required in the answer). */
        trace_event("ct_destroy", "ct-destroy");
        trace_field_int("entry_id", (long long)i + 1);
        trace_field_str("reason", "timeout");
        trace_commit();
    }
}
/* @endview */

int ct_snapshot(struct conntrack_entry *out, int max)
{
    int n = 0;
    int i;

    if (out == NULL || max <= 0)
        return 0;
    for (i = 0; i < CT_MAX_ENTRIES && n < max; i++) {
        if (ct_entries[i].used)
            out[n++] = ct_entries[i];
    }
    return n;
}
