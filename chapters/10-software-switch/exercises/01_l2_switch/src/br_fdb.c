// I AM NOT DONE
#include <string.h>

#include "br_private.h"

struct fdb_entry br_fdb[BR_FDB_SIZE];

/*
 * TODO: learn the source MAC on its ingress port.
 * Key: (MAC, VID) - the same MAC in two VLANs is two separate entries.
 * Existing entry: refresh its port and last_seen_ms (MAC move).
 * Table full: evict the oldest entry.
 * Reject multicast and all-zero source MACs (not valid host addresses).
 * Return 1 when a new entry was inserted, 0 when an entry was refreshed.
 * trace_id only correlates trace events of one packet; the FDB logic does not
 * need it (the skeleton leaves it as (void)trace_id).
 * See net/bridge/br_fdb.c:br_fdb_update().
 */
int br_fdb_update(uint32_t trace_id, struct br_port *p, const uint8_t *mac,
                  uint16_t vid) {
  (void)trace_id;
  (void)p;
  (void)mac;
  (void)vid;
  return 0;
}

static int mac_equal() { return 0; }

/*
 * TODO: look up a destination MAC in one VLAN.
 * Return the port learned for exactly (mac, vid), or NULL if unknown.
 * trace_id only correlates trace events of one packet; the lookup itself does
 * not need it.
 * See net/bridge/br_fdb.c:br_fdb_find_rcu().
 */
struct br_port *br_fdb_find(uint32_t trace_id, const uint8_t *mac,
                            uint16_t vid) {
  (void)trace_id;
  (void)mac;
  (void)vid;
  return NULL;
}
