#ifndef NAT_H
#define NAT_H

#include <stdbool.h>
#include <stdint.h>

#define NAT_MAX_ENTRIES 256
#define NAT_HASH_BUCKETS 64
#define NAT_WAN_VID 30

struct br_frame;

/* Read/write big-endian 16/32-bit fields in wire bytes. */
static inline uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t rd32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}

static inline void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}

/*
 * Interface zone. NAT decisions are based on the ingress and egress zones and
 * the protocol, not on whether an address looks public or private.
 */
enum nat_zone {
    NAT_ZONE_LAN,
    NAT_ZONE_WAN,
};

/*
 * Complete five-tuple in host byte order. All comparisons and hashing use
 * this single tuple representation.
 */
/* @view flow_tuple */
struct flow_tuple {
    uint8_t proto;        /* IPPROTO_UDP / IPPROTO_TCP */
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t src_port;
    uint16_t dst_port;
};
/* @endview */

/*
 * Shared NAT binding shape for the follow-up conntrack exercise. The first
 * exercise stores the full translated tuple in nat_entry instead.
 */
/* @view nat_binding */
struct nat_binding {
    uint32_t public_ip;    /* WAN SVI address */
    uint16_t public_port;
};
/* @endview */

/*
 * One stateful NAT mapping.
 * original is the outbound tuple before SNAT and the forward lookup key.
 * translated is the outbound tuple after SNAT; reverse(translated) is the
 * inbound lookup key. next_orig / next_reply link the entry into the two
 * hash bucket arrays; -1 means end of chain.
 */
/* @view nat_entry */
struct nat_entry {
    struct flow_tuple original;
    struct flow_tuple translated;
    uint64_t last_seen_ms;
    uint64_t expires_at_ms;
    int used;
    int next_orig;                 /* forward hash chain */
    int next_reply;                /* reverse hash chain */
};
/* @endview */

/*
 * Runtime configuration read from the environment in nat_init():
 * NAT_UDP_TIMEOUT_SEC, NAT_PORT_MIN, NAT_PORT_MAX.
 */
/* @view nat_config */
struct nat_config {
    uint32_t udp_timeout_sec;
    uint16_t port_min;
    uint16_t port_max;
};
/* @endview */

/* Reset the entry pool, both hash tables and counters; load configuration. */
void nat_init(void);

/*
 * Look up the forward index by original tuple. On hit refresh last_seen_ms
 * and expires_at_ms, store the entry in *out and return true.
 */
bool nat_lookup_outbound(const struct flow_tuple *key, struct nat_entry **out);

/*
 * Look up the reverse index by reverse(translated). On hit refresh the
 * timestamps and return the entry; return NULL on miss.
 */
struct nat_entry *nat_lookup_reply(const struct flow_tuple *key);

/*
 * Allocate a globally unique (proto, public_ip, public_port). Try preferred
 * first when it is in [port_min, port_max] and free; otherwise scan the range
 * in order. Return false when the range is exhausted.
 */
bool nat_allocate_port(uint8_t proto, uint32_t public_ip, uint16_t preferred,
                       uint16_t *port_out);

/*
 * Outbound NAT hook (LAN -> WAN). Parse IPv4/UDP, look up or create a mapping,
 * rewrite the packet with nat_snat(), and return false when the packet must be
 * dropped (unsupported protocol, malformed/fragment, table full, port
 * exhausted). The public IP comes from l3_svi_for_vid(NAT_WAN_VID)->ip.
 */
bool nat_outbound(struct br_frame *f, enum nat_zone in_zone,
                  enum nat_zone out_zone);

/*
 * Inbound NAT hook (WAN -> LAN). Parse IPv4/UDP, look up the reverse index,
 * and on hit rewrite with nat_reverse() and return true. On miss leave the
 * packet untouched and return false.
 */
bool nat_inbound(struct br_frame *f);

/* Rewrite IPv4 source address, UDP source port and UDP checksum. */
void nat_snat(struct br_frame *f, const struct nat_entry *e);

/* Rewrite IPv4 destination address, UDP destination port and UDP checksum. */
void nat_reverse(struct br_frame *f, const struct nat_entry *e);

/* Expire entries whose expires_at_ms <= now_ms and unlink both indexes. */
void nat_age(uint64_t now_ms);

/* Copy up to max valid entries into out and return the number copied. */
int nat_snapshot(struct nat_entry *out, int max);

#endif /* NAT_H */
