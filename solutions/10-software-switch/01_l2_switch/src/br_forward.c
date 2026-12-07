#include "br_private.h"

/*
 * Implement the forwarding decision.
 * 1) learn the source on the ingress port;
 * 2) broadcast/multicast destination -> br_flood();
 * 3) known unicast -> br_forward(dst_port);
 * 4) unknown unicast -> br_flood().
 * Never send the frame back out of its ingress port.
 * See net/bridge/br_input.c:br_handle_frame_finish().
 */
/* @view br_handle_frame_finish */
void br_handle_frame_finish(struct br_frame *f)
{
    struct br_port *to;

    if (f == NULL || f->in == NULL)
        return;

    /* @step fdb-update */
    br_fdb_update(f->id, f->in, f->src, f->vid);

    if (f->dst[0] & 0x01) {
        /* @step flood */
        br_flood(f, f->vid);
        return;
    }

    /* @step fdb-lookup */
    to = br_fdb_find(f->id, f->dst, f->vid);
    if (to == NULL) {
        br_flood(f, f->vid);
        return;
    }

    /* Do not send a known unicast back out of its ingress port. */
    if (to == f->in)
        return;

    /* @step br-forward */
    br_forward(to, f);
}
/* @endview */

/*
 * Flood to every port in this frame's VLAN except the ingress port.
 * port_in_vlan(p, vid) tells you membership; skipping it makes br_egress()
 * drop the frame and leave an egress_drop in the trace.
 * See net/bridge/br_forward.c:br_flood().
 */
/* @view br_flood */
void br_flood(struct br_frame *f, uint16_t vid)
{
    int i;

    if (f == NULL)
        return;

    /* @step flood-loop */
    for (i = 0; i < br_nports; i++) {
        struct br_port *p = &br_ports[i];

        if (p == f->in)
            continue;
        if (!port_in_vlan(p, vid))
            continue;
        br_forward(p, f);
    }
}
/* @endview */
