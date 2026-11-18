# 05_l2_switch

Take over `sw2`'s `eth1..eth4` with a userspace switch. The Linux kernel no longer
bridges these ports: whether a frame is learned, flooded, or sent out one port is
decided by `src/br_fdb.c` and `src/br_forward.c`.

## Ports

```text
h1(VLAN10) ─ sw1:eth1(access)          h3(VLAN10) ─ sw2:eth2(access)
h2(VLAN10) ─ sw1:eth2(access)          h4(VLAN20) ─ sw2:eth3(access)
             sw1:eth3 ─── trunk ─── sw2:eth1
                                        h5(VLAN10) ─ sw2:eth4(access)
```

The framework already knows the port roles:

| Port | Role | PVID / VLAN |
|---|---|---|
| eth1 | trunk | VLAN10 tagged |
| eth2 | access | PVID 10 (h3) |
| eth3 | access | PVID 20 (h4) |
| eth4 | access | PVID 10 (h5, probe) |

`sw1` stays a Linux bridge and carries h1/h2's VLAN10 traffic to the trunk.

## Edit only two files

- `src/br_fdb.c`: `br_fdb_update()`, `br_fdb_find()`.
- `src/br_forward.c`: `br_handle_frame_finish()`, `br_flood()`.

Each TODO function has an inline hint above it: inputs, key constraints, and the
matching Linux bridge function. `src/main.c` and `src/br_private.h` are the
framework: AF_PACKET I/O, 802.1Q parsing/insertion, and per-port VLAN config.

## Milestones

1. **Learn** source MACs by `(MAC, VID)`; update the port on a MAC move.
2. **Flood** broadcast and unknown unicast to every other port in the VLAN.
3. **Forward** known unicast only to the learned port; tag on the trunk, untag on
   access ports.
4. **Isolate** VLAN20: h4 must never receive a VLAN10 frame.

## Build and verify

Build locally:

```sh
make
```

`clablings` rebuilds with `gcc:13`, copies `l2-switch` to `sw2`, and starts it.
Logs: `/tmp/l2-switch.log` on `sw2`.

Delete `// I AM NOT DONE` from both files, then press Enter. The assertions check
the two sentinels, h1 -> h3, unknown-unicast flooding to eth4, known unicast not
flooded in either direction, and VLAN10 not leaking into h4's VLAN20 port.

## Observe

```sh
docker exec <sw2> tcpdump -i eth4 -e -nn
docker exec <sw2> tcpdump -i eth3 -e -nn
docker exec <h1> ip neigh flush all
docker exec <h1> ip neigh replace 10.0.10.99 lladdr 02:00:00:00:10:99 nud permanent dev eth1
docker exec <h1> ping -c 1 -W 1 10.0.10.99
```

## Linux bridge mapping

| This exercise | Linux bridge (v6.12) |
|---|---|
| `br_fdb_update` / `br_fdb_find` | `net/bridge/br_fdb.c` |
| `br_handle_frame_finish` | `net/bridge/br_input.c` |
| `br_flood` / `br_forward` | `net/bridge/br_forward.c` |
| PVID and tag handling | `net/bridge/br_input.c`, `br_vlan.c` |

Source: <https://elixir.bootlin.com/linux/v6.12/source/net/bridge>

## Common pitfalls

- Keying the FDB by MAC only: VLAN10 and VLAN20 overwrite each other.
- Forgetting to skip the ingress port while flooding: the frame is copied back
  out the port it came from, producing duplicate traffic. `br_flood` must skip it
  explicitly.
- Forgetting `port_in_vlan()`: VLAN10 frames leak out h4's access port.
- Learning only on access ports: h1 arrives on the trunk, so h3's replies get
  flooded instead of forwarded.
