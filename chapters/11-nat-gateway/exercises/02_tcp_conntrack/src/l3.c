#include <arpa/inet.h>
#include <string.h>

#include "l3.h"
#include "trace.h"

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


/* @view l3_init */
void l3_init(void)
{
    int i;

    /* @step svi-route */
    br_nroutes = 0;
    for (i = 0; i < br_nsvis; i++) {
        struct route *route = &br_routes[br_nroutes++];

        route->network = br_svis[i].ip & br_svis[i].mask;
        route->mask = br_svis[i].mask;
        route->vid = br_svis[i].vid;
        route->used = 1;
    }
}
/* @endview */

/* @step arp-handle */
static bool arp_reply(struct br_frame *f, const struct arp_hdr *req,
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

    trace_event("arp_reply", "arp-handle");
    trace_field_int("id", (long long)f->id);
    trace_field_str("port", f->in->name);
    trace_field_int("vid", (long long)f->vid);
    trace_field_int("ip", (long long)svi->ip);
    trace_commit();
    return true;
}

static void arp_request(uint16_t vid, uint32_t target)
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

    trace_event("arp_request", "arp-handle");
    trace_field_int("vid", (long long)vid);
    trace_field_int("target", (long long)target);
    trace_commit();
}

/* Learning is limited to senders inside the VLAN's SVI prefix. This filters
 * obviously invalid addresses; it is not anti-spoofing. */
static bool spa_on_link(uint16_t vid, uint32_t ip)
{
    const struct svi *svi = l3_svi_for_vid(vid);

    if (svi == NULL)
        return false;
    return (ip & svi->mask) == (svi->ip & svi->mask);
}

/* @view arp_handle */
bool arp_handle(struct br_frame *f)
{
    struct arp_hdr *req;
    const struct svi *svi;
    uint16_t op;
    uint32_t spa;
    uint32_t tpa;

    if (f->len < 14 + sizeof(struct arp_hdr))
        return false;

    req = (struct arp_hdr *)(f->data + 14);
    if (ntohs(req->htype) != 1 || ntohs(req->ptype) != ETH_P_IP ||
        req->hlen != ETH_ALEN || req->plen != 4)
        return false;

    op = ntohs(req->op);
    spa = ntohl(req->spa);
    tpa = ntohl(req->tpa);
    svi = l3_svi_for_vid(f->vid);

    /* @step arp-learn */
    if (spa != 0 && spa_on_link(f->vid, spa))
        neighbor_update(f->vid, spa, req->sha);

    /* @step arp-reply */
    if (op == 1 && svi != NULL && tpa == svi->ip) {
        trace_event("arp_request", "arp-handle");
        trace_field_int("id", (long long)f->id);
        trace_field_int("vid", (long long)f->vid);
        trace_field_int("target", (long long)tpa);
        trace_field_bool("is_svi", true);
        trace_commit();
        arp_reply(f, req, svi);
        return false; /* keep flooding the request inside the VLAN */
    }

    /* @step arp-consume */
    if (op == 2 && svi != NULL && memcmp(f->dst, svi->mac, ETH_ALEN) == 0)
        return true; /* consumed: the reply was for the SVI */

    return false;
}
/* @endview */

/* @view switch_dispatch */
bool switch_dispatch(struct br_frame *f)
{
    uint16_t type;

    if (f->len < 14)
        return false;

    type = (uint16_t)(((uint16_t)f->data[12] << 8) | f->data[13]);

    trace_event("dispatch", "switch");
    trace_field_int("id", (long long)f->id);
    trace_field_int("type", (long long)type);
    trace_commit();

    /* @step dispatch-arp */
    if (type == ETH_P_ARP)
        return arp_handle(f);

    /* @step dispatch-ipv4 */
    if (type == ETH_P_IP)
        return l3_handle_frame(f);

    return false;
}
/* @endview */

/* @view l3_handle_frame */
bool l3_handle_frame(struct br_frame *f)
{
    const struct svi *svi;
    const struct ipv4_hdr *ip = NULL;

    if (f->len < 14)
        return false;

    /* @step svi-mac */
    svi = l3_svi_for_vid(f->vid);
    if (svi == NULL || memcmp(f->dst, svi->mac, ETH_ALEN) != 0)
        return false;

    if (f->len >= 14 + sizeof(struct ipv4_hdr))
        ip = (const struct ipv4_hdr *)(f->data + 14);

    if (svi->zone == NAT_ZONE_WAN) {
        /*
         * WAN ingress: reverse NAT must run before the local-address check
         * and route lookup. A reply's destination IP is the WAN SVI address
         * until nat_inbound() restores it to the LAN host address.
         */
        if (!nat_inbound(f)) {
            /* WAN -> gateway itself: consumed (no local IP stack). */
            if (ip != NULL && ntohl(ip->dst) == svi->ip)
                return true;
            /* WAN -> other without a reverse mapping: drop, never SNAT. */
            if (ip != NULL) {
                trace_event("nat_drop", "nat-inbound");
                trace_field_int("id", (long long)f->id);
                trace_field_str("dir", "in");
                trace_field_str("reason", "no_mapping");
                trace_commit();
            }
            return true;
        }
    } else {
        /* No local IP stack in this exercise: a packet addressed to the SVI's
         * own IP is consumed here instead of being routed. */
        /* @step local-ip */
        if (ip != NULL && ntohl(ip->dst) == svi->ip)
            return true;
    }

    /* @step l3-ingress */
    trace_event("l3_ingress", "l3-handle");
    trace_field_int("id", (long long)f->id);
    trace_field_int("vid", (long long)f->vid);
    trace_commit();
    l3_forward(f);
    return true;
}
/* @endview */

