# 02_l3_switch：参考实现

`src/l3.c` 是三层的完整实现：

- `arp_handle()`：学习发送者；目标 IP 是本机 SVI 时回 ARP Reply，并让原请求继续在
  VLAN 内泛洪。
- `l3_route_lookup()`：只含两条直连路由，按前缀长度选最长匹配。
- `arp_resolve()`：邻居表命中直接返回；未命中发 ARP 请求并丢弃当前帧，让主机重传。
- `l3_checksum()`：RFC 1071 的反码和。
- `l3_forward()`：查路由、TTL-1、重算校验和、改写源/目的 MAC，再按出口 VLAN 发出。

框架还提供 `l3_init()`（从 SVI 生成直连路由）、`switch_dispatch()`（ARP / IPv4 分流）、
`l3_svi_for_vid()` 和邻居表操作。

框架在 `src/l2.c` 里提供端口 VLAN、收包/准入、二层转发以及 `l2_send_port()`、
`l2_send_vlan()`、`l2_emit()`；`src/main.c` 只保留拓扑配置、端口打开和主循环；源 MAC 由
主循环在分流前统一调用 `l2_learn()`，二层转发不再重复学习。路由表和邻居表定义在
`src/l3.c`。

`src/l3.c` 是纯答案，不含 trace；`verify.sh` 和视频代码视图都使用它。动画/调试需要的
trace 事件在 `trace/l3.c.patch` 里，抓 trace 时在副本上应用：

```sh
cp solutions/10-software-switch/02_l3_switch/src/l3.c /tmp/l3.c
patch /tmp/l3.c < solutions/10-software-switch/02_l3_switch/trace/l3.c.patch
```

验证：

```sh
./verify.sh              # lint + 覆盖答案 + clablings test + 还原
./verify.sh --negative   # 骨架失败，答案通过
./verify.sh --keep       # 只覆盖答案，打印手动命令
```
