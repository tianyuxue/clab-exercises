#include <netinet/in.h>

#include "conntrack.h"

static bool tcp_initial_syn(uint8_t flags)
{
    return (flags & CT_TCP_SYN) != 0 &&
           (flags & CT_TCP_ACK) == 0 &&
           (flags & CT_TCP_RST) == 0 &&
           (flags & CT_TCP_FIN) == 0;
}

/* @view ct_outbound */
/* NOTE: packet_id is trace/debug only; ignore it in conntrack logic. */
enum ct_outbound_status ct_outbound(const struct flow_tuple *original,
                                    uint8_t tcp_flags, uint32_t wan_ip,
                                    uint64_t now_ms, uint32_t packet_id,
                                    struct conntrack_entry **entry_out)
{
    /* Trace/debug only; does not affect conntrack decisions. */
    (void)packet_id;
    if (entry_out != NULL)
        *entry_out = NULL;

    struct conntrack_entry *e = ct_lookup_original(original);
    if (e != NULL) {
        ct_update(e, CT_DIRECTION_ORIGINAL, tcp_flags, now_ms);
        if (entry_out != NULL)
            *entry_out = e;
        return CT_OUTBOUND_HIT;
    }

    if (original->proto == IPPROTO_TCP && !tcp_initial_syn(tcp_flags))
        return CT_OUTBOUND_DROP_SYN;

    ct_expire(now_ms);
    e = ct_alloc();
    if (e == NULL)
        return CT_OUTBOUND_DROP_TABLE_FULL;

    uint16_t port = 0;
    if (!nat_allocate_port(original->proto, wan_ip, original->src_port,
                           &port)) {
        ct_remove(e);
        return CT_OUTBOUND_DROP_PORT;
    }

    e->original = *original;
    e->reply.src_ip = original->dst_ip;
    e->reply.src_port = original->dst_port;
    e->reply.dst_ip = wan_ip;
    e->reply.dst_port = port;
    e->reply.proto = original->proto;
    e->nat.public_ip = wan_ip;
    e->nat.public_port = port;
    e->state = (original->proto == IPPROTO_UDP) ? CT_STATE_UDP : CT_STATE_NEW;
    e->original_fin_seen = false;
    e->reply_fin_seen = false;

    ct_insert(e);
    ct_update(e, CT_DIRECTION_ORIGINAL, tcp_flags, now_ms);
    if (entry_out != NULL)
        *entry_out = e;
    return CT_OUTBOUND_CREATED;
}
/* @endview */

/* @view ct_inbound */
/* NOTE: packet_id is trace/debug only; ignore it in conntrack logic. */
struct conntrack_entry *ct_inbound(const struct flow_tuple *reply,
                                   uint8_t tcp_flags, uint64_t now_ms,
                                   uint32_t packet_id)
{
    /* Trace/debug only; does not affect conntrack decisions. */
    (void)packet_id;
    struct conntrack_entry *e = ct_lookup_reply(reply);
    if (e == NULL)
        return NULL;

    ct_update(e, CT_DIRECTION_REPLY, tcp_flags, now_ms);
    return e;
}
/* @endview */

/* @view ct_update */
bool ct_update(struct conntrack_entry *e, enum ct_direction direction, uint8_t tcp_flags,
               uint64_t now_ms)
{
    if (e == NULL || !e->used)
        return false;

    enum ct_state old_state = e->state;
    bool old_orig_fin = e->original_fin_seen;
    bool old_reply_fin = e->reply_fin_seen;

    if (e->original.proto == IPPROTO_TCP && e->state != CT_STATE_UDP &&
        e->state != CT_STATE_RESET) {
        if (tcp_flags & CT_TCP_RST) {
            e->state = CT_STATE_RESET;
        } else if (tcp_flags & CT_TCP_FIN) {
            if (direction == CT_DIRECTION_ORIGINAL)
                e->original_fin_seen = true;
            else
                e->reply_fin_seen = true;
            if (e->original_fin_seen && e->reply_fin_seen)
                e->state = CT_STATE_CLOSED;
            else
                e->state = CT_STATE_FIN_SEEN;
        } else if (direction == CT_DIRECTION_REPLY && e->state == CT_STATE_NEW &&
                   (tcp_flags & CT_TCP_SYN) &&
                   (tcp_flags & CT_TCP_ACK)) {
            e->state = CT_STATE_ESTABLISHED;
        }
    }

    bool changed = old_state != e->state ||
                   old_orig_fin != e->original_fin_seen ||
                   old_reply_fin != e->reply_fin_seen;
    e->last_seen_ms = now_ms;
    e->expires_at_ms = now_ms + (uint64_t)ct_timeout_ms(e);
    return changed;
}
/* @endview */

uint32_t ct_timeout_ms(const struct conntrack_entry *e)
{
    if (e == NULL)
        return 0;
    if (e->original.proto == IPPROTO_UDP || e->state == CT_STATE_UDP)
        return ct_timeout_cfg.udp_sec * 1000u;

    switch (e->state) {
    case CT_STATE_NEW:
        return ct_timeout_cfg.syn_sec * 1000u;
    case CT_STATE_ESTABLISHED:
        return ct_timeout_cfg.est_sec * 1000u;
    case CT_STATE_FIN_SEEN:
        return ct_timeout_cfg.fin_sec * 1000u;
    case CT_STATE_CLOSED:
        return ct_timeout_cfg.closed_sec * 1000u;
    case CT_STATE_RESET:
        return ct_timeout_cfg.rst_sec * 1000u;
    case CT_STATE_UDP:
        return ct_timeout_cfg.udp_sec * 1000u;
    }
    return ct_timeout_cfg.udp_sec * 1000u;
}
