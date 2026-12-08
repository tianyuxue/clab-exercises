// I AM NOT DONE
#include <arpa/inet.h>
#include <string.h>

#include "br_l3.h"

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

    br_send_port(f->in, f->vid, out, 14 + sizeof(struct arp_hdr));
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
    const struct svi *svi = svi_for_vid(vid);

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

    br_send_vlan(vid, out, 14 + sizeof(struct arp_hdr));
}

/*
 * Provided: dispatch one frame to ARP or IPv4. Return true when the frame was
 * consumed by L3 and must not be bridged.
 */
bool l3_handle_frame(struct br_frame *f)
{
    uint16_t type;
    const struct svi *svi;

    if (f->len < 14)
        return false;

    type = (uint16_t)(((uint16_t)f->data[12] << 8) | f->data[13]);

    if (type == ETH_P_ARP)
        return arp_handle(f);

    if (type != ETH_P_IP)
        return false;

    svi = svi_for_vid(f->vid);
    if (svi == NULL || memcmp(f->dst, svi->mac, ETH_ALEN) != 0)
        return false;

    /* No local IP stack in this exercise: a packet addressed to the SVI's
     * own IP is consumed here instead of being routed. */
    if (f->len >= 14 + sizeof(struct ipv4_hdr)) {
        const struct ipv4_hdr *ip = (const struct ipv4_hdr *)(f->data + 14);
        if (ntohl(ip->dst) == svi->ip)
            return true;
    }

    l3_forward(f);
    return true;
}

/* Learning is limited to senders inside the VLAN's connected prefixes.
 * This filters obviously invalid addresses; it is not anti-spoofing. */
static bool __attribute__((unused)) spa_on_link(uint16_t vid, uint32_t ip)
{
    int i;

    for (i = 0; i < br_nroutes; i++) {
        if (!br_routes[i].used || br_routes[i].vid != vid)
            continue;
        if ((ip & br_routes[i].mask) == br_routes[i].network)
            return true;
    }
    return false;
}

/*
 * TODO: handle one ARP frame.
 * - Learn the sender only when spa is non-zero and spa_on_link(f->vid, spa)
 *   says it belongs to one of the VLAN's connected prefixes.
 *   neighbor_update(f->vid, spa, req->sha).
 * - Request (op 1) for this VLAN's SVI IP: call arp_reply(), then return false
 *   so the request is still flooded inside the VLAN.
 * - Reply (op 2) addressed to the SVI MAC: return true, it is consumed.
 * - Everything else: return false.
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
const struct route *route_lookup(uint32_t dst)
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
uint16_t ipv4_checksum(const struct ipv4_hdr *hdr)
{
    (void)hdr;
    return 0;
}

/*
 * TODO: forward one IPv4 packet.
 * 1) Parse the header; drop if the version is not 4.
 * 2) route_lookup(dst); no route -> drop.
 * 3) ttl <= 1 -> drop.
 * 4) arp_resolve(route->vid, dst, dst_mac); miss -> drop.
 * 5) ttl--, checksum = 0, checksum = htons(ipv4_checksum(ip)).
 * 6) Ethernet dst = dst_mac, src = SVI MAC of the egress VLAN.
 * 7) br_emit(route->vid, f->data, f->len, dst_mac).
 * See net/ipv4/ip_forward.c and net/ipv4/ip_output.c.
 */
void l3_forward(struct br_frame *f)
{
    (void)f;
}
