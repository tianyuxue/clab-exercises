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

struct nat_packet {
    struct ipv4_hdr *ip;
    uint8_t *l4;
    uint8_t proto;
    uint8_t tcp_flags;
    uint16_t l4_len;
    struct flow_tuple tuple;
};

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

static void trace_drop(uint32_t id, const char *direction, const char *reason)
{
    trace_event("nat_drop", "nat-drop");
    trace_field_int("id", (long long)id);
    trace_field_str("dir", direction);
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

/* @view nat_outbound */
bool nat_outbound(struct br_frame *f, enum nat_zone in_zone,
                  enum nat_zone out_zone)
{
    if (in_zone != NAT_ZONE_LAN || out_zone != NAT_ZONE_WAN)
        return false;
    if (f == NULL || f->data == NULL)
        return false;

    /* @step nat-parse */
    struct nat_packet pkt;
    const char *reason = NULL;
    if (!parse_ip_frame(f, &pkt, &reason)) {
        trace_drop(f->id, "out", reason != NULL ? reason : "malformed");
        return false;
    }

    const struct svi *wan = l3_svi_for_vid(NAT_WAN_VID);
    if (wan == NULL) {
        trace_drop(f->id, "out", "no_mapping");
        return false;
    }

    struct conntrack_entry *e = NULL;
    enum ct_outbound_status status =
        ct_outbound(&pkt.tuple, pkt.tcp_flags, wan->ip, now_ms(), f->id, &e);
    switch (status) {
    case CT_OUTBOUND_DROP_SYN:
        trace_drop(f->id, "out", "ct_syn_required");
        return false;
    case CT_OUTBOUND_DROP_TABLE_FULL:
        trace_drop(f->id, "out", "table_full");
        return false;
    case CT_OUTBOUND_DROP_PORT:
        trace_drop(f->id, "out", "port_exhausted");
        return false;
    case CT_OUTBOUND_HIT:
    case CT_OUTBOUND_CREATED:
        if (e == NULL)
            return false;
        nat_snat(f, e);
        return true;
    }
    return false;
}
/* @endview */

/* @view nat_inbound */
bool nat_inbound(struct br_frame *f)
{
    if (f == NULL || f->data == NULL)
        return false;

    /* @step nat-inbound-parse */
    struct nat_packet pkt;
    const char *reason = NULL;
    if (!parse_ip_frame(f, &pkt, &reason)) {
        trace_drop(f->id, "in", reason != NULL ? reason : "malformed");
        return false;
    }

    struct conntrack_entry *e =
        ct_inbound(&pkt.tuple, pkt.tcp_flags, now_ms(), f->id);
    if (e == NULL)
        return false;

    /* @step nat-inbound-reverse */
    nat_reverse(f, e);
    return true;
}
/* @endview */
