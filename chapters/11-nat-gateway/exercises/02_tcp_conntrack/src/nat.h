#ifndef NAT_H
#define NAT_H

#include <errno.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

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

static inline uint32_t sum_bytes(uint32_t sum, const uint8_t *p, size_t n) {
    size_t i = 0;

    while (i + 1 < n) {
        sum += ((uint32_t)p[i] << 8) | p[i + 1];
        i += 2;
    }
    if (i < n)
        sum += (uint32_t)p[i] << 8;
    return sum;
}

static inline void update_l4_checksum(uint8_t *ip, uint8_t *l4, uint8_t proto,
                                      uint16_t l4_len) {
    if (proto == IPPROTO_UDP) {
        uint16_t stored = rd16(l4 + 6);

        /* A zero UDP checksum means "not computed" and stays zero. */
        if (stored == 0)
            return;
    }

    uint32_t sum = 0;
    sum = sum_bytes(sum, ip + 12, 4);
    sum = sum_bytes(sum, ip + 16, 4);
    if (proto == IPPROTO_UDP) {
        sum += (uint32_t)IPPROTO_UDP;
        sum += l4_len;
        sum = sum_bytes(sum, l4, 6);
        sum = sum_bytes(sum, l4 + 8, (size_t)l4_len - 8);
    } else {
        sum += (uint32_t)IPPROTO_TCP;
        sum += l4_len;
        sum = sum_bytes(sum, l4, 16);
        sum = sum_bytes(sum, l4 + 18, (size_t)l4_len - 18);
    }
    while (sum >> 16)
        sum = (sum & 0xffffu) + (sum >> 16);
    uint16_t checksum = (uint16_t)~sum;
    if (checksum == 0)
        checksum = 0xffff;
    if (proto == IPPROTO_UDP)
        wr16(l4 + 6, checksum);
    else
        wr16(l4 + 16, checksum);
}

static inline bool parse_env_u32(const char *name, unsigned long min,
                                 unsigned long max, unsigned long *out) {
    const char *s = getenv(name);

    if (s == NULL || *s == '\0')
        return false;
    if (s[0] < '0' || s[0] > '9')
        return false;
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0')
        return false;
    if (v < min || v > max)
        return false;
    *out = v;
    return true;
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
 * Shared NAT binding stored in a conntrack entry: only the public endpoint.
 * Protocol and remote endpoint live in the conntrack original/reply tuples.
 */
/* @view nat_binding */
struct nat_binding {
    uint32_t public_ip;    /* WAN SVI address */
    uint16_t public_port;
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

/* Load UDP/port configuration. The conntrack table is reset by ct_init(). */
void nat_init(void);

/* Allocate a globally unique public port for the protocol and public IP. */
bool nat_allocate_port(uint8_t proto, uint32_t public_ip, uint16_t preferred,
                       uint16_t *port_out);

/*
 * Unified outbound NAT hook (LAN -> WAN) for UDP and TCP. Parse the IPv4
 * packet, look up or create a conntrack entry (TCP creation requires an
 * initial SYN), update connection state, rewrite the packet and recompute the
 * transport checksum. Return false when the packet must be dropped.
 */
bool nat_outbound(struct br_frame *f, enum nat_zone in_zone,
                  enum nat_zone out_zone);

/*
 * Unified inbound NAT hook (WAN -> LAN) for UDP and TCP. Parse the IPv4
 * packet, look up the complete reply tuple in the conntrack reverse index,
 * update state, and on hit rewrite with reverse NAT and return true. On miss
 * leave the frame untouched and return false.
 */
bool nat_inbound(struct br_frame *f);

#endif /* NAT_H */
