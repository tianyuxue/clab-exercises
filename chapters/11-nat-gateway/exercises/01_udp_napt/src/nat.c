// I AM NOT DONE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>

#include "l3.h"
#include "nat.h"

#define ETH_HLEN 14
#define UDP_HLEN 8
#define NAT_DEFAULT_TIMEOUT_SEC 120u
#define NAT_DEFAULT_PORT_MIN 41000u
#define NAT_DEFAULT_PORT_MAX 41999u
#define NAT_MIN_PORT 1024u
#define NAT_FNV_OFFSET 2166136261u
#define NAT_FNV_PRIME 16777619u

static struct nat_entry nat_entries[NAT_MAX_ENTRIES];
static int orig_buckets[NAT_HASH_BUCKETS];
static int reply_buckets[NAT_HASH_BUCKETS];
static struct nat_config nat_cfg;

static bool tuple_equal(const struct flow_tuple *a, const struct flow_tuple *b)
{
    return a->proto == b->proto &&
           a->src_ip == b->src_ip && a->dst_ip == b->dst_ip &&
           a->src_port == b->src_port && a->dst_port == b->dst_port;
}

static struct flow_tuple reverse_tuple(const struct flow_tuple *t)
{
    struct flow_tuple r = *t;

    r.src_ip = t->dst_ip;
    r.src_port = t->dst_port;
    r.dst_ip = t->src_ip;
    r.dst_port = t->src_port;
    return r;
}

/* FNV-1a over the five fields in a fixed order and fixed big-endian bytes. */
static unsigned int tuple_hash(const struct flow_tuple *t)
{
    uint8_t bytes[13];
    uint32_t h = NAT_FNV_OFFSET;
    unsigned int i;

    bytes[0] = t->proto;
    bytes[1] = (uint8_t)((t->src_ip >> 24) & 0xff);
    bytes[2] = (uint8_t)((t->src_ip >> 16) & 0xff);
    bytes[3] = (uint8_t)((t->src_ip >> 8) & 0xff);
    bytes[4] = (uint8_t)(t->src_ip & 0xff);
    bytes[5] = (uint8_t)((t->dst_ip >> 24) & 0xff);
    bytes[6] = (uint8_t)((t->dst_ip >> 16) & 0xff);
    bytes[7] = (uint8_t)((t->dst_ip >> 8) & 0xff);
    bytes[8] = (uint8_t)(t->dst_ip & 0xff);
    bytes[9] = (uint8_t)((t->src_port >> 8) & 0xff);
    bytes[10] = (uint8_t)(t->src_port & 0xff);
    bytes[11] = (uint8_t)((t->dst_port >> 8) & 0xff);
    bytes[12] = (uint8_t)(t->dst_port & 0xff);

    for (i = 0; i < sizeof(bytes); i++) {
        h ^= bytes[i];
        h *= NAT_FNV_PRIME;
    }
    return (unsigned int)(h % NAT_HASH_BUCKETS);
}

static void entry_refresh(struct nat_entry *e, uint64_t now)
{
    e->last_seen_ms = now;
    e->expires_at_ms = now + (uint64_t)nat_cfg.udp_timeout_sec * 1000ULL;
}

static void unlink_from_chain(int *buckets, int bucket, int idx, bool orig)
{
    int *link = &buckets[bucket];

    while (*link != -1) {
        if (*link == idx) {
            *link = orig ? nat_entries[idx].next_orig
                         : nat_entries[idx].next_reply;
            return;
        }
        link = orig ? &nat_entries[*link].next_orig
                    : &nat_entries[*link].next_reply;
    }
}

static void unlink_entry(int idx)
{
    struct nat_entry *e = &nat_entries[idx];
    struct flow_tuple reply_key = reverse_tuple(&e->translated);

    unlink_from_chain(orig_buckets, (int)tuple_hash(&e->original), idx, true);
    unlink_from_chain(reply_buckets, (int)tuple_hash(&reply_key), idx, false);
    e->used = 0;
    e->next_orig = -1;
    e->next_reply = -1;
}

static void expire_entry(int idx)
{
    unlink_entry(idx);
}

