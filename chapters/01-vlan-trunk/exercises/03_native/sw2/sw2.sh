#!/bin/sh
# FAULT: sw2's trunk port has no PVID: the `vid 1` cleanup above also removes
# the default PVID, so untagged VLAN-20 frames from sw1 cannot be classified
# and are dropped before they reach h4. Fix the running switch.
for p in eth1 eth2 eth3; do
  for v in 1 10 20 30; do bridge vlan del dev $p vid $v 2>/dev/null || true; done
done
bridge vlan add dev eth1 vid 10
bridge vlan add dev eth1 vid 20   # carried, but NOT native
# eth1 trunk intentionally missing `vid 20 pvid untagged`
bridge vlan add dev eth2 vid 10 pvid untagged
bridge vlan add dev eth3 vid 20 pvid untagged
