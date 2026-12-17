#include "l2.h"
#include "trace.h"

#include <errno.h>
#include <linux/if_packet.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#define FRAME_MAX 2048
#define ETH_HLEN 14
#define VLAN_HLEN 4
#define VLAN_VID_MASK 0x0fff

static uint32_t next_trace_id;
struct fdb_entry br_fdb[BR_FDB_SIZE];

static void fmt_mac(char *buf, size_t n, const uint8_t *mac);

static int mac_equal(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, ETH_ALEN) == 0;
}

static int mac_is_zero(const uint8_t *mac)
{
    static const uint8_t zero[ETH_ALEN] = {0};

    return memcmp(mac, zero, ETH_ALEN) == 0;
}

/*
 * Learn the source MAC on its ingress port.
 * Key: (MAC, VID) - the same MAC in two VLANs is two separate entries.
 * Existing entry: refresh its port and last_seen_ms (MAC move).
 * Table full: evict the oldest entry.
 * Returns 1 when a new entry was inserted, 0 when an entry was refreshed.
 * trace_id only correlates trace events of one packet; the FDB logic itself
 * does not need it.
 * Linux: br_fdb_update() in net/bridge/br_fdb.c.
 */
int l2_learn(uint32_t trace_id, struct br_port *p, const uint8_t *mac,
             uint16_t vid)
{
    uint64_t now = now_ms();
    int free_slot = -1;
    int oldest = -1;
    int is_new = 0;
    char text[18];
    int i;

    /* A multicast or all-zero source is not a valid host MAC. */
    if ((mac[0] & 0x01) != 0 || mac_is_zero(mac))
        return 0;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (br_fdb[i].used && br_fdb[i].vid == vid &&
            mac_equal(br_fdb[i].mac, mac)) {
            br_fdb[i].port = (int)(p - br_ports);
            br_fdb[i].last_seen_ms = now;
            goto out;
        }
        if (!br_fdb[i].used && free_slot < 0)
            free_slot = i;
        if (br_fdb[i].used &&
            (oldest < 0 ||
             br_fdb[i].last_seen_ms < br_fdb[oldest].last_seen_ms))
            oldest = i;
    }

    if (free_slot < 0)
        free_slot = oldest;
    if (free_slot < 0)
        goto out;

    memset(&br_fdb[free_slot], 0, sizeof(br_fdb[free_slot]));
    memcpy(br_fdb[free_slot].mac, mac, ETH_ALEN);
    br_fdb[free_slot].vid = vid;
    br_fdb[free_slot].port = (int)(p - br_ports);
    br_fdb[free_slot].last_seen_ms = now;
    br_fdb[free_slot].used = 1;
    is_new = 1;

out:
    fmt_mac(text, sizeof(text), mac);
    trace_event("fdb_learn", "fdb-update");
    trace_field_int("id", (long long)trace_id);
    trace_field_str("mac", text);
    trace_field_int("vid", (long long)vid);
    trace_field_str("port", p->name);
    trace_field_bool("is_new", is_new != 0);
    trace_commit();
    return is_new;
}

/*
 * Look up a destination MAC in one VLAN.
 * Return the port learned for exactly (mac, vid), or NULL if unknown.
 * trace_id only correlates trace events of one packet; the lookup itself does
 * not need it.
 * See net/bridge/br_fdb.c:br_fdb_find_rcu().
 */
struct br_port *l2_fdb_lookup(uint32_t trace_id, const uint8_t *mac,
                              uint16_t vid)
{
    struct br_port *out = NULL;
    char text[18];
    int i;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (!br_fdb[i].used || br_fdb[i].vid != vid)
            continue;
        if (!mac_equal(br_fdb[i].mac, mac))
            continue;
        if (br_fdb[i].port < 0 || br_fdb[i].port >= br_nports)
            break;
        out = &br_ports[br_fdb[i].port];
        break;
    }

    fmt_mac(text, sizeof(text), mac);
    trace_event("fdb_lookup", "fdb-lookup");
    trace_field_int("id", (long long)trace_id);
    trace_field_str("mac", text);
    trace_field_int("vid", (long long)vid);
    trace_field_bool("hit", out != NULL);
    if (out != NULL)
        trace_field_str("port", out->name);
    trace_commit();
    return out;
}

static uint32_t br_next_id(void)
{
    return ++next_trace_id;
}

