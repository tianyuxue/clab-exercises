// I AM NOT DONE
#include <string.h>

#include "br_private.h"

struct fdb_entry br_fdb[BR_FDB_SIZE];

/*
 * TODO: learn the source MAC on its ingress port.
 * Key: (MAC, VID) - the same MAC in two VLANs is two separate entries.
 * Existing entry: refresh its port and last_seen_ms (MAC move).
 * Table full: evict the oldest entry.
 * See net/bridge/br_fdb.c:br_fdb_update().
 */
void br_fdb_update(struct br_port *p, const uint8_t *mac, uint16_t vid)
{
    (void)p;
    (void)mac;
    (void)vid;
}

/*
 * TODO: look up a destination MAC in one VLAN.
 * Return the port learned for exactly (mac, vid), or NULL if unknown.
 * See net/bridge/br_fdb.c:br_fdb_find_rcu().
 */
struct br_port *br_fdb_find(const uint8_t *mac, uint16_t vid)
{
    (void)mac;
    (void)vid;
    return NULL;
}
