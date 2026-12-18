#ifndef CONNTRACK_H
#define CONNTRACK_H

#include <stdbool.h>
#include <stdint.h>

#include "nat.h"

#define CT_MAX_ENTRIES 256
#define CT_HASH_BUCKETS 64

#define CT_TCP_FIN 0x01
#define CT_TCP_SYN 0x02
#define CT_TCP_RST 0x04
#define CT_TCP_PSH 0x08
#define CT_TCP_ACK 0x10

/* @view ct_state */
enum ct_state {
    CT_STATE_UDP,
    CT_STATE_NEW,
    CT_STATE_ESTABLISHED,
    CT_STATE_FIN_SEEN,
    CT_STATE_CLOSED,
    CT_STATE_RESET,
};
/* @endview */

enum ct_direction {
    CT_DIRECTION_ORIGINAL,
    CT_DIRECTION_REPLY,
};

/*
 * One unified connection-tracking entry for UDP and TCP.
 *
 * original: outbound tuple before SNAT, forward lookup key.
 * reply:    inbound tuple before reverse NAT, reverse lookup key
 *           (= reverse(translated)).
 * nat:      public source endpoint assigned by NAPT.
 *
 * ct_entries is the fixed entry pool; an entry's pool index + 1 is a stable
 * id for as long as the entry is alive.
 */
/* @view conntrack_entry */
struct conntrack_entry {
    struct flow_tuple original;
    struct flow_tuple reply;
    struct nat_binding nat;

    enum ct_state state;

    bool original_fin_seen;
    bool reply_fin_seen;

    uint64_t last_seen_ms;
    uint64_t expires_at_ms;

    int used;
    int next_orig;
    int next_reply;
};
/* @endview */

struct ct_timeout_config {
    uint32_t udp_sec;
    uint32_t syn_sec;
    uint32_t est_sec;
    uint32_t fin_sec;
    uint32_t closed_sec;
    uint32_t rst_sec;
};

extern struct conntrack_entry ct_entries[CT_MAX_ENTRIES];
extern struct ct_timeout_config ct_timeout_cfg;

/* Table scaffolding provided by the framework in ct_table.c. */

/*
 * Clear the entry pool and both hash buckets and load the timeout
 * configuration:
 * NAT_UDP_TIMEOUT_SEC (default 120),
 * NAT_TCP_SYN_TIMEOUT_SEC (default 30),
 * NAT_TCP_EST_TIMEOUT_SEC (default 300),
 * NAT_TCP_FIN_TIMEOUT_SEC (default 30),
 * NAT_TCP_CLOSED_TIMEOUT_SEC (default 10),
 * NAT_TCP_RST_TIMEOUT_SEC (default 5).
 * Invalid values and values below 1 second fall back to the default.
 */
void ct_init(void);

/*
 * Look up the forward index by the complete original tuple. Return the
 * matching entry or NULL. Timestamps are refreshed by ct_update().
 */
struct conntrack_entry *ct_lookup_original(const struct flow_tuple *key);

/*
 * Look up the reverse index by the complete reply tuple. Return the matching
 * entry or NULL. Timestamps are refreshed by ct_update().
 */
struct conntrack_entry *ct_lookup_reply(const struct flow_tuple *key);

/*
 * Reserve a free entry from the pool, clearing it and setting next_orig /
 * next_reply to -1. Mark it used (reserved) and return it; return NULL when
 * the pool is full. Call ct_remove() to release an entry that will not be
 * inserted.
 */
struct conntrack_entry *ct_alloc(void);

/*
 * Insert the entry into both hash indexes using original and reply. The caller
 * has already filled original, reply, nat and state.
 */
void ct_insert(struct conntrack_entry *e);

/*
 * Unlink the entry from both hash indexes and release it (used = 0, next
 * pointers = -1). Safe when the entry was reserved but not inserted.
 */
void ct_remove(struct conntrack_entry *e);

/*
 * Remove every used entry whose expires_at_ms <= now_ms from both indexes.
 */
void ct_expire(uint64_t now_ms);

/*
 * Copy up to max used entries (in pool order) into out and return the count.
 */
int ct_snapshot(struct conntrack_entry *out, int max);

/* Student-implemented conntrack decision and state logic. */

/*
 * Update state and timers for one packet on entry e. direction names the packet
 * direction, tcp_flags is the TCP flags byte (ignored for UDP). Refresh
 * last_seen_ms = now_ms and expires_at_ms = now_ms + ct_timeout_ms(e) using
 * the state after any transition. UDP only refreshes timers. For TCP:
 *   - RST -> CT_STATE_RESET;
 *   - FIN in direction sets that direction's fin flag; one FIN -> CT_STATE_FIN_SEEN,
 *     both FIN flags -> CT_STATE_CLOSED;
 *   - reply-direction SYN+ACK on CT_STATE_NEW -> CT_STATE_ESTABLISHED;
 *   - retransmitted SYN and data/ACK keep the state, only refresh.
 * Return true when state or either FIN bit changed, false for timestamp-only
 * refresh or an invalid entry.
 */
bool ct_update(struct conntrack_entry *e, enum ct_direction direction, uint8_t tcp_flags,
               uint64_t now_ms);

/*
 * Return the timeout in milliseconds for the entry's protocol and current
 * state: CT_STATE_UDP -> udp_sec; CT_STATE_NEW -> syn_sec; CT_STATE_ESTABLISHED -> est_sec;
 * CT_STATE_FIN_SEEN -> fin_sec; CT_STATE_CLOSED -> closed_sec; CT_STATE_RESET -> rst_sec.
 * Return 0 for NULL.
 */
uint32_t ct_timeout_ms(const struct conntrack_entry *e);

enum ct_outbound_status {
    CT_OUTBOUND_HIT,
    CT_OUTBOUND_CREATED,
    CT_OUTBOUND_DROP_SYN,
    CT_OUTBOUND_DROP_TABLE_FULL,
    CT_OUTBOUND_DROP_PORT,
};

/*
 * Outbound conntrack decision. Look up original; on hit call ct_update() and
 * return the entry. On miss allow creation only for UDP or an initial TCP
 * SYN (SYN=1, ACK=0, RST=0, FIN=0); otherwise return a DROP status. Before
 * creating, call ct_expire(now_ms) and ct_alloc(), allocate the public port
 * with nat_allocate_port(), fill original/reply/nat/state, insert the entry,
 * then call ct_update(). On failure release a reserved slot with ct_remove().
 * Set *entry_out on HIT/CREATED; leave it NULL on DROP.
 * packet_id is only used by the reference trace/debug patch; student logic
 * should ignore it.
 */
enum ct_outbound_status ct_outbound(const struct flow_tuple *original,
                                    uint8_t tcp_flags, uint32_t wan_ip,
                                    uint64_t now_ms, uint32_t packet_id,
                                    struct conntrack_entry **entry_out);

/*
 * Inbound conntrack decision. Look up reply; on hit call ct_update() with
 * CT_DIRECTION_REPLY and return the entry so the caller can do reverse NAT. On
 * miss return NULL without creating a new entry.
 * packet_id is only used by the reference trace/debug patch; student logic
 * should ignore it.
 */
struct conntrack_entry *ct_inbound(const struct flow_tuple *reply,
                                   uint8_t tcp_flags, uint64_t now_ms,
                                   uint32_t packet_id);

#endif /* CONNTRACK_H */
