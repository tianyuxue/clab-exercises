#include <netinet/in.h>

#include "conntrack.h"
#include "nat.h"

#define NAT_DEFAULT_TIMEOUT_SEC 120u
#define NAT_DEFAULT_PORT_MIN 41000u
#define NAT_DEFAULT_PORT_MAX 41999u
#define NAT_MIN_PORT 1024u

static struct nat_config nat_cfg;

/* @view nat_init */
void nat_init(void)
{
    unsigned long v;

    nat_cfg.udp_timeout_sec = NAT_DEFAULT_TIMEOUT_SEC;
    nat_cfg.port_min = NAT_DEFAULT_PORT_MIN;
    nat_cfg.port_max = NAT_DEFAULT_PORT_MAX;

    if (parse_env_u32("NAT_UDP_TIMEOUT_SEC", 1, 0xffffffffUL, &v))
        nat_cfg.udp_timeout_sec = (uint32_t)v;
    if (parse_env_u32("NAT_PORT_MIN", NAT_MIN_PORT, 65535UL, &v))
        nat_cfg.port_min = (uint16_t)v;
    if (parse_env_u32("NAT_PORT_MAX", NAT_MIN_PORT, 65535UL, &v))
        nat_cfg.port_max = (uint16_t)v;
    if (nat_cfg.port_min > nat_cfg.port_max) {
        nat_cfg.port_min = NAT_DEFAULT_PORT_MIN;
        nat_cfg.port_max = NAT_DEFAULT_PORT_MAX;
    }
}
/* @endview */

static bool port_in_use(uint8_t proto, uint32_t public_ip, uint16_t port)
{
    for (int i = 0; i < CT_MAX_ENTRIES; i++) {
        const struct conntrack_entry *e = &ct_entries[i];

        if (e->used && e->original.proto == proto &&
            e->nat.public_ip == public_ip && e->nat.public_port == port)
            return true;
    }
    return false;
}

/* @view nat_allocate_port */
bool nat_allocate_port(uint8_t proto, uint32_t public_ip,
                       uint16_t preferred, uint16_t *port_out)
{
    if (port_out == NULL)
        return false;

    /* @step nat-port-preferred */
    if (preferred >= nat_cfg.port_min && preferred <= nat_cfg.port_max &&
        !port_in_use(proto, public_ip, preferred)) {
        *port_out = preferred;
        return true;
    }

    /* @step nat-port-scan */
    for (uint32_t port = nat_cfg.port_min; port <= nat_cfg.port_max; port++) {
        if (!port_in_use(proto, public_ip, (uint16_t)port)) {
            *port_out = (uint16_t)port;
            return true;
        }
    }
    return false;
}
/* @endview */
