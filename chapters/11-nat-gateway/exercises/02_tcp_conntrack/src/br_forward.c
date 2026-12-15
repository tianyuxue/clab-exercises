#include "br_private.h"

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
