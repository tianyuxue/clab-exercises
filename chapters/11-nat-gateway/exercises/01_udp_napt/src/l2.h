#ifndef L2_H
#define L2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef ETH_ALEN
#define ETH_ALEN 6
#endif

#define BR_MAX_PORTS 8
#define BR_FDB_SIZE 64
#define BR_MAX_VLANS 8
#define BR_FDB_AGING_MS 300000ULL

/* @view br_port */
struct br_vlan {
    /* @step vlan-vid */
    uint16_t vid;
    /* @step vlan-egress-tagged */
    bool egress_tagged;       /* true: egress tagged; false: egress untagged */
};

struct br_port {
    /* @step port-name */
    const char *name;
    /* @step port-ifindex */
    int ifindex;
    /* @step port-fd */
    int fd;
    /* @step port-pvid */
    uint16_t pvid;
    /* @step port-vlans */
    struct br_vlan vlans[BR_MAX_VLANS];
    /* @step port-nvlans */
    int n_vlans;
};
/* @endview */

/* @view br_frame */
struct br_frame {
    /* @step frame-in */
    struct br_port *in;
    /* @step frame-data */
    uint8_t *data;
    /* @step frame-len */
    size_t len;
    /* @step frame-src */
    const uint8_t *src;
    /* @step frame-dst */
    const uint8_t *dst;
    /* @step frame-vid */
    uint16_t vid;
    /* @step frame-id */
    uint32_t id;
};
/* @endview */

/* @view fdb_entry */
struct fdb_entry {
    /* @step fdb-mac */
    uint8_t mac[ETH_ALEN];
    /* @step fdb-vid */
    uint16_t vid;
    /* @step fdb-port */
    int port;
    /* @step fdb-last-seen */
    uint64_t last_seen_ms;
    /* @step fdb-used */
    int used;
};
/* @endview */

extern struct br_port br_ports[BR_MAX_PORTS];
extern int br_nports;
extern struct fdb_entry br_fdb[BR_FDB_SIZE];

bool l2_ingress(struct br_port *in, uint8_t *frame, size_t len,
                struct br_frame *f);
void l2_egress(struct br_frame *f, struct br_port *out);
void l2_fdb_age(void);
void l2_forward_port(struct br_port *to, struct br_frame *f);
bool port_in_vlan(const struct br_port *p, uint16_t vid);
bool port_vlan_tagged(const struct br_port *p, uint16_t vid);
uint64_t now_ms(void);

void l2_send_port(struct br_port *p, uint16_t vid, const uint8_t *data,
                  size_t len);
void l2_send_vlan(uint16_t vid, const uint8_t *data, size_t len);
void l2_emit(uint16_t vid, const uint8_t *data, size_t len,
             const uint8_t *dst_mac);

int l2_learn(uint32_t trace_id, struct br_port *p, const uint8_t *mac,
             uint16_t vid);
struct br_port *l2_fdb_lookup(uint32_t trace_id, const uint8_t *mac,
                              uint16_t vid);
void l2_forward(struct br_frame *f);
void l2_flood(struct br_frame *f, uint16_t vid);

#endif /* L2_H */
