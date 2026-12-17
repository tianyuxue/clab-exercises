#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "l3.h"
#include "nat.h"
#include "trace.h"

/*
 * Trace events in this reference solution are only for animation/debugging.
 * Students do NOT need to emit them in their answer, and exercise grading
 * does not check trace output.
 */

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

struct nat_packet {
    struct ipv4_hdr *ip;
    uint8_t *udp;
    struct flow_tuple tuple;
};

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}

static void fmt_ip(uint32_t ip, char *buf, size_t cap)
{
    snprintf(buf, cap, "%u.%u.%u.%u", (unsigned)((ip >> 24) & 0xff),
             (unsigned)((ip >> 16) & 0xff), (unsigned)((ip >> 8) & 0xff),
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

/* Trace helpers: animation/debug only; not required for the exercise. */
static void trace_tuple_field(const char *key, const struct flow_tuple *t)
{
    char buf[96];

    fmt_tuple(t, buf, sizeof(buf));
    trace_field_str(key, buf);
}

static void trace_drop(uint32_t id, const char *dir, const char *reason)
{
    trace_event("nat_drop", "nat-drop");
    trace_field_int("id", (long long)id);
    trace_field_str("dir", dir);
    trace_field_str("reason", reason);
    trace_commit();
}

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

static void expire_entry(int idx, const char *reason, const char *code)
{
    struct nat_entry *e = &nat_entries[idx];
    struct flow_tuple original = e->original;

    /* Trace (animation/debug only; not required in the answer). */
    trace_event("nat_expire", code);
    trace_field_int("entry_id", (long long)idx + 1);
    trace_field_int("proto", (long long)original.proto);
    trace_tuple_field("tuple", &original);
    trace_field_str("reason", reason);
    trace_commit();
    unlink_entry(idx);
}

static void purge_expired(uint64_t now, const char *code)
{
    int i;

    for (i = 0; i < NAT_MAX_ENTRIES; i++) {
        if (nat_entries[i].used && nat_entries[i].expires_at_ms <= now)
            expire_entry(i, "timeout", code);
    }
}

static int find_free_entry(void)
{
    int i;

    for (i = 0; i < NAT_MAX_ENTRIES; i++) {
        if (!nat_entries[i].used)
            return i;
    }
    return -1;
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
            expire_entry(idx, "timeout", "nat-lookup");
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
            expire_entry(idx, "timeout", "nat-lookup");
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

static bool port_in_use(uint8_t proto, uint32_t public_ip, uint16_t port)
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
    uint32_t port;

    if (port_out == NULL)
        return false;

    /* Reclaim timed-out mappings before checking port ownership. */
    purge_expired(now_ms(), "nat-lookup");

    /* @step nat-port-preferred */
    if (preferred >= nat_cfg.port_min && preferred <= nat_cfg.port_max &&
        !port_in_use(proto, public_ip, preferred)) {
        *port_out = preferred;
        return true;
    }

    /* @step nat-port-scan */
    for (port = nat_cfg.port_min; port <= nat_cfg.port_max; port++) {
        if (!port_in_use(proto, public_ip, (uint16_t)port)) {
            *port_out = (uint16_t)port;
            return true;
        }
    }
    return false;
}
/* @endview */

static bool parse_udp_frame(struct br_frame *f, struct nat_packet *pkt,
                            const char **reason)
{
    const uint8_t *ip_bytes;
    uint8_t ver_ihl;
    uint8_t ihl;
    uint8_t proto;
    uint16_t total_len;
    uint16_t frag_off;
    uint16_t udp_len;
    uint8_t *udp;

    *reason = NULL;
    if (f == NULL || f->data == NULL ||
        f->len < ETH_HLEN + sizeof(struct ipv4_hdr)) {
        *reason = "malformed";
        return false;
    }

    ip_bytes = f->data + ETH_HLEN;
    ver_ihl = ip_bytes[0];
    if ((ver_ihl >> 4) != 4) {
        *reason = "malformed";
        return false;
    }
    ihl = (uint8_t)(ver_ihl & 0x0f);
    total_len = rd16(ip_bytes + 2);
    if (ihl < 5 || total_len < (uint16_t)(ihl * 4) ||
        f->len < (size_t)ETH_HLEN + total_len) {
        *reason = "malformed";
        return false;
    }

    frag_off = rd16(ip_bytes + 6);
    if ((frag_off & 0x3fff) != 0) {
        *reason = "fragment";
        return false;
    }

    proto = ip_bytes[9];
    if (proto != IPPROTO_UDP) {
        *reason = "unsupported_proto";
        return false;
    }

    if (total_len < (uint16_t)(ihl * 4) + UDP_HLEN) {
        *reason = "malformed";
        return false;
    }
    udp = f->data + ETH_HLEN + (size_t)ihl * 4;
    udp_len = rd16(udp + 4);
    if (udp_len < UDP_HLEN ||
        udp_len > (uint16_t)(total_len - (uint16_t)(ihl * 4))) {
        *reason = "malformed";
        return false;
    }

    pkt->ip = (struct ipv4_hdr *)ip_bytes;
    pkt->udp = udp;
    pkt->tuple.proto = proto;
    pkt->tuple.src_ip = rd32(ip_bytes + 12);
    pkt->tuple.dst_ip = rd32(ip_bytes + 16);
    pkt->tuple.src_port = rd16(udp);
    pkt->tuple.dst_port = rd16(udp + 2);
    return true;
}

/* @view nat_outbound */
bool nat_outbound(struct br_frame *f, enum nat_zone in_zone,
                  enum nat_zone out_zone)
{
    struct nat_packet pkt;
    const char *reason = NULL;
    const struct svi *wan;
    struct nat_entry *e = NULL;
    struct flow_tuple original;
    uint16_t port = 0;
    uint64_t now;
    bool hit;
    bool allocated;
    int slot;

    if (in_zone != NAT_ZONE_LAN || out_zone != NAT_ZONE_WAN)
        return false;
    if (f == NULL || f->data == NULL)
        return false;

    /* @step nat-parse */
    if (!parse_udp_frame(f, &pkt, &reason)) {
        trace_drop(f->id, "out", reason != NULL ? reason : "malformed");
        return false;
    }
    original = pkt.tuple;
    now = now_ms();

    hit = nat_lookup_outbound(&original, &e);
    /* Trace (animation/debug only; not required in the answer). */
    trace_event("nat_outbound_lookup", "nat-outbound");
    trace_field_int("id", (long long)f->id);
    trace_field_str("dir", "out");
    trace_tuple_field("tuple", &original);
    trace_field_bool("hit", hit);
    trace_commit();

    if (hit) {
        /* @step nat-outbound-hit */
        nat_snat(f, e);
        return true;
    }

    /* @step nat-create */
    wan = l3_svi_for_vid(NAT_WAN_VID);
    if (wan == NULL) {
        trace_drop(f->id, "out", "no_mapping");
        return false;
    }

    slot = find_free_entry();
    if (slot < 0) {
        purge_expired(now, "nat-age");
        slot = find_free_entry();
    }
    if (slot < 0) {
        trace_drop(f->id, "out", "table_full");
        return false;
    }

    allocated = nat_allocate_port(original.proto, wan->ip, original.src_port,
                                  &port);
    /* Trace (animation/debug only; not required in the answer). */
    trace_event("nat_alloc", "nat-alloc");
    trace_field_int("id", (long long)f->id);
    trace_field_int("proto", (long long)original.proto);
    trace_field_int("requested_port", (long long)original.src_port);
    trace_field_int("public_ip", (long long)wan->ip);
    trace_field_int("allocated_port", allocated ? (long long)port : 0);
    trace_field_bool("ok", allocated);
    trace_field_str("reason", allocated ? "ok" : "port_exhausted");
    trace_commit();
    if (!allocated) {
        trace_drop(f->id, "out", "port_exhausted");
        return false;
    }

    e = &nat_entries[slot];
    memset(e, 0, sizeof(*e));
    e->original = original;
    e->translated = original;
    e->translated.src_ip = wan->ip;
    e->translated.src_port = port;
    e->used = 1;
    e->next_orig = -1;
    e->next_reply = -1;
    entry_refresh(e, now);

    /* @step nat-insert */
    {
        int ob = (int)tuple_hash(&e->original);
        int rb;
        struct flow_tuple reply_key;

        e->next_orig = orig_buckets[ob];
        orig_buckets[ob] = slot;

        reply_key = reverse_tuple(&e->translated);
        rb = (int)tuple_hash(&reply_key);
        e->next_reply = reply_buckets[rb];
        reply_buckets[rb] = slot;
    }

    /* Trace (animation/debug only; not required in the answer). */
    trace_event("nat_insert", "nat-outbound");
    trace_field_int("id", (long long)f->id);
    trace_field_int("entry_id", (long long)slot + 1);
    trace_tuple_field("original", &e->original);
    trace_tuple_field("translated", &e->translated);
    trace_field_int("public_port", (long long)port);
    trace_commit();

    nat_snat(f, e);
    return true;
}
/* @endview */

/* @view nat_inbound */
bool nat_inbound(struct br_frame *f)
{
    struct nat_packet pkt;
    const char *reason = NULL;
    struct nat_entry *e;
    bool hit;

    if (f == NULL || f->data == NULL)
        return false;

    /* @step nat-inbound-parse */
    if (!parse_udp_frame(f, &pkt, &reason)) {
        trace_drop(f->id, "in", reason != NULL ? reason : "malformed");
        return false;
    }

    /* @step nat-inbound-lookup */
    e = nat_lookup_reply(&pkt.tuple);
    hit = e != NULL;
    /* Trace (animation/debug only; not required in the answer). */
    trace_event("nat_inbound_lookup", "nat-inbound");
    trace_field_int("id", (long long)f->id);
    trace_tuple_field("tuple", &pkt.tuple);
    trace_field_bool("hit", hit);
    trace_field_str("reason", hit ? "ok" : "no_mapping");
    trace_commit();

    if (!hit)
        return false;
    /* @step nat-inbound-reverse */
    nat_reverse(f, e);
    return true;
}
/* @endview */

static uint32_t sum_bytes(uint32_t sum, const uint8_t *p, size_t n)
{
    size_t i = 0;

    while (i + 1 < n) {
        sum += ((uint32_t)p[i] << 8) | p[i + 1];
        i += 2;
    }
    if (i < n)
        sum += (uint32_t)p[i] << 8;
    return sum;
}

static void update_udp_checksum(uint8_t *ip, uint8_t *udp)
{
    uint16_t stored = rd16(udp + 6);
    uint16_t udp_len = rd16(udp + 4);
    uint32_t sum;
    uint16_t checksum;

    /* A zero UDP checksum means "not computed" and stays zero. */
    if (stored == 0)
        return;

    sum = 0;
    sum = sum_bytes(sum, ip + 12, 4);
    sum = sum_bytes(sum, ip + 16, 4);
    sum += (uint32_t)IPPROTO_UDP;
    sum += udp_len;
    sum = sum_bytes(sum, udp, 6);
    sum = sum_bytes(sum, udp + 8, (size_t)udp_len - 8);
    while (sum >> 16)
        sum = (sum & 0xffffu) + (sum >> 16);
    checksum = (uint16_t)~sum;
    if (checksum == 0)
        checksum = 0xffff;
    wr16(udp + 6, checksum);
}

/* @view nat_snat */
void nat_snat(struct br_frame *f, const struct nat_entry *e)
{
    uint8_t *ip;
    uint8_t *udp;
    uint8_t ihl;

    if (f == NULL || f->data == NULL || e == NULL ||
        f->len < ETH_HLEN + sizeof(struct ipv4_hdr))
        return;
    ip = f->data + ETH_HLEN;
    ihl = (uint8_t)(ip[0] & 0x0f);
    if (ihl < 5 || f->len < ETH_HLEN + (size_t)ihl * 4 + UDP_HLEN)
        return;
    udp = ip + (size_t)ihl * 4;

    /* @step nat-snat-rewrite */
    wr32(ip + 12, e->translated.src_ip);
    wr16(udp, e->translated.src_port);

    /* @step nat-checksum */
    update_udp_checksum(ip, udp);

    /* Trace (animation/debug only; not required in the answer). */
    trace_event("nat_translate", "nat-snat");
    trace_field_int("id", (long long)f->id);
    trace_field_str("dir", "out");
    trace_tuple_field("tuple_before", &e->original);
    trace_tuple_field("tuple_after", &e->translated);
    trace_commit();
}
/* @endview */

/* @view nat_reverse */
void nat_reverse(struct br_frame *f, const struct nat_entry *e)
{
    uint8_t *ip;
    uint8_t *udp;
    uint8_t ihl;
    struct flow_tuple before;
    struct flow_tuple after;

    if (f == NULL || f->data == NULL || e == NULL ||
        f->len < ETH_HLEN + sizeof(struct ipv4_hdr))
        return;
    ip = f->data + ETH_HLEN;
    ihl = (uint8_t)(ip[0] & 0x0f);
    if (ihl < 5 || f->len < ETH_HLEN + (size_t)ihl * 4 + UDP_HLEN)
        return;
    udp = ip + (size_t)ihl * 4;

    /* @step nat-reverse-rewrite */
    wr32(ip + 16, e->original.src_ip);
    wr16(udp + 2, e->original.src_port);

    /* @step nat-checksum */
    update_udp_checksum(ip, udp);

    before = reverse_tuple(&e->translated);
    after = reverse_tuple(&e->original);
    /* Trace (animation/debug only; not required in the answer). */
    trace_event("nat_translate", "nat-reverse");
    trace_field_int("id", (long long)f->id);
    trace_field_str("dir", "in");
    trace_tuple_field("tuple_before", &before);
    trace_tuple_field("tuple_after", &after);
    trace_commit();
}
/* @endview */

/* @view nat_age */
void nat_age(uint64_t now)
{
    /* @step nat-expire-scan */
    purge_expired(now, "nat-age");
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
