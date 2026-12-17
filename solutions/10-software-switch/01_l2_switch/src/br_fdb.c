#include <string.h>

#include "br_private.h"

struct fdb_entry br_fdb[BR_FDB_SIZE];

static int mac_equal(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, ETH_ALEN) == 0;
}

static int mac_is_zero(const uint8_t *mac)
{
    static const uint8_t zero[ETH_ALEN] = {0};

    return memcmp(mac, zero, ETH_ALEN) == 0;
}

/*
 * Learn the source MAC on its ingress port.
 * Key: (MAC, VID) - the same MAC in two VLANs is two separate entries.
 * Existing entry: refresh its port and last_seen_ms (MAC move).
 * Table full: evict the oldest entry.
 * Returns 1 when a new entry was inserted, 0 when an entry was refreshed.
 * trace_id only correlates trace events of one packet; the FDB logic itself
 * does not need it.
 * See net/bridge/br_fdb.c:br_fdb_update().
 */
int br_fdb_update(uint32_t trace_id, struct br_port *p, const uint8_t *mac,
                  uint16_t vid)
{
    uint64_t now = now_ms();
    int free_slot = -1;
    int oldest = -1;
    int i;

    (void)trace_id;

    /* A multicast or all-zero source is not a valid host MAC. */
    if ((mac[0] & 0x01) != 0 || mac_is_zero(mac))
        return 0;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (br_fdb[i].used && br_fdb[i].vid == vid &&
            mac_equal(br_fdb[i].mac, mac)) {
            br_fdb[i].port = (int)(p - br_ports);
            br_fdb[i].last_seen_ms = now;
            return 0;
        }
        if (!br_fdb[i].used && free_slot < 0)
            free_slot = i;
        if (br_fdb[i].used &&
            (oldest < 0 ||
             br_fdb[i].last_seen_ms < br_fdb[oldest].last_seen_ms))
            oldest = i;
    }

    if (free_slot < 0)
        free_slot = oldest;
    if (free_slot < 0)
        return 0;

    memset(&br_fdb[free_slot], 0, sizeof(br_fdb[free_slot]));
    memcpy(br_fdb[free_slot].mac, mac, ETH_ALEN);
    br_fdb[free_slot].vid = vid;
    br_fdb[free_slot].port = (int)(p - br_ports);
    br_fdb[free_slot].last_seen_ms = now;
    br_fdb[free_slot].used = 1;
    return 1;
}

/*
 * Look up a destination MAC in one VLAN.
 * Return the port learned for exactly (mac, vid), or NULL if unknown.
 * trace_id only correlates trace events of one packet; the lookup itself does
 * not need it.
 * See net/bridge/br_fdb.c:br_fdb_find_rcu().
 */
struct br_port *br_fdb_find(uint32_t trace_id, const uint8_t *mac,
                            uint16_t vid)
{
    struct br_port *out = NULL;
    int i;

    (void)trace_id;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (!br_fdb[i].used || br_fdb[i].vid != vid)
            continue;
        if (!mac_equal(br_fdb[i].mac, mac))
            continue;
        if (br_fdb[i].port < 0 || br_fdb[i].port >= br_nports)
            break;
        out = &br_ports[br_fdb[i].port];
        break;
    }

    return out;
}
