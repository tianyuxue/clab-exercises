# 02_l3_switch

第一题的二层交换机已经能转发。现在 `sw` 还要当网关：

```text
h1 (VLAN10) ── sw ── h3 (VLAN20)
10.0.10.1            10.0.20.1
gw .254              gw .254
```

VLAN10 的 SVI 是 `10.0.10.254/24`，VLAN20 是 `10.0.20.254/24`。h1 ping h3 时，
h1 先把帧发给 VLAN10 的 SVI；交换机查路由、解析 h3 的 MAC、减 TTL、重写二层头，
再从 VLAN20 发出去。

## 只改一个文件

`src/l3.c` 里五个 TODO：

| 函数 | 做什么 |
|---|---|
| `arp_handle()` | 学发送者；问本机 SVI 时回 ARP Reply；给 SVI 的 Reply 消费掉 |
| `l3_route_lookup()` | 在直连路由表里做最长前缀匹配 |
| `arp_resolve()` | 查邻居表；没有就发 ARP 请求并返回失败 |
| `l3_checksum()` | RFC 1071 反码和 |
| `l3_forward()` | 查路由、TTL-1、重算校验和、改写 MAC、发出 |

这一期把二层功能统一收进 `src/l2.c` / `src/l2.h` 模块（`l2_ingress`、`l2_learn`、`l2_forward`、`l2_send_*`、`l2_emit` 等），作为框架提供；源 MAC 学习仍由 `src/main.c` 主循环在分流前调用 `l2_learn()`。

`src/l2.c` 负责端口 VLAN、收包解析/准入、FDB、二层转发和发送；`src/main.c` 只保留拓扑配置、端口打开和主循环；`src/l3.c` 对外提供三层功能，并提供 `l3_init()`、SVI 查找、邻居表和 ARP/IPv4 分流等框架代码。

## 数据路径

```text
收到帧 → l2_ingress → l2_learn → switch_dispatch
  ├─ ARP → arp_handle
  ├─ IPv4 且目的 MAC 是 SVI → l3_handle_frame → l3_forward
  └─ 其它 → l2_forward（二层转发）
```

本期不实现本机 IP 协议栈：目的 IP 等于 SVI 地址的报文会被直接丢弃，不参与转发。
发给 SVI 自身地址的 ping，不会被当成主机处理。

ARP 广播是特别的：它既要在 VLAN 内泛洪，也要交给 `arp_handle()`；`arp_handle()` 返回
`false` 就是为了让原请求继续走二层。

邻居学习只接受发送方 IP 非零、且落在该 VLAN 直连网段内的 ARP。它过滤明显不合理的
地址，不是防伪造：伪造一个同网段地址仍然会被接受。

## 常见坑

- 目的 MAC 不是 SVI 也交给三层：同 VLAN 的单播会被错误地路由。
- ARP 未解析时不丢包：帧会带着全 0 的目的 MAC 被发出去。
- 改了 TTL 不重算校验和：主机会丢掉这个包，ping 看起来像随机失败。
- 源 MAC 不改：h3 会把回包发给 h1 的 MAC，而不是交换机的 SVI。
- `l3_route_lookup` 不选最长前缀：现在只有两条 /24，暂时看不出问题，但写法要对。

## 验证

```sh
make
```

`clablings` 会构建 `l3-switch`、下发到 `sw` 并启动。trace 在 `/tmp/trace.jsonl`，
日志在 `/tmp/l3-switch.log`。断言会检查跨 VLAN ping、ARP 应答/解析、源 MAC、TTL、
TTL=1 丢弃，以及原有的二层转发。