static void fmt_mac(char *buf, size_t n, const uint8_t *mac)
{
    snprintf(buf, n, "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

uint64_t now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}

/*
 * The L3 path calls this only after l2_learn() has run once in the main loop.
 * 1) broadcast/multicast destination -> l2_flood();
 * 2) known unicast -> l2_forward_port(dst_port);
 * 3) unknown unicast -> l2_flood().
 * Never send the frame back out of its ingress port.
 * Linux: br_handle_frame_finish().
 */
/* @view l2_forward */
void l2_forward(struct br_frame *f)
{
    struct br_port *to;

    if (f == NULL || f->in == NULL)
        return;

    if (f->dst[0] & 0x01) {
        /* @step flood */
        l2_flood(f, f->vid);
        return;
    }

    /* @step fdb-lookup */
    to = l2_fdb_lookup(f->id, f->dst, f->vid);
    if (to == NULL) {
        l2_flood(f, f->vid);
        return;
    }

    /* Do not send a known unicast back out of its ingress port. */
    if (to == f->in)
        return;

    /* @step forward-port */
    l2_forward_port(to, f);
}
/* @endview */

/*
 * Flood to every port in this frame's VLAN except the ingress port.
 * port_in_vlan(p, vid) tells you membership; skipping it leaks traffic into
 * other VLANs. l2_forward_port() intentionally does not check membership for you.
 * Linux: br_flood() in net/bridge/br_forward.c.
 */
/* @view l2_flood */
void l2_flood(struct br_frame *f, uint16_t vid)
{
    int i;

    if (f == NULL)
        return;

    for (i = 0; i < br_nports; i++) {
        struct br_port *p = &br_ports[i];

        if (p == f->in)
            continue;
        if (!port_in_vlan(p, vid))
            continue;
        l2_forward_port(p, f);
    }
}
/* @endview */

bool port_in_vlan(const struct br_port *p, uint16_t vid)
{
    int i;

    for (i = 0; i < p->n_vlans; i++) {
        if (p->vlans[i].vid == vid)
            return true;
    }
    return false;
}

bool port_vlan_tagged(const struct br_port *p, uint16_t vid)
{
    int i;

    for (i = 0; i < p->n_vlans; i++) {
        if (p->vlans[i].vid == vid)
            return p->vlans[i].egress_tagged;
    }
    return false;
}

void l2_fdb_age(void)
{
    uint64_t now = now_ms();
    int i;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (br_fdb[i].used &&
            now - br_fdb[i].last_seen_ms > BR_FDB_AGING_MS)
            br_fdb[i].used = 0;
    }
}

static void port_send(struct br_port *p, const uint8_t *data, size_t len,
                      uint16_t vid, uint32_t id)
{
    uint8_t out[FRAME_MAX];
    struct sockaddr_ll sll;
    const uint8_t *frame = data;
    size_t frame_len = len;
    bool tagged;

    if (len < ETH_HLEN)
        return;

    /*
     * The port's member table decides this: a VID marked tagged leaves with
     * an 802.1Q header, an untagged VID leaves without one.
     */
    /* @step port-send */
    tagged = port_vlan_tagged(p, vid);
    if (tagged) {
        if (len + VLAN_HLEN > sizeof(out)) {
            fprintf(stderr, "nat-gateway: frame too large to tag on %s (%zu bytes)\n",
                    p->name, len);
            return;
        }
        memcpy(out, data, 12);
        out[12] = 0x81;
        out[13] = 0x00;
        out[14] = (uint8_t)((vid >> 8) & 0x0f);
        out[15] = (uint8_t)(vid & 0xff);
        memcpy(out + 16, data + 12, len - 12);
        frame = out;
        frame_len = len + VLAN_HLEN;
    }

    trace_event("tx", "port-send");
    trace_field_int("id", (long long)id);
    trace_field_str("port", p->name);
    trace_field_int("vid", (long long)vid);
    trace_field_bool("tagged", tagged);
    trace_commit();

    memset(&sll, 0, sizeof(sll));
    sll.sll_family = AF_PACKET;
    sll.sll_ifindex = p->ifindex;
    sll.sll_halen = ETH_ALEN;
    memcpy(sll.sll_addr, data, ETH_ALEN);

    if (sendto(p->fd, frame, frame_len, 0,
               (struct sockaddr *)&sll, sizeof(sll)) < 0) {
        trace_event("tx_error", "port-send");
        trace_field_int("id", (long long)id);
        trace_field_str("port", p->name);
        trace_field_int("errno", errno);
        trace_commit();
        perror("sendto");
    }
}

void l2_forward_port(struct br_port *to, struct br_frame *f)
{
    if (to == NULL || f == NULL)
        return;

    trace_event("forward", "br-forward");
    trace_field_int("id", (long long)f->id);
    trace_field_str("port", to->name);
    if (f->in != NULL)
        trace_field_str("from", f->in->name);
    trace_field_int("vid", (long long)f->vid);
    trace_commit();

    l2_egress(f, to);
}

void l2_egress(struct br_frame *f, struct br_port *out)
{
    if (f == NULL || out == NULL)
        return;

    /* @step egress-filter */
    if (!port_in_vlan(out, f->vid)) {
        trace_event("egress_drop", "egress-filter");
        trace_field_int("id", (long long)f->id);
        trace_field_str("port", out->name);
        trace_field_int("vid", (long long)f->vid);
        trace_field_str("reason", "egress_not_member");
        trace_commit();
        return;
    }

    port_send(out, f->data, f->len, f->vid, f->id);
}

