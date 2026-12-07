// I AM NOT DONE
#include "br_private.h"

/*
 * TODO: implement the forwarding decision.
 * 1) learn the source on the ingress port;
 * 2) broadcast/multicast destination -> br_flood();
 * 3) known unicast -> br_forward(dst_port);
 * 4) unknown unicast -> br_flood().
 * Never send the frame back out of its ingress port, including the
 * known-unicast path (destination learned on the ingress port).
 * See net/bridge/br_input.c:br_handle_frame_finish().
 */
void br_handle_frame_finish(struct br_frame *f)
{
    (void)f;
}

/*
 * TODO: flood to every port in this frame's VLAN except the ingress port.
 * port_in_vlan(p, vid) tells you membership; skipping it makes br_egress()
 * drop the frame and leave an egress_drop in the trace.
 * See net/bridge/br_forward.c:br_flood().
 */
void br_flood(struct br_frame *f, uint16_t vid)
{
    (void)f;
    (void)vid;
}
