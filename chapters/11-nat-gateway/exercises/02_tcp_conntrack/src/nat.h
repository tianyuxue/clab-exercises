#ifndef NAT_H
#define NAT_H

#include <stdbool.h>
#include <stdint.h>

#define NAT_WAN_VID 30

struct br_frame;

/*
 * Interface zone. NAT decisions are based on the ingress and egress zones and
 * the protocol, not on whether an address looks public or private.
 */
enum nat_zone {
    NAT_ZONE_LAN,
    NAT_ZONE_WAN,
};

/*
 * Complete five-tuple in host byte order. All comparisons, hashing and trace
 * formatting use this single tuple representation.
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