void l2_send_port(struct br_port *p, uint16_t vid, const uint8_t *data,
                  size_t len)
{
    if (p != NULL)
        port_send(p, data, len, vid, br_next_id());
}

void l2_send_vlan(uint16_t vid, const uint8_t *data, size_t len)
{
    int i;

    for (i = 0; i < br_nports; i++) {
        if (port_in_vlan(&br_ports[i], vid))
            l2_send_port(&br_ports[i], vid, data, len);
    }
}

void l2_emit(uint16_t vid, const uint8_t *data, size_t len,
             const uint8_t *dst_mac)
{
    uint32_t id = br_next_id();
    struct br_port *out = l2_fdb_lookup(id, dst_mac, vid);
    struct br_frame f = {
        .data = (uint8_t *)data,
        .len = len,
        .vid = vid,
        .id = id,
    };

    if (out != NULL)
        l2_egress(&f, out);
    else
        l2_send_vlan(vid, data, len);
}

/* @view l2_ingress_parse */
bool l2_ingress(struct br_port *in, uint8_t *frame, size_t len,
                struct br_frame *f)
{
    uint16_t vid;
    uint32_t id;
    char smac[18];
    char dmac[18];
    bool tagged;

    if (len < ETH_HLEN)
        return false;

    id = ++next_trace_id;
    /* @step receive */
    tagged = frame[12] == 0x81 && frame[13] == 0x00;
/* @endview */

    fmt_mac(smac, sizeof(smac), frame + 6);
    fmt_mac(dmac, sizeof(dmac), frame);

    trace_event("rx", "receive");
    trace_field_int("id", (long long)id);
    trace_field_str("port", in->name);
    trace_field_int("len", (long long)len);
    trace_field_str("src", smac);
    trace_field_str("dst", dmac);
    trace_field_bool("tagged", tagged);
    trace_commit();

    if (tagged && len < ETH_HLEN + VLAN_HLEN) {
        trace_event("drop", "vlan-classify");
        trace_field_int("id", (long long)id);
        trace_field_str("port", in->name);
        trace_field_str("reason", "too_short");
        trace_commit();
        return false;
    }

/* @view l2_ingress_vlan */
    /*
     * Admission rules, matching Linux bridge VLAN filtering:
     * - tagged frame: its VID must be a member of the ingress port;
     * - untagged frame: the ingress port's PVID is used, and a trunk with
     *   pvid 0 drops it (there is no native VLAN on this trunk).
     * An access port therefore accepts a tagged frame only for its own VLAN.
     */
    /* @step vlan-classify */
    if (tagged) {
        uint16_t tci = (uint16_t)(((uint16_t)frame[14] << 8) | frame[15]);

        vid = tci & VLAN_VID_MASK;
        if (vid == 0 || vid == VLAN_VID_MASK) {
            trace_event("drop", "vlan-classify");
            trace_field_int("id", (long long)id);
            trace_field_str("port", in->name);
            trace_field_str("reason", "invalid_vid");
            trace_commit();
            return false;
        }
        if (!port_in_vlan(in, vid)) {
            trace_event("drop", "vlan-classify");
            trace_field_int("id", (long long)id);
            trace_field_str("port", in->name);
            trace_field_str("reason", "vlan_not_member");
            trace_commit();
            return false;
        }

        /* Strip the 802.1Q header; the switch forwards plain Ethernet. */
        memmove(frame + 12, frame + 16, len - 16);
        len -= VLAN_HLEN;
    } else {
        vid = in->pvid;
        if (vid == 0 || vid == VLAN_VID_MASK) {
            trace_event("drop", "vlan-classify");
            trace_field_int("id", (long long)id);
            trace_field_str("port", in->name);
            trace_field_str("reason", "no_pvid");
            trace_commit();
            return false;
        }
        if (!port_in_vlan(in, vid)) {
            trace_event("drop", "vlan-classify");
            trace_field_int("id", (long long)id);
            trace_field_str("port", in->name);
            trace_field_str("reason", "vlan_not_member");
            trace_commit();
            return false;
        }
    }
/* @endview */

    trace_event("vlan", "vlan-classify");
    trace_field_int("id", (long long)id);
    trace_field_str("port", in->name);
    trace_field_int("vid", (long long)vid);
    trace_field_bool("tagged", tagged);
    trace_field_int("pvid", (long long)in->pvid);
    trace_commit();

    if (len < ETH_HLEN)
        return false;

    f->in = in;
    f->data = frame;
    f->len = len;
    f->src = frame + 6;
    f->dst = frame;
    f->vid = vid;
    f->id = id;

    return true;
}
