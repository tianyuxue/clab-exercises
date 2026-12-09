# 02_l3_switch：参考实现

`src/l3.c` 是三层的完整实现：

- `arp_handle()`：学习发送者；目标 IP 是本机 SVI 时回 ARP Reply，并让原请求继续在
  VLAN 内泛洪。
- `l3_route_lookup()`：只含两条直连路由，按前缀长度选最长匹配。
- `arp_resolve()`：邻居表命中直接返回；未命中发 ARP 请求并丢弃当前帧，让主机重传。
- `l3_checksum()`：RFC 1071 的反码和。
- `l3_forward()`：查路由、TTL-1、重算校验和、改写源/目的 MAC，再按出口 VLAN 发出。

框架还提供 `l3_init()`（从 SVI 生成直连路由）和 `switch_dispatch()`（ARP / IPv4 分流）。

框架在 `src/main.c` 里提供 SVI 表、路由表、邻居表、`l2_send_port()`、
`l2_send_vlan()` 和 `l2_emit()`；收包、VLAN 准入、二层转发沿用第一题。源 MAC 由
`main.c` 在分流前统一调用 `l2_learn()`，二层转发不再重复学习。

验证：

```sh
./verify.sh              # lint + 覆盖答案 + clablings test + 还原
./verify.sh --negative   # 骨架失败，答案通过
./verify.sh --keep       # 只覆盖答案，打印手动命令
```
