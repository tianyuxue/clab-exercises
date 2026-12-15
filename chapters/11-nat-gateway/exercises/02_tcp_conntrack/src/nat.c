#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conntrack.h"
#include "l3.h"
#include "nat.h"
#include "trace.h"

#define ETH_HLEN 14
#define UDP_HLEN 8
#define TCP_HLEN 20
#define NAT_DEFAULT_TIMEOUT_SEC 120u
#define NAT_DEFAULT_PORT_MIN 41000u
#define NAT_DEFAULT_PORT_MAX 41999u
#define NAT_MIN_PORT 1024u

static struct nat_config nat_cfg;

struct nat_packet {
    struct ipv4_hdr *ip;
    uint8_t *l4;
    uint8_t proto;
    uint8_t tcp_flags;
    uint16_t l4_len;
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

static struct flow_tuple reverse_tuple(const struct flow_tuple *t)
{
    struct flow_tuple r = *t;

    r.src_ip = t->dst_ip;
    r.src_port = t->dst_port;
    r.dst_ip = t->src_ip;
    r.dst_port = t->src_port;
    return r;
}

static struct flow_tuple translated_tuple(const struct conntrack_entry *e)
{
    struct flow_tuple translated = e->original;

    translated.src_ip = e->nat.public_ip;
    translated.src_port = e->nat.public_port;
    return translated;
}

static int ct_entry_id(const struct conntrack_entry *e)
{
    if (e == NULL)
        return 0;
    return (int)(e - ct_entries) + 1;
}

static const char *ct_state_name(enum ct_state state)
{
    switch (state) {
    case CT_UDP:
        return "CT_UDP";
    case CT_NEW:
        return "CT_NEW";
    case CT_ESTABLISHED:
        return "CT_ESTABLISHED";
    case CT_FIN_SEEN:
        return "CT_FIN_SEEN";
    case CT_CLOSED:
        return "CT_CLOSED";
    case CT_RESET:
        return "CT_RESET";
    }
    return "CT_UNKNOWN";
}

static const char *ct_dir_name(enum ct_dir dir)
{
    return dir == CT_DIR_ORIGINAL ? "orig" : "reply";
}

static void trace_ct_lookup(uint32_t id, enum ct_dir dir,
                            const struct flow_tuple *tuple, bool hit,
                            const struct conntrack_entry *e)
{
    trace_event("ct_lookup", "ct-lookup");
    trace_field_int("id", (long long)id);
    trace_field_str("dir", ct_dir_name(dir));
    trace_tuple_field("tuple", tuple);
    trace_field_bool("hit", hit);
    trace_field_int("entry_id", (long long)ct_entry_id(e));
    trace_commit();
}

static void trace_ct_create(uint32_t id, const struct conntrack_entry *e)
{
    trace_event("ct_create", "ct-create");
    trace_field_int("id", (long long)id);
    trace_field_int("entry_id", (long long)ct_entry_id(e));
    trace_field_int("proto", (long long)e->original.proto);
    trace_tuple_field("original", &e->original);
    trace_tuple_field("reply", &e->reply);
    trace_field_int("public_ip", (long long)e->nat.public_ip);
    trace_field_int("public_port", (long long)e->nat.public_port);
    trace_field_str("state", ct_state_name(e->state));
    trace_commit();
}

static void trace_ct_state(uint32_t id, enum ct_dir dir,
                           enum ct_state old_state,
                           const struct conntrack_entry *e)
{
    trace_event("ct_state", "ct-state");
    trace_field_int("id", (long long)id);
    trace_field_int("entry_id", (long long)ct_entry_id(e));
    trace_field_str("dir", ct_dir_name(dir));
    trace_field_str("old_state", ct_state_name(old_state));
    trace_field_str("new_state", ct_state_name(e->state));
    trace_field_bool("original_fin_seen", e->original_fin_seen);
    trace_field_bool("reply_fin_seen", e->reply_fin_seen);
    trace_commit();
}

/*
 * Apply a packet to an existing entry through ct_update() and trace a
 * ct_state event when the state or either FIN bit changed.
 */
static void ct_apply_update(struct conntrack_entry *e, enum ct_dir dir,
                            uint8_t tcp_flags, uint64_t now, uint32_t id)
{
    enum ct_state old_state = e->state;
    bool old_original_fin = e->original_fin_seen;
    bool old_reply_fin = e->reply_fin_seen;

    ct_update(e, dir, tcp_flags, now);
    if (old_state != e->state ||
        old_original_fin != e->original_fin_seen ||
        old_reply_fin != e->reply_fin_seen) {
        trace_ct_state(id, dir, old_state, e);
    }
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
}
/* @endview */

static bool port_in_use(uint8_t proto, uint32_t public_ip, uint16_t port)
{
    int i;

    for (i = 0; i < CT_MAX_ENTRIES; i++) {
        const struct conntrack_entry *e = &ct_entries[i];

        if (e->used && e->original.proto == proto &&
            e->nat.public_ip == public_ip && e->nat.public_port == port)
            return true;
    }
    return false;
}

/* @view nat_allocate_port */
static bool nat_allocate_port(uint8_t proto, uint32_t public_ip,
                              uint16_t preferred, uint16_t *port_out)
{
    uint32_t port;

    if (port_out == NULL)
        return false;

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

static bool parse_ip_frame(struct br_frame *f, struct nat_packet *pkt,
                           const char **reason)
{
    const uint8_t *ip_bytes;
    uint8_t ver_ihl;
    uint8_t ihl;
    uint8_t proto;
    uint16_t total_len;
    uint16_t frag_off;
    uint16_t l4_avail;
    uint8_t *l4;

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
    if (proto != IPPROTO_UDP && proto != IPPROTO_TCP) {
        *reason = "unsupported_proto";
        return false;
    }

    l4_avail = (uint16_t)(total_len - (uint16_t)(ihl * 4));
    if (l4_avail < 4) {
        *reason = "malformed";
        return false;
    }
    l4 = f->data + ETH_HLEN + (size_t)ihl * 4;

    if (proto == IPPROTO_UDP) {
        uint16_t udp_len;

        if (l4_avail < UDP_HLEN) {
            *reason = "malformed";
            return false;
        }
        udp_len = rd16(l4 + 4);
        if (udp_len < UDP_HLEN || udp_len > l4_avail) {
            *reason = "malformed";
            return false;
        }
        pkt->l4_len = udp_len;
        pkt->tcp_flags = 0;
    } else {
        uint16_t tcp_hlen;

        if (l4_avail < TCP_HLEN) {
            *reason = "malformed";
            return false;
        }
        tcp_hlen = (uint16_t)((l4[12] >> 4) * 4u);
        if (tcp_hlen < TCP_HLEN || tcp_hlen > l4_avail) {
            *reason = "malformed";
            return false;
        }
        pkt->l4_len = l4_avail;
        pkt->tcp_flags = l4[13];
    }

    pkt->ip = (struct ipv4_hdr *)ip_bytes;
    pkt->l4 = l4;
    pkt->proto = proto;
    pkt->tuple.proto = proto;
    pkt->tuple.src_ip = rd32(ip_bytes + 12);
    pkt->tuple.dst_ip = rd32(ip_bytes + 16);
    pkt->tuple.src_port = rd16(l4);
    pkt->tuple.dst_port = rd16(l4 + 2);
    return true;
}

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

static void update_l4_checksum(uint8_t *ip, uint8_t *l4, uint8_t proto,
                               uint16_t l4_len)
{
    uint32_t sum;
    uint16_t checksum;

    if (proto == IPPROTO_UDP) {
        uint16_t stored = rd16(l4 + 6);

        /* A zero UDP checksum means "not computed" and stays zero. */
        if (stored == 0)
            return;
        sum = 0;
        sum = sum_bytes(sum, ip + 12, 4);
        sum = sum_bytes(sum, ip + 16, 4);
        sum += (uint32_t)IPPROTO_UDP;
        sum += l4_len;
        sum = sum_bytes(sum, l4, 6);
        sum = sum_bytes(sum, l4 + 8, (size_t)l4_len - 8);
    } else {
        sum = 0;
        sum = sum_bytes(sum, ip + 12, 4);
        sum = sum_bytes(sum, ip + 16, 4);
        sum += (uint32_t)IPPROTO_TCP;
        sum += l4_len;
        sum = sum_bytes(sum, l4, 16);
        sum = sum_bytes(sum, l4 + 18, (size_t)l4_len - 18);
    }
    while (sum >> 16)
        sum = (sum & 0xffffu) + (sum >> 16);
    checksum = (uint16_t)~sum;
    if (checksum == 0)
        checksum = 0xffff;
    if (proto == IPPROTO_UDP)
        wr16(l4 + 6, checksum);
    else
        wr16(l4 + 16, checksum);
}

static uint16_t frame_l4_len(const uint8_t *ip, const uint8_t *l4,
                             uint8_t proto)
{
    uint8_t ihl = (uint8_t)(ip[0] & 0x0f);
    uint16_t total_len = rd16(ip + 2);
    uint16_t avail = (uint16_t)(total_len - (uint16_t)(ihl * 4));

    if (proto == IPPROTO_UDP) {
        uint16_t udp_len = rd16(l4 + 4);

        if (udp_len >= UDP_HLEN && udp_len <= avail)
            return udp_len;
    }
    return avail;
}

/* @view nat_snat */
static void nat_snat(struct br_frame *f, const struct conntrack_entry *e)
{
    uint8_t *ip;
    uint8_t *l4;
    uint8_t ihl;
    uint8_t proto;
    uint16_t l4_len;
    struct flow_tuple translated;

    if (f == NULL || f->data == NULL || e == NULL ||
        f->len < ETH_HLEN + sizeof(struct ipv4_hdr))
        return;
    ip = f->data + ETH_HLEN;
    ihl = (uint8_t)(ip[0] & 0x0f);
    if (ihl < 5 || f->len < ETH_HLEN + (size_t)ihl * 4)
        return;
    l4 = ip + (size_t)ihl * 4;
    proto = ip[9];
    l4_len = frame_l4_len(ip, l4, proto);

    /* @step nat-snat-rewrite */
    wr32(ip + 12, e->nat.public_ip);
    wr16(l4, e->nat.public_port);

    /* @step nat-checksum */
    update_l4_checksum(ip, l4, proto, l4_len);

    translated = translated_tuple(e);
    trace_event("nat_translate", "nat-snat");
    trace_field_int("id", (long long)f->id);
    trace_field_str("dir", "out");
    trace_tuple_field("tuple_before", &e->original);
    trace_tuple_field("tuple_after", &translated);
    trace_commit();
}
/* @endview */

/* @view nat_reverse */
static void nat_reverse(struct br_frame *f, const struct conntrack_entry *e)
{
    uint8_t *ip;
    uint8_t *l4;
    uint8_t ihl;
    uint8_t proto;
    uint16_t l4_len;
    struct flow_tuple after;

    if (f == NULL || f->data == NULL || e == NULL ||
        f->len < ETH_HLEN + sizeof(struct ipv4_hdr))
        return;
    ip = f->data + ETH_HLEN;
    ihl = (uint8_t)(ip[0] & 0x0f);
    if (ihl < 5 || f->len < ETH_HLEN + (size_t)ihl * 4)
        return;
    l4 = ip + (size_t)ihl * 4;
    proto = ip[9];
    l4_len = frame_l4_len(ip, l4, proto);

    /* @step nat-reverse-rewrite */
    wr32(ip + 16, e->original.src_ip);
    wr16(l4 + 2, e->original.src_port);

    /* @step nat-checksum */
    update_l4_checksum(ip, l4, proto, l4_len);

    after = reverse_tuple(&e->original);
    trace_event("nat_translate", "nat-reverse");
    trace_field_int("id", (long long)f->id);
    trace_field_str("dir", "in");
    trace_tuple_field("tuple_before", &e->reply);
    trace_tuple_field("tuple_after", &after);
    trace_commit();
}
/* @endview */

static bool tcp_initial_syn(uint8_t flags)
{
    bool syn = (flags & CT_TCP_SYN) != 0;
    bool ack = (flags & CT_TCP_ACK) != 0;
    bool rst = (flags & CT_TCP_RST) != 0;
    bool fin = (flags & CT_TCP_FIN) != 0;

    return syn && !ack && !rst && !fin;
}

/* @view nat_outbound */
bool nat_outbound(struct br_frame *f, enum nat_zone in_zone,
                  enum nat_zone out_zone)
{
    struct nat_packet pkt;
    const char *reason = NULL;
    const struct svi *wan;
    struct conntrack_entry *e;
    struct flow_tuple original;
    struct flow_tuple translated;
    uint16_t port = 0;
    uint64_t now;
    bool allocated;

    if (in_zone != NAT_ZONE_LAN || out_zone != NAT_ZONE_WAN)
        return false;
    if (f == NULL || f->data == NULL)
        return false;

    /* @step nat-parse */
    if (!parse_ip_frame(f, &pkt, &reason)) {
        trace_drop(f->id, "out", reason != NULL ? reason : "malformed");
        return false;
    }
    original = pkt.tuple;
    now = now_ms();

    /* @step ct-outbound-lookup */
    e = ct_lookup_original(&original);
    trace_ct_lookup(f->id, CT_DIR_ORIGINAL, &original, e != NULL, e);

    if (e != NULL) {
        /* @step nat-outbound-hit */
        ct_apply_update(e, CT_DIR_ORIGINAL, pkt.tcp_flags, now, f->id);
        nat_snat(f, e);
        return true;
    }

    if (pkt.proto == IPPROTO_TCP && !tcp_initial_syn(pkt.tcp_flags)) {
        trace_drop(f->id, "out", "ct_syn_required");
        return false;
    }

    /* @step nat-create */
    wan = l3_svi_for_vid(NAT_WAN_VID);
    if (wan == NULL) {
        trace_drop(f->id, "out", "no_mapping");
        return false;
    }

    /* Reclaim expired entries before checking table capacity and ports. */
    ct_expire(now);
    e = ct_alloc();
    if (e == NULL) {
        trace_drop(f->id, "out", "table_full");
        return false;
    }

    allocated = nat_allocate_port(original.proto, wan->ip, original.src_port,
                                  &port);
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
        ct_remove(e);
        trace_drop(f->id, "out", "port_exhausted");
        return false;
    }

    translated = original;
    translated.src_ip = wan->ip;
    translated.src_port = port;

    e->original = original;
    e->reply = reverse_tuple(&translated);
    e->nat.public_ip = wan->ip;
    e->nat.public_port = port;
    e->state = (pkt.proto == IPPROTO_UDP) ? CT_UDP : CT_NEW;
    e->original_fin_seen = false;
    e->reply_fin_seen = false;

    /* @step nat-insert */
    ct_insert(e);
    trace_ct_create(f->id, e);
    ct_apply_update(e, CT_DIR_ORIGINAL, pkt.tcp_flags, now, f->id);

    nat_snat(f, e);
    return true;
}
/* @endview */

/* @view nat_inbound */
bool nat_inbound(struct br_frame *f)
{
    struct nat_packet pkt;
    const char *reason = NULL;
    struct conntrack_entry *e;
    uint64_t now;

    if (f == NULL || f->data == NULL)
        return false;

    /* @step nat-inbound-parse */
    if (!parse_ip_frame(f, &pkt, &reason)) {
        trace_drop(f->id, "in", reason != NULL ? reason : "malformed");
        return false;
    }
    now = now_ms();

    /* @step ct-inbound-lookup */
    e = ct_lookup_reply(&pkt.tuple);
    trace_ct_lookup(f->id, CT_DIR_REPLY, &pkt.tuple, e != NULL, e);

    if (e == NULL)
        return false;

    /* @step nat-inbound-reverse */
    ct_apply_update(e, CT_DIR_REPLY, pkt.tcp_flags, now, f->id);
    nat_reverse(f, e);
    return true;
}
/* @endview */
