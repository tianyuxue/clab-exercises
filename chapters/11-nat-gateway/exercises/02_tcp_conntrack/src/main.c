#include "br_private.h"
#include "conntrack.h"
#include "l3.h"
#include "trace.h"

#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define FRAME_MAX 2048
#define ETH_HLEN 14
#define VLAN_HLEN 4
#define VLAN_VID_MASK 0x0fff

#ifndef ETH_P_8021Q
#define ETH_P_8021Q 0x8100
#endif

#ifndef SOL_PACKET
#define SOL_PACKET 263
#endif

#ifndef TP_STATUS_VLAN_VALID
#define TP_STATUS_VLAN_VALID (1 << 4)
#endif

struct br_port br_ports[BR_MAX_PORTS] = {
    { .name = "eth1", .pvid = 10, .vlans = {{10, false}}, .n_vlans = 1 },
    { .name = "eth2", .pvid = 10, .vlans = {{10, false}}, .n_vlans = 1 },
    { .name = "eth3", .pvid = 30, .vlans = {{30, false}}, .n_vlans = 1 },
    { .name = "eth4", .pvid = 20, .vlans = {{20, false}}, .n_vlans = 1 },
};

int br_nports = 4;

/* @view br_svis */
const struct svi br_svis[] = {
    { .vid = 10, .ip = 0xc0a80afe, .mask = 0xffffff00,
      .mac = {0x02, 0x00, 0x00, 0x00, 0xfe, 0x10}, .zone = NAT_ZONE_LAN },
    { .vid = 20, .ip = 0xc0a814fe, .mask = 0xffffff00,
      .mac = {0x02, 0x00, 0x00, 0x00, 0xfe, 0x20}, .zone = NAT_ZONE_LAN },
    { .vid = 30, .ip = 0xcb007101, .mask = 0xffffff00,
      .mac = {0x02, 0x00, 0x00, 0x00, 0xfe, 0x30}, .zone = NAT_ZONE_WAN },
};
/* @endview */
const int br_nsvis = 3;

struct route br_routes[BR_MAX_ROUTES];
int br_nroutes;

struct neighbor neighbor_table[BR_MAX_NEIGH];

static uint32_t next_trace_id;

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

static int open_port(struct br_port *p)
{
    struct sockaddr_ll sll;
    struct packet_mreq mreq;
    int fd;

    fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (fd < 0)
        return -1;

    p->ifindex = (int)if_nametoindex(p->name);
    if (p->ifindex == 0) {
        close(fd);
        return -1;
    }

    memset(&sll, 0, sizeof(sll));
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    sll.sll_ifindex = p->ifindex;
    if (bind(fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) {
        close(fd);
        return -1;
    }

    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = p->ifindex;
    mreq.mr_type = PACKET_MR_PROMISC;
    if (setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP,
                   &mreq, sizeof(mreq)) < 0) {
        close(fd);
        return -1;
    }

    {
        int one = 1;

        if (setsockopt(fd, SOL_PACKET, PACKET_AUXDATA,
                       &one, sizeof(one)) < 0) {
            close(fd);
            return -1;
        }
    }

    p->fd = fd;
    return 0;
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

/*
 * veth pairs often strip the 802.1Q header and report it through
 * PACKET_AUXDATA instead. Rebuild the header so the rest of the switch sees
 * exactly the same frame shape as on an interface without VLAN offload.
 */
static size_t restore_vlan_tag(uint8_t *frame, size_t len, uint16_t vid)
{
    if (len < 12 || len + VLAN_HLEN > FRAME_MAX)
        return len;

    memmove(frame + 16, frame + 12, len - 12);
    frame[12] = 0x81;
    frame[13] = 0x00;
    frame[14] = (uint8_t)((vid >> 8) & 0x0f);
    frame[15] = (uint8_t)(vid & 0xff);
    return len + VLAN_HLEN;
}

static ssize_t recv_packet(struct br_port *p, uint8_t *buf, size_t cap)
{
    union {
        struct cmsghdr align;
        uint8_t data[CMSG_SPACE(sizeof(struct tpacket_auxdata))];
    } cbuf;
    struct iovec iov;
    struct msghdr msg;
    struct cmsghdr *cmsg;
    ssize_t got;

    iov.iov_base = buf;
    iov.iov_len = cap;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf.data;
    msg.msg_controllen = sizeof(cbuf.data);

    got = recvmsg(p->fd, &msg, 0);
    if (got <= 0)
        return got;

    if (msg.msg_flags & MSG_TRUNC)
        return -1;

    /* Already tagged: nothing to reconstruct. */
    if (got >= ETH_HLEN + VLAN_HLEN &&
        buf[12] == 0x81 && buf[13] == 0x00)
        return got;

    for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL;
         cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_PACKET ||
            cmsg->cmsg_type != PACKET_AUXDATA)
            continue;

        {
            struct tpacket_auxdata aux;

            memcpy(&aux, CMSG_DATA(cmsg), sizeof(aux));
            if ((aux.tp_status & TP_STATUS_VLAN_VALID) ||
                aux.tp_vlan_tci != 0) {
                uint16_t vid = aux.tp_vlan_tci & VLAN_VID_MASK;

                if (vid != 0)
                    got = (ssize_t)restore_vlan_tag(buf, (size_t)got, vid);
            }
        }
        break;
    }

    return got;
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

int main(int argc, char **argv)
{
    struct pollfd pfds[BR_MAX_PORTS];
    const char *trace_path = NULL;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc)
            trace_path = argv[++i];
    }
    if (trace_path != NULL)
        trace_open(trace_path);

    l3_init();
    ct_init();
    nat_init();

    setvbuf(stderr, NULL, _IONBF, 0);

    for (i = 0; i < br_nports; i++) {
        if (open_port(&br_ports[i]) < 0) {
            fprintf(stderr, "nat-gateway: cannot open %s: %s\n",
                    br_ports[i].name, strerror(errno));
            trace_close();
            return 1;
        }
        pfds[i].fd = br_ports[i].fd;
        pfds[i].events = POLLIN;
        pfds[i].revents = 0;
    }

    fprintf(stderr, "nat-gateway: eth1 access 10; eth2 access 10; "
                    "eth3 access 30; eth4 access 20\n");

    for (;;) {
        int n;

        l2_fdb_age();
        ct_expire(now_ms());
        n = poll(pfds, (nfds_t)br_nports, 1000);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            return 1;
        }
        if (n == 0)
            continue;

        for (i = 0; i < br_nports; i++) {
            uint8_t buf[FRAME_MAX];
            ssize_t got;

            if (!(pfds[i].revents & POLLIN))
                continue;

            got = recv_packet(&br_ports[i], buf, sizeof(buf));
            if (got > 0) {
                struct br_frame f;

                /* @view l2_pipeline */
                if (l2_ingress(&br_ports[i], buf, (size_t)got, &f)) {
                    l2_learn(f.id, f.in, f.src, f.vid);
                    if (!switch_dispatch(&f))
                        l2_forward(&f);
                }
                /* @endview */
            }
        }
    }
}
