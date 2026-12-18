// I AM NOT DONE
#include <netinet/in.h>
#include <string.h>

#include "conntrack.h"

/* @view ct_outbound */
/*
 * TODO: look up original with ct_lookup_original(). On hit call
 * ct_update(e, CT_DIRECTION_ORIGINAL, tcp_flags, now_ms), store e in *entry_out and
 * return CT_OUTBOUND_HIT. On miss allow creation only for UDP or an initial
 * TCP SYN (SYN=1, ACK=0, RST=0, FIN=0); otherwise return
 * CT_OUTBOUND_DROP_SYN. Before creating, call ct_expire(now_ms), ct_alloc()
 * and nat_allocate_port(original->proto, wan_ip, original->src_port, &port).
 * Release a reserved slot with ct_remove() if port allocation fails. Fill
 * original, reply (= reverse(translated)), nat.public_ip/public_port, initial
 * state (CT_STATE_UDP or CT_STATE_NEW) and FIN flags, call ct_insert(), then ct_update().
 * Store e in *entry_out and return CT_OUTBOUND_CREATED. On failure leave
 * *entry_out NULL and return the matching DROP status.
 *
 * NOTE: packet_id is trace/debug only; ignore it in conntrack logic.
 */
enum ct_outbound_status ct_outbound(const struct flow_tuple *original,
                                    uint8_t tcp_flags, uint32_t wan_ip,
                                    uint64_t now_ms, uint32_t packet_id,
                                    struct conntrack_entry **entry_out)
{
    (void)original;
    (void)tcp_flags;
    (void)wan_ip;
    (void)now_ms;
    /* Trace/debug only; does not affect conntrack decisions. */
    (void)packet_id;
    if (entry_out != NULL)
        *entry_out = NULL;
    return CT_OUTBOUND_DROP_SYN;
}
/* @endview */

/* @view ct_inbound */
/*
 * TODO: look up reply with ct_lookup_reply(). On miss return NULL without
 * creating an entry. On hit call ct_update(e, CT_DIRECTION_REPLY, tcp_flags,
 * now_ms) and return e for reverse NAT.
 *
 * NOTE: packet_id is trace/debug only; ignore it in conntrack logic.
 */
struct conntrack_entry *ct_inbound(const struct flow_tuple *reply,
                                   uint8_t tcp_flags, uint64_t now_ms,
                                   uint32_t packet_id)
{
    (void)reply;
    (void)tcp_flags;
    (void)now_ms;
    /* Trace/debug only; does not affect conntrack decisions. */
    (void)packet_id;
    return NULL;
}
/* @endview */

/* @view ct_update */
/*
 * TODO: ignore NULL/unused entries. For TCP apply the simplified state
 * machine:
 *   - RST flag -> CT_STATE_RESET;
 *   - FIN flag sets original_fin_seen or reply_fin_seen by direction; one FIN ->
 *     CT_STATE_FIN_SEEN, both FIN bits -> CT_STATE_CLOSED;
 *   - reply RX with SYN+ACK while CT_STATE_NEW -> CT_STATE_ESTABLISHED;
 *   - SYN retransmission / ACK / data keep the current state.
 * Then set last_seen_ms = now_ms and expires_at_ms = now_ms +
 * ct_timeout_ms(e). UDP only refreshes timers. Return true when state or
 * either FIN bit changed, false otherwise.
 */
bool ct_update(struct conntrack_entry *e, enum ct_direction direction, uint8_t tcp_flags,
               uint64_t now_ms)
{
    (void)e;
    (void)direction;
    (void)tcp_flags;
    (void)now_ms;
    return false;
}
/* @endview */

/*
 * TODO: return the configured timeout in milliseconds for the protocol and
 * state using ct_timeout_cfg (seconds * 1000u): CT_STATE_UDP -> udp_sec; CT_STATE_NEW ->
 * syn_sec; CT_STATE_ESTABLISHED -> est_sec; CT_STATE_FIN_SEEN -> fin_sec; CT_STATE_CLOSED ->
 * closed_sec; CT_STATE_RESET -> rst_sec. Return 0 for NULL.
 */
uint32_t ct_timeout_ms(const struct conntrack_entry *e)
{
    (void)e;
    return 0;
}