/* @view route_lookup */
const struct route *l3_route_lookup(uint32_t dst)
{
    const struct route *best = NULL;
    int best_prefix = -1;
    int i;

    /* @step lpm */
    for (i = 0; i < br_nroutes; i++) {
        const struct route *route = &br_routes[i];
        int prefix;

        if (!route->used)
            continue;
        if ((dst & route->mask) != route->network)
            continue;
        prefix = __builtin_popcount(route->mask);
        if (prefix > best_prefix) {
            best = route;
            best_prefix = prefix;
        }
    }
    return best;
}
/* @endview */

/* @view arp_resolve */
bool arp_resolve(uint16_t vid, uint32_t ip, uint8_t *mac_out)
{
    const uint8_t *mac = neighbor_lookup(vid, ip);

    trace_event("arp_resolve", "arp-handle");
    trace_field_int("vid", (long long)vid);
    trace_field_int("ip", (long long)ip);
    trace_field_bool("hit", mac != NULL);
    trace_commit();

    /* @step neighbor-hit */
    if (mac != NULL) {
        memcpy(mac_out, mac, ETH_ALEN);
        return true;
    }

    /* @step arp-request */
    arp_request(vid, ip);
    return false; /* drop; the host's next Echo Request succeeds after the reply */
}
/* @endview */

/* @view l3_checksum */
uint16_t l3_checksum(const struct ipv4_hdr *hdr)
{
    const uint8_t *bytes = (const uint8_t *)hdr;
    int len = (hdr->ver_ihl & 0x0f) * 4;
    uint32_t sum = 0;
    int i;

    for (i = 0; i < len; i += 2)
        sum += ((uint32_t)bytes[i] << 8) | bytes[i + 1];
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}
/* @endview */

/* @view l3_forward */
void l3_forward(struct br_frame *f)
{
    struct ipv4_hdr *ip;
    const struct route *route;
    const struct svi *in_svi;
    const struct svi *out_svi;
    enum nat_zone in_zone;
    enum nat_zone out_zone;
    uint8_t dst_mac[ETH_ALEN];
    uint32_t dst;
    uint8_t ttl_in;
    uint8_t ihl;
    uint16_t total_len;

    if (f->len < 14 + sizeof(struct ipv4_hdr))
        return;

    ip = (struct ipv4_hdr *)(f->data + 14);
    if ((ip->ver_ihl >> 4) != 4)
        return;

    ihl = ip->ver_ihl & 0x0f;
    total_len = ntohs(ip->total_len);
    if (ihl < 5 || total_len < (uint16_t)(ihl * 4))
        return;
    if (f->len < (size_t)(14 + total_len))
        return;

    /* Drop Ethernet padding: forward exactly the IP packet. */
    f->len = 14 + total_len;

    dst = ntohl(ip->dst);
    /* @step route */
    route = l3_route_lookup(dst);

    trace_event("route_lookup", "route-lookup");
    trace_field_int("id", (long long)f->id);
    trace_field_int("dst", (long long)dst);
    trace_field_bool("hit", route != NULL);
    if (route != NULL)
        trace_field_int("vid", (long long)route->vid);
    trace_commit();

    if (route == NULL) {
        trace_event("l3_drop", "l3-forward");
        trace_field_int("id", (long long)f->id);
        trace_field_str("reason", "no_route");
        trace_commit();
        return;
    }

    in_svi = l3_svi_for_vid(f->vid);
    out_svi = l3_svi_for_vid(route->vid);
    if (in_svi == NULL || out_svi == NULL)
        return;
    in_zone = in_svi->zone;
    out_zone = out_svi->zone;

    /* @step ttl */
    if (ip->ttl <= 1) {
        trace_event("l3_drop", "l3-forward");
        trace_field_int("id", (long long)f->id);
        trace_field_str("reason", "ttl_expired");
        trace_commit();
        return;
    }

    /* LAN -> WAN: outbound SNAT happens after route/TTL checks and before the
     * final IPv4 header checksum, ARP resolution and L2 rewrite. */
    if (in_zone == NAT_ZONE_LAN && out_zone == NAT_ZONE_WAN) {
        if (!nat_outbound(f, in_zone, out_zone))
            return;
    }

    /* @step rewrite */
    ttl_in = ip->ttl;
    ip->ttl = (uint8_t)(ip->ttl - 1);
    ip->checksum = 0;
    ip->checksum = htons(l3_checksum(ip));

    /* @step resolve */
    if (!arp_resolve(route->vid, dst, dst_mac))
        return;

    memcpy(f->data, dst_mac, ETH_ALEN);
    memcpy(f->data + 6, out_svi->mac, ETH_ALEN);

    trace_event("l3_forward", "l3-forward");
    trace_field_int("id", (long long)f->id);
    trace_field_int("in_vid", (long long)f->vid);
    trace_field_int("out_vid", (long long)route->vid);
    trace_field_int("ttl_in", (long long)ttl_in);
    trace_field_int("ttl_out", (long long)ip->ttl);
    trace_commit();

    /* @step emit */
    l2_emit(route->vid, f->data, f->len, dst_mac);
}
/* @endview */
