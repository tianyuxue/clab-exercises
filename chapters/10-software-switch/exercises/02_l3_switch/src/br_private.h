#ifndef BR_PRIVATE_H
#define BR_PRIVATE_H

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

struct br_vlan {
    uint16_t vid;
    bool egress_tagged;       /* true: egress tagged; false: egress untagged */
};

struct br_port {
    const char *name;
    int ifindex;
    int fd;
    uint16_t pvid;
    struct br_vlan vlans[BR_MAX_VLANS];
    int n_vlans;
};

struct br_frame {
    struct br_port *in;
    uint8_t *data;
    size_t len;
    const uint8_t *src;
    const uint8_t *dst;
    uint16_t vid;
    uint32_t id;
};

struct fdb_entry {
    uint8_t mac[ETH_ALEN];
    uint16_t vid;
    int port;
    uint64_t last_seen_ms;
    int used;
};

extern struct br_port br_ports[BR_MAX_PORTS];
extern int br_nports;
extern struct fdb_entry br_fdb[BR_FDB_SIZE];

bool br_ingress(struct br_port *in, uint8_t *frame, size_t len,
                struct br_frame *f);
void br_egress(struct br_frame *f, struct br_port *out);
void br_fdb_age(void);
void br_forward(struct br_port *to, struct br_frame *f);
bool port_in_vlan(const struct br_port *p, uint16_t vid);
bool port_vlan_tagged(const struct br_port *p, uint16_t vid);
uint64_t now_ms(void);

int br_fdb_update(uint32_t id, struct br_port *p, const uint8_t *mac,
                  uint16_t vid);
struct br_port *br_fdb_find(uint32_t id, const uint8_t *mac, uint16_t vid);
void br_handle_frame_finish(struct br_frame *f);
void br_flood(struct br_frame *f, uint16_t vid);

#endif /* BR_PRIVATE_H */
