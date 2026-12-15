// I AM NOT DONE
#include <string.h>

#include "l3.h"
#include "nat.h"
#include "trace.h"

/* @view nat_init */
void nat_init(void)
{
    /*
     * TODO: read NAT_UDP_TIMEOUT_SEC / NAT_PORT_MIN / NAT_PORT_MAX from the
     * environment (fall back to 120 / 41000 / 41999 when absent or invalid;
     * validate port_min <= port_max, avoid 0 and 1-1023). Clear the entry
     * pool, set both hash bucket arrays to -1 and reset counters.
     * See nat.h struct nat_config and the exercise README.
     */
}
/* @endview */

/* @view nat_lookup_outbound */
bool nat_lookup_outbound(const struct flow_tuple *key, struct nat_entry **out)
{
    /*
     * TODO: look up `key` in the forward index (original tuple). Compare all
     * five tuple fields. Lazily expire entries whose expires_at_ms <= now_ms
     * (trace nat_expire: entry_id, proto, tuple, reason="timeout" before
     * unlinking them from both indexes). On a hit refresh last_seen_ms and
     * expires_at_ms = now + udp_timeout_ms, store the entry in *out and
     * return true.
     */
    (void)key;
    (void)out;
    return false;
}
/* @endview */

struct nat_entry *nat_lookup_reply(const struct flow_tuple *key)
{
    /*
     * TODO: look up `key` in the reverse index, where the stored key is
     * reverse(translated) = (proto, translated.dst_ip, translated.dst_port,
     * translated.src_ip, translated.src_port). Compare the complete tuple.
     * Lazily expire stale entries (trace nat_expire with entry_id, proto,
     * tuple, reason="timeout"); refresh timestamps on a hit.
     */
    (void)key;
    return NULL;
}

/* @view nat_allocate_port */
bool nat_allocate_port(uint8_t proto, uint32_t public_ip, uint16_t preferred,
                       uint16_t *port_out)
{
    /*
     * TODO: enforce global uniqueness of (proto, public_ip, public_port)
     * across all valid entries, ignoring remote endpoints. If `preferred` is
     * in [port_min, port_max] and free, use it; otherwise scan from port_min
     * to port_max for the first free port. Return false on exhaustion.
     */
    (void)proto;
    (void)public_ip;
    (void)preferred;
    (void)port_out;
    return false;
}
/* @endview */

/* @view nat_outbound */
bool nat_outbound(struct br_frame *f, enum nat_zone in_zone,
                  enum nat_zone out_zone)
{
    /*
     * TODO: only NAT when in_zone == LAN && out_zone == WAN. Parse IPv4
     * (ihl >= 5, total_len bounds, reject fragments) and UDP; non-UDP or
     * malformed packets are dropped with trace. Build the original tuple,
     * look up or create a mapping using the WAN SVI IP from
     * l3_svi_for_vid(NAT_WAN_VID)->ip and nat_allocate_port(), insert into
     * both indexes, then call nat_snat(). Return false to drop.
     *
     * Trace contract (see README "Trace 约定"):
     * - after the forward lookup: nat_outbound_lookup {id, dir="out",
     *   tuple, hit};
     * - after port allocation: nat_alloc {id, proto, requested_port,
     *   public_ip, allocated_port, ok, reason};
     * - after inserting both indexes: nat_insert {id, entry_id, original,
     *   translated, public_port (integer)};
     * - on every drop: nat_drop {id, dir="out", reason} (malformed /
     *   fragment / unsupported_proto / table_full / port_exhausted /
     *   no_mapping).
     * nat_snat() itself emits nat_translate.
     */
    (void)f;
    (void)in_zone;
    (void)out_zone;
    return false;
}
/* @endview */

/* @view nat_inbound */
bool nat_inbound(struct br_frame *f)
{
    /*
     * TODO: parse the WAN inbound IPv4/UDP tuple, build the reply lookup key
     * and call nat_lookup_reply(). Trace nat_inbound_lookup {id, tuple, hit,
     * reason} (reason "ok" on hit, "no_mapping" on miss). On hit call
     * nat_reverse() and return true; on miss leave the frame untouched and
     * return false (the L3 framework records nat_drop reason=no_mapping when
     * appropriate). Parse drops trace nat_drop {id, dir="in", reason}.
     */
    (void)f;
    return false;
}
/* @endview */

/* @view nat_snat */
void nat_snat(struct br_frame *f, const struct nat_entry *e)
{
    /*
     * TODO: rewrite IPv4 src to e->translated.src_ip and UDP src port to
     * e->translated.src_port. Recompute the UDP checksum over the IPv4
     * pseudo-header + UDP header + payload; keep an original checksum of
     * 0x0000 unchanged. Do not compute the IPv4 header checksum here.
     * After rewriting, trace nat_translate {id, dir="out", tuple_before,
     * tuple_after}.
     */
    (void)f;
    (void)e;
}
/* @endview */

/* @view nat_reverse */
void nat_reverse(struct br_frame *f, const struct nat_entry *e)
{
    /*
     * TODO: rewrite IPv4 dst to e->original.src_ip and UDP dst port to
     * e->original.src_port. Recompute the UDP checksum the same way as
     * nat_snat(); keep an original checksum of 0x0000 unchanged.
     * After rewriting, trace nat_translate {id, dir="in", tuple_before,
     * tuple_after} where the tuples are in wire direction (reply before
     * reverse NAT, reversed original after).
     */
    (void)f;
    (void)e;
}
/* @endview */

/* @view nat_age */
void nat_age(uint64_t now_ms)
{
    /*
     * TODO: scan the entry pool, remove every used entry whose
     * expires_at_ms <= now_ms from both the forward and reverse indexes, and
     * emit a nat_expire trace event {entry_id, proto, tuple, reason="timeout"}.
     * Ports become reusable only after the entry is removed from both indexes.
     */
    (void)now_ms;
}
/* @endview */

int nat_snapshot(struct nat_entry *out, int max)
{
    /*
     * TODO: copy up to max currently valid (used and not expired) entries
     * into out and return the count.
     */
    (void)out;
    (void)max;
    return 0;
}
