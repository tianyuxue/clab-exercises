#include <stdio.h>
#include <string.h>

#include "br_private.h"
#include "trace.h"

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

static void fmt_mac(char *buf, size_t n, const uint8_t *mac)
{
    snprintf(buf, n, "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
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
    int is_new = 0;
    char text[18];
    int i;

    /* A multicast or all-zero source is not a valid host MAC. */
    if ((mac[0] & 0x01) != 0 || mac_is_zero(mac))
        return 0;

    for (i = 0; i < BR_FDB_SIZE; i++) {
        if (br_fdb[i].used && br_fdb[i].vid == vid &&
            mac_equal(br_fdb[i].mac, mac)) {
            br_fdb[i].port = (int)(p - br_ports);
            br_fdb[i].last_seen_ms = now;
            goto out;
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
        goto out;

    memset(&br_fdb[free_slot], 0, sizeof(br_fdb[free_slot]));
    memcpy(br_fdb[free_slot].mac, mac, ETH_ALEN);
    br_fdb[free_slot].vid = vid;
    br_fdb[free_slot].port = (int)(p - br_ports);
    br_fdb[free_slot].last_seen_ms = now;
    br_fdb[free_slot].used = 1;
    is_new = 1;

out:
    fmt_mac(text, sizeof(text), mac);
    trace_event("fdb_learn", "fdb-update");
    trace_field_int("id", (long long)trace_id);
    trace_field_str("mac", text);
    trace_field_int("vid", (long long)vid);
    trace_field_str("port", p->name);
    trace_field_bool("is_new", is_new != 0);
    trace_commit();
    return is_new;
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
    char text[18];
    int i;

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

    fmt_mac(text, sizeof(text), mac);
    trace_event("fdb_lookup", "fdb-lookup");
    trace_field_int("id", (long long)trace_id);
    trace_field_str("mac", text);
    trace_field_int("vid", (long long)vid);
    trace_field_bool("hit", out != NULL);
    if (out != NULL)
        trace_field_str("port", out->name);
    trace_commit();
    return out;
}
