// I AM NOT DONE
#include <arpa/inet.h>
#include <string.h>

#include "l3.h"

struct route br_routes[BR_MAX_ROUTES];
int br_nroutes;

struct neighbor neighbor_table[BR_MAX_NEIGH];

/* @view svi_lookup */
const struct svi *l3_svi_for_vid(uint16_t vid)
{
    int i;

    for (i = 0; i < br_nsvis; i++) {
        if (br_svis[i].vid == vid)
            return &br_svis[i];
    }
    return NULL;
}
/* @endview */

void neighbor_update(uint16_t vid, uint32_t ip, const uint8_t *mac)
{
    int free_slot = -1;
    int i;

    for (i = 0; i < BR_MAX_NEIGH; i++) {
        if (neighbor_table[i].used && neighbor_table[i].vid == vid &&
            neighbor_table[i].ip == ip) {
            memcpy(neighbor_table[i].mac, mac, ETH_ALEN);
            return;
        }
        if (!neighbor_table[i].used && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        free_slot = 0;
    neighbor_table[free_slot].used = 1;
    neighbor_table[free_slot].vid = vid;
    neighbor_table[free_slot].ip = ip;
    memcpy(neighbor_table[free_slot].mac, mac, ETH_ALEN);
}

const uint8_t *neighbor_lookup(uint16_t vid, uint32_t ip)
{
    int i;

    for (i = 0; i < BR_MAX_NEIGH; i++) {
        if (neighbor_table[i].used && neighbor_table[i].vid == vid &&
            neighbor_table[i].ip == ip)
            return neighbor_table[i].mac;
    }
    return NULL;
}


/*
 * Provided: derive the connected routes from the SVI table.
 * Each SVI contributes exactly one route: (ip & mask) -> vid.
 * This is the config-to-runtime step: no route is typed by hand.
 */
void l3_init(void)
{
    int i;

    br_nroutes = 0;
    for (i = 0; i < br_nsvis; i++) {
        struct route *route = &br_routes[br_nroutes++];

        route->network = br_svis[i].ip & br_svis[i].mask;
        route->mask = br_svis[i].mask;
        route->vid = br_svis[i].vid;
        route->used = 1;
    }
}

/*
 * Provided: build and send an ARP reply for the SVI.
 * The reply goes back out of the ingress port, so it uses the same tagging
 * rules as any other frame on that port.
 */
static bool __attribute__((unused)) arp_reply(struct br_frame *f, const struct arp_hdr *req,
                      const struct svi *svi)
{
    uint8_t out[64];
    struct arp_hdr *rep = (struct arp_hdr *)(out + 14);

    if (f->len < 14 + sizeof(struct arp_hdr))
        return false;

    memcpy(out, req->sha, ETH_ALEN);
    memcpy(out + 6, svi->mac, ETH_ALEN);
    out[12] = 0x08;
    out[13] = 0x06;

    rep->htype = htons(1);
    rep->ptype = htons(ETH_P_IP);
    rep->hlen = ETH_ALEN;
    rep->plen = 4;
    rep->op = htons(2);
    memcpy(rep->sha, svi->mac, ETH_ALEN);
    rep->spa = htonl(svi->ip);
    memcpy(rep->tha, req->sha, ETH_ALEN);
    rep->tpa = req->spa;

    l2_send_port(f->in, f->vid, out, 14 + sizeof(struct arp_hdr));
    return true;
}

/*
 * Provided: build an ARP request for `target` on one VLAN and flood it to
 * every port in that VLAN.
 */
static void __attribute__((unused)) arp_request(uint16_t vid, uint32_t target)
{
    uint8_t out[64];
    struct arp_hdr *req = (struct arp_hdr *)(out + 14);
    const struct svi *svi = l3_svi_for_vid(vid);

    if (svi == NULL)
        return;

    memset(out, 0xff, ETH_ALEN);
    memcpy(out + 6, svi->mac, ETH_ALEN);
    out[12] = 0x08;
    out[13] = 0x06;

    req->htype = htons(1);
    req->ptype = htons(ETH_P_IP);
    req->hlen = ETH_ALEN;
    req->plen = 4;
    req->op = htons(1);
    memcpy(req->sha, svi->mac, ETH_ALEN);
    req->spa = htonl(svi->ip);
    memset(req->tha, 0, ETH_ALEN);
    req->tpa = htonl(target);

    l2_send_vlan(vid, out, 14 + sizeof(struct arp_hdr));
}

/*
 * Provided: dispatch one frame to ARP or IPv4. Return true when the frame was
 * consumed by L3 and must not be bridged.
 */
bool switch_dispatch(struct br_frame *f)
{
    uint16_t type;

    if (f->len < 14)
        return false;

    type = (uint16_t)(((uint16_t)f->data[12] << 8) | f->data[13]);

    if (type == ETH_P_ARP)
        return arp_handle(f);

    if (type == ETH_P_IP)
        return l3_handle_frame(f);

    return false;
}

/*
 * Provided: IPv4 frames addressed to this VLAN's SVI enter L3.
 * A packet addressed to the SVI's own IP is consumed here; this exercise has
 * no local IP stack, so it is not routed.
 */
bool l3_handle_frame(struct br_frame *f)
{
    const struct svi *svi;

    if (f->len < 14)
        return false;

    svi = l3_svi_for_vid(f->vid);
    if (svi == NULL || memcmp(f->dst, svi->mac, ETH_ALEN) != 0)
        return false;

    if (f->len >= 14 + sizeof(struct ipv4_hdr)) {
        const struct ipv4_hdr *ip = (const struct ipv4_hdr *)(f->data + 14);
        if (ntohl(ip->dst) == svi->ip)
            return true;
    }

    l3_forward(f);
    return true;
}

/*
 * Provided: a sender is on-link when it falls inside the VLAN's SVI prefix.
 * This filters obviously invalid addresses; it is not anti-spoofing.
 */
static bool __attribute__((unused)) spa_on_link(uint16_t vid, uint32_t ip)
{
    const struct svi *svi = l3_svi_for_vid(vid);

    if (svi == NULL)
        return false;
    return (ip & svi->mask) == (svi->ip & svi->mask);
}

/*
 * TODO: handle one ARP frame.
 * - Learn the sender only when spa is non-zero and spa_on_link(f->vid, spa)
 *   says it belongs to the VLAN's SVI prefix.
 *   neighbor_update(f->vid, spa, req->sha).
 * - Request (op 1) for this VLAN's SVI IP: call arp_reply(), then return false
 *   so the request is still flooded inside the VLAN.
 * - Reply (op 2) addressed to the SVI MAC: return true, it is consumed.
 * - Everything else: return false.
 * Also check hlen == ETH_ALEN and plen == 4 before reading the addresses.
 * See RFC 826 and net/ipv4/arp.c:arp_process().
 */
bool arp_handle(struct br_frame *f)
{
    (void)f;
    return false;
}

/*
 * TODO: longest-prefix match over br_routes[].
 * Return the route whose mask matches dst and has the most bits set, or NULL.
 * See net/ipv4/fib_trie.c.
 */
const struct route *l3_route_lookup(uint32_t dst)
{
    (void)dst;
    return NULL;
}

/*
 * TODO: resolve `ip` in one VLAN.
 * - neighbor_lookup(vid, ip): hit -> copy the MAC into mac_out, return true.
 * - miss -> call arp_request(vid, ip) and return false; the frame is dropped.
 *   The host's next Echo Request succeeds after the ARP reply.
 */
bool arp_resolve(uint16_t vid, uint32_t ip, uint8_t *mac_out)
{
    (void)vid;
    (void)ip;
    (void)mac_out;
    return false;
}

/*
 * TODO: RFC 1071 one's-complement checksum over the IPv4 header.
 * The header length is (ver_ihl & 0x0f) * 4 bytes; `checksum` must already be 0.
 */
uint16_t l3_checksum(const struct ipv4_hdr *hdr)
{
    (void)hdr;
    return 0;
}

/*
 * TODO: forward one IPv4 packet.
 * 1) Parse the header; drop if the version is not 4 or IHL < 5.
 * 2) Drop if total_len < IHL*4 or the captured frame is shorter.
 *    Trim f->len to 14 + total_len so Ethernet padding is not forwarded.
 * 3) l3_route_lookup(dst); no route -> drop.
 * 4) ttl <= 1 -> drop.
 * 5) arp_resolve(route->vid, dst, dst_mac); miss -> drop.
 * 6) ttl--, checksum = 0, checksum = htons(l3_checksum(ip)).
 * 7) Ethernet dst = dst_mac, src = SVI MAC of the egress VLAN.
 * 8) l2_emit(route->vid, f->data, f->len, dst_mac).
 * See net/ipv4/ip_forward.c and net/ipv4/ip_output.c.
 */
void l3_forward(struct br_frame *f)
{
    (void)f;
}
