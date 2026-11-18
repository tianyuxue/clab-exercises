#include <string.h>

#include "br_private.h"

struct fdb_entry br_fdb[BR_FDB_SIZE];

static int mac_equal(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, ETH_ALEN) == 0;
}

/*
 * Learn the source MAC on its ingress port.
 * Key: (MAC, VID) - the same MAC in two VLANs is two separate entries.
 * Existing entry: refresh its port and last_seen_ms (MAC move).
 * Table full: evict the oldest entry.
 * See net/bridge/br_fdb.c:br_fdb_update().
 */
void br_fdb_update(struct br_port *p, const uint8_t *mac, uint16_t vid)
{
    uint64_t now = now_ms();
    int free_slot = -1;
    int oldest = -1;
    int i;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (br_fdb[i].used && br_fdb[i].vid == vid &&
            mac_equal(br_fdb[i].mac, mac)) {
            br_fdb[i].port = (int)(p - br_ports);
            br_fdb[i].last_seen_ms = now;
            return;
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
        return;

    memset(&br_fdb[free_slot], 0, sizeof(br_fdb[free_slot]));
    memcpy(br_fdb[free_slot].mac, mac, ETH_ALEN);
    br_fdb[free_slot].vid = vid;
    br_fdb[free_slot].port = (int)(p - br_ports);
    br_fdb[free_slot].last_seen_ms = now;
    br_fdb[free_slot].used = 1;
}

/*
 * Look up a destination MAC in one VLAN.
 * Return the port learned for exactly (mac, vid), or NULL if unknown.
 * See net/bridge/br_fdb.c:br_fdb_find_rcu().
 */
struct br_port *br_fdb_find(const uint8_t *mac, uint16_t vid)
{
    int i;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (!br_fdb[i].used || br_fdb[i].vid != vid)
            continue;
        if (!mac_equal(br_fdb[i].mac, mac))
            continue;
        if (br_fdb[i].port < 0 || br_fdb[i].port >= br_nports)
            return NULL;
        return &br_ports[br_fdb[i].port];
    }
    return NULL;
}
