#ifndef L3_H
#define L3_H

#include "br_private.h"
#include "nat.h"

#define ETH_P_IP 0x0800
#define ETH_P_ARP 0x0806
#define BR_MAX_NEIGH 16
#define BR_MAX_ROUTES 8

struct ipv4_hdr {
    uint8_t ver_ihl;
    uint8_t tos;
    uint16_t total_len;
    uint16_t id;
    uint16_t frag_off;
    uint8_t ttl;
    uint8_t proto;
    uint16_t checksum;
    uint32_t src;
    uint32_t dst;
} __attribute__((packed));

struct arp_hdr {
    uint16_t htype;
    uint16_t ptype;
    uint8_t hlen;
    uint8_t plen;
    uint16_t op;
    uint8_t sha[ETH_ALEN];
    uint32_t spa;
    uint8_t tha[ETH_ALEN];
    uint32_t tpa;
} __attribute__((packed));

/* @view svi */
struct svi {
    uint16_t vid;
    uint32_t ip;
    uint32_t mask;
    uint8_t mac[ETH_ALEN];
    enum nat_zone zone;
};
/* @endview */

/* @view neighbor */
struct neighbor {
    uint16_t vid;
    uint32_t ip;
    uint8_t mac[ETH_ALEN];
    int used;
};
/* @endview */

/* @view route */
struct route {
    uint32_t network;
    uint32_t mask;
    /* Egress SVI's VLAN ID. One SVI is keyed by vid, so this identifies the
     * output interface: l3_svi_for_vid() gets that SVI's MAC/zone,
     * arp_resolve() runs in that VLAN, and l2_emit() uses it for VLAN
     * membership/tagging. It is not part of the destination prefix key. */
    uint16_t vid;
    int used;
};
/* @endview */

extern const struct svi br_svis[];
extern const int br_nsvis;
extern struct route br_routes[BR_MAX_ROUTES];
extern int br_nroutes;
extern struct neighbor neighbor_table[BR_MAX_NEIGH];

void l3_init(void);

const struct svi *l3_svi_for_vid(uint16_t vid);
void neighbor_update(uint16_t vid, uint32_t ip, const uint8_t *mac);
const uint8_t *neighbor_lookup(uint16_t vid, uint32_t ip);

void l2_send_port(struct br_port *p, uint16_t vid, const uint8_t *data,
                  size_t len);
void l2_send_vlan(uint16_t vid, const uint8_t *data, size_t len);
void l2_emit(uint16_t vid, const uint8_t *data, size_t len,
             const uint8_t *dst_mac);

bool switch_dispatch(struct br_frame *f);
bool l3_handle_frame(struct br_frame *f);
void l3_forward(struct br_frame *f);
bool arp_handle(struct br_frame *f);
bool arp_resolve(uint16_t vid, uint32_t ip, uint8_t *mac_out);
const struct route *l3_route_lookup(uint32_t dst);
uint16_t l3_checksum(const struct ipv4_hdr *hdr);

#endif /* L3_H */