static void purge_expired(uint64_t now)
{
    int i;

    for (i = 0; i < NAT_MAX_ENTRIES; i++) {
        if (nat_entries[i].used && nat_entries[i].expires_at_ms <= now)
            expire_entry(i);
    }
}

static int __attribute__((unused)) find_free_entry(void)
{
    int i;

    for (i = 0; i < NAT_MAX_ENTRIES; i++) {
        if (!nat_entries[i].used)
            return i;
    }
    return -1;
}

/* Prepend entry idx into both the forward and reverse hash indexes. */
static void __attribute__((unused)) insert_entry(int idx)
{
    struct nat_entry *e = &nat_entries[idx];
    struct flow_tuple reply_key = reverse_tuple(&e->translated);
    int ob = (int)tuple_hash(&e->original);
    int rb = (int)tuple_hash(&reply_key);

    e->next_orig = orig_buckets[ob];
    orig_buckets[ob] = idx;
    e->next_reply = reply_buckets[rb];
    reply_buckets[rb] = idx;
}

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

/* @view nat_init */
void nat_init(void)
{
    unsigned long v;
    int i;

    nat_cfg.udp_timeout_sec = NAT_DEFAULT_TIMEOUT_SEC;
    nat_cfg.port_min = NAT_DEFAULT_PORT_MIN;
    nat_cfg.port_max = NAT_DEFAULT_PORT_MAX;

    if (parse_env_u32("NAT_UDP_TIMEOUT_SEC", 1, 0xffffffffUL, &v))
        nat_cfg.udp_timeout_sec = (uint32_t)v;
    if (parse_env_u32("NAT_PORT_MIN", NAT_MIN_PORT, 65535UL, &v))
        nat_cfg.port_min = (uint16_t)v;
    if (parse_env_u32("NAT_PORT_MAX", NAT_MIN_PORT, 65535UL, &v))
        nat_cfg.port_max = (uint16_t)v;
    if (nat_cfg.port_min > nat_cfg.port_max) {
        nat_cfg.port_min = NAT_DEFAULT_PORT_MIN;
        nat_cfg.port_max = NAT_DEFAULT_PORT_MAX;
    }

    memset(nat_entries, 0, sizeof(nat_entries));
    for (i = 0; i < NAT_MAX_ENTRIES; i++) {
        nat_entries[i].next_orig = -1;
        nat_entries[i].next_reply = -1;
    }
    for (i = 0; i < NAT_HASH_BUCKETS; i++) {
        orig_buckets[i] = -1;
        reply_buckets[i] = -1;
    }
}
/* @endview */

/* @view nat_lookup_outbound */
bool nat_lookup_outbound(const struct flow_tuple *key, struct nat_entry **out)
{
    uint64_t now = now_ms();
    int idx;
    int bucket;

    bucket = (int)tuple_hash(key);
    /* @step nat-forward-chain */
    idx = orig_buckets[bucket];
    while (idx != -1) {
        struct nat_entry *e = &nat_entries[idx];
        int next = e->next_orig;

        if (!e->used) {
            idx = next;
            continue;
        }
        if (e->expires_at_ms <= now) {
            expire_entry(idx);
            idx = next;
            continue;
        }
        /* @step nat-forward-match */
        if (tuple_equal(&e->original, key)) {
            entry_refresh(e, now);
            if (out != NULL)
                *out = e;
            return true;
        }
        idx = next;
    }
    return false;
}
/* @endview */

struct nat_entry *nat_lookup_reply(const struct flow_tuple *key)
{
    uint64_t now = now_ms();
    int idx;
    int bucket;

    bucket = (int)tuple_hash(key);
    idx = reply_buckets[bucket];
    while (idx != -1) {
        struct nat_entry *e = &nat_entries[idx];
        int next = e->next_reply;

        if (!e->used) {
            idx = next;
            continue;
        }
        if (e->expires_at_ms <= now) {
            expire_entry(idx);
            idx = next;
            continue;
        }
        {
            struct flow_tuple reply_key = reverse_tuple(&e->translated);

            /* Compare the complete reply tuple, not just the public port. */
            if (tuple_equal(&reply_key, key)) {
                entry_refresh(e, now);
                return e;
            }
        }
        idx = next;
    }
    return NULL;
}

