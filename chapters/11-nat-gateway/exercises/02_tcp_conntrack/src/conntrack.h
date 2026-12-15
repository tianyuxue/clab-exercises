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
    CT_UDP,
    CT_NEW,
    CT_ESTABLISHED,
    CT_FIN_SEEN,
    CT_CLOSED,
    CT_RESET,
};
/* @endview */

enum ct_dir {
    CT_DIR_ORIGINAL,
    CT_DIR_REPLY,
};

/*
 * One unified connection-tracking entry for UDP and TCP.
 *
 * original: outbound tuple before SNAT, forward lookup key.
 * reply:    inbound tuple before reverse NAT, reverse lookup key
 *           (= reverse(translated)).
 * nat:      public source endpoint assigned by NAPT.
 * The first two tuples are the wire-direction keys; translated is derived from
 * original + nat when a trace or rewrite needs it.
 *
 * ct_entries is the fixed entry pool; a stable trace/tool entry_id is the pool
 * index + 1 for as long as the entry is alive.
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

extern struct conntrack_entry ct_entries[CT_MAX_ENTRIES];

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
 * Update state and timers for one packet on entry e. dir names the packet
 * direction, tcp_flags is the TCP flags byte (ignored for UDP). Refresh
 * last_seen_ms = now_ms and expires_at_ms = now_ms + ct_timeout_ms(e) using
 * the state after any transition. UDP only refreshes timers. For TCP:
 *   - RST -> CT_RESET;
 *   - FIN in dir sets that direction's fin flag; one FIN -> CT_FIN_SEEN,
 *     both FIN flags -> CT_CLOSED;
 *   - reply-direction SYN+ACK on CT_NEW -> CT_ESTABLISHED;
 *   - retransmitted SYN and data/ACK keep the state, only refresh.
 * Return true when state or either FIN bit changed, false for timestamp-only
 * refresh or an invalid entry.
 */
bool ct_update(struct conntrack_entry *e, enum ct_dir dir, uint8_t tcp_flags,
               uint64_t now_ms);

/*
 * Return the timeout in milliseconds for the entry's protocol and current
 * state: CT_UDP -> UDP timeout; CT_NEW -> syn; CT_ESTABLISHED -> est;
 * CT_FIN_SEEN -> fin; CT_CLOSED -> closed; CT_RESET -> rst.
 */
uint32_t ct_timeout_ms(const struct conntrack_entry *e);

/*
 * Remove every used entry whose expires_at_ms <= now_ms from both indexes.
 * Emit ct_expire and ct_destroy trace events for each removed entry with
 * reason "timeout".
 */
void ct_expire(uint64_t now_ms);

/*
 * Copy up to max used entries (in pool order) into out and return the count.
 */
int ct_snapshot(struct conntrack_entry *out, int max);

#endif /* CONNTRACK_H */
