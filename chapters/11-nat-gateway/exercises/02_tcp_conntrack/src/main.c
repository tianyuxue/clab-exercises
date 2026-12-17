#include "l2.h"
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