static bool __attribute__((unused)) port_in_use(uint8_t proto,
                                               uint32_t public_ip,
                                               uint16_t port)
{
    int i;

    for (i = 0; i < NAT_MAX_ENTRIES; i++) {
        const struct nat_entry *e = &nat_entries[i];

        if (e->used && e->original.proto == proto &&
            e->translated.src_ip == public_ip &&
            e->translated.src_port == port)
            return true;
    }
    return false;
}

/* @view nat_allocate_port */
bool nat_allocate_port(uint8_t proto, uint32_t public_ip, uint16_t preferred,
                       uint16_t *port_out)
{
    /*
     * TODO: enforce global uniqueness of (proto, public_ip, public_port)
     * across all valid entries, ignoring remote endpoints. Expired entries can
     * be reclaimed with purge_expired(now_ms()); use port_in_use() to test a
     * candidate port. If `preferred` is in [nat_cfg.port_min, nat_cfg.port_max]
     * and free, use it; otherwise scan that range in order for the first free
     * port. Return false on exhaustion.
     */
    (void)proto;
    (void)public_ip;
    (void)preferred;
    (void)port_out;
    return false;
}
/* @endview */

/* @view nat_outbound */
bool nat_outbound(struct br_frame *f, enum nat_zone in_zone,
                  enum nat_zone out_zone)
{
    /*
     * TODO: only NAT when in_zone == LAN && out_zone == WAN. Parse IPv4
     * (ihl >= 5, total_len bounds, reject fragments) and UDP; non-UDP or
     * malformed packets are dropped. Build the original tuple, look up or
     * create a mapping using the WAN SVI IP from
     * l3_svi_for_vid(NAT_WAN_VID)->ip and nat_allocate_port(). On a miss use
     * find_free_entry()/purge_expired(), fill the nat_entry fields
     * (original/translated/used), call entry_refresh() and insert_entry().
     * Finish with nat_snat(). Return false to drop.
     */
    (void)f;
    (void)in_zone;
    (void)out_zone;
    return false;
}
/* @endview */

/* @view nat_inbound */
bool nat_inbound(struct br_frame *f)
{
    /*
     * TODO: parse the WAN inbound IPv4/UDP tuple, build the reply lookup key
     * and call nat_lookup_reply(). On hit call nat_reverse() and return true;
     * on miss leave the frame untouched and return false (the L3 framework
     * drops it when appropriate). Malformed/unmapped packets return false
     * without rewriting.
     */
    (void)f;
    return false;
}
/* @endview */

/* @view nat_snat */
void nat_snat(struct br_frame *f, const struct nat_entry *e)
{
    /*
     * TODO: rewrite IPv4 src to e->translated.src_ip and UDP src port to
     * e->translated.src_port. Recompute the UDP checksum over the IPv4
     * pseudo-header + UDP header + payload; keep an original checksum of
     * 0x0000 unchanged. Do not compute the IPv4 header checksum here.
     */
    (void)f;
    (void)e;
}
/* @endview */

/* @view nat_reverse */
void nat_reverse(struct br_frame *f, const struct nat_entry *e)
{
    /*
     * TODO: rewrite IPv4 dst to e->original.src_ip and UDP dst port to
     * e->original.src_port. Recompute the UDP checksum the same way as
     * nat_snat(); keep an original checksum of 0x0000 unchanged.
     */
    (void)f;
    (void)e;
}
/* @endview */

/* @view nat_age */
void nat_age(uint64_t now)
{
    /* @step nat-expire-scan */
    purge_expired(now);
}
/* @endview */

int nat_snapshot(struct nat_entry *out, int max)
{
    uint64_t now = now_ms();
    int n = 0;
    int i;

    if (out == NULL || max <= 0)
        return 0;
    for (i = 0; i < NAT_MAX_ENTRIES && n < max; i++) {
        if (nat_entries[i].used && nat_entries[i].expires_at_ms > now)
            out[n++] = nat_entries[i];
    }
    return n;
}
