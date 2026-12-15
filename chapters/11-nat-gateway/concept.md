# NAT 网关：从映射到连接跟踪

## 先看现象

在上一章的三层交换机上，`sw` 已经能让 VLAN 10 的 h1、h2 和 VLAN 20 的 h3 互相路由。现在把 srv 放进 VLAN 30，给它一个 WAN 地址 `203.0.113.10/24`，把 VLAN 30 当作公网侧。

h1 从源端口 41000 向 `203.0.113.10:9070` 发一个 UDP 包。没有 NAT 时，包会被送到 srv，但源地址是内网地址，srv 的回包找不到回去的路。加上 NAT 之后，h1 看到的是“正常收到了 srv 的回包”；而在 WAN 侧抓包，出方向源已经变成 `203.0.113.1:41000`，回方向目的又被改回 `192.168.10.11:41000`。与此同时，h2 用同一个源端口 41000 并发访问 srv，不会被分到同一个公网端口。

第一题只做有状态 UDP NAPT：维护 UDP 映射表、正反向索引、公网端口分配、校验和重算和空闲超时。第二题把这张表迁移到统一的 Conntrack，再增加 TCP 状态跟踪、双向索引和状态相关超时。

## 问题在哪

NAT 网关不是“把源 IP 改掉”的一次性动作。它必须在出方向记住一次转换用了哪个公网 IP 和端口，才能在回方向把目的地址还原；还必须区分哪条流量该 NAT、哪条不该 NAT。

流量是否做 NAT 不能看地址“像不像公网”，而要看它从哪个 zone 来、去哪个 zone。LAN → WAN 才做 SNAT，LAN → LAN 必须原样转发，WAN → LAN 只能还原已存在的映射，不能凭空建立新映射。回方向的 NAT 还必须发生在“目的 IP 是不是网关自己”的判断和路由查找之前，否则返回报文会先被当成发给 WAN SVI 的包处理掉。

UDP 没有连接建立和关闭，所以映射的“活着”完全靠时间：每次命中都要刷新过期时间，超时后同时从正向和反向索引里摘掉并回收端口。到了 TCP，只看时间不够，还要根据 SYN、SYN-ACK、FIN、RST 等标志位演化表项状态，并给不同状态配置不同超时。

## 先把术语说清楚

- **有状态 UDP NAPT**：UDP 没有 TCP 的状态机，但 NAT 仍维护映射表、刷新活动时间、超时删除和端口回收。
- **Mapping**：一个内网端点加远端端点与一个公网端点之间的转换关系。
- **Original tuple**：出方向报文在 SNAT 之前的完整五元组，是正向查表的键。
- **Translated tuple**：出方向报文在 SNAT 之后的完整五元组。
- **Reply tuple**：入方向报文在反向 NAT 之前的完整五元组，等于 `reverse(translated)`，是反向查表的键。
- **Zone**：接口所属的逻辑区域。本章只有 `LAN` 和 `WAN`，是否 NAT 由入 zone、出 zone 和协议共同决定。
- **Conntrack**：连接跟踪表项，保存双向查表键、NAT 绑定、状态和生命周期。第二期不是把“无状态 NAT”变成“有状态 NAT”，而是从简单 Mapping 演进到完整的连接跟踪模型。

## 机制：两个方向的 hook 与表演进

LAN → WAN 出方向：

```text
收包 → VLAN 准入 → 目的 MAC 是 LAN SVI → 三层转发
  → 查路由确定出口是 WAN
  → 按 original 查表：命中刷新时间；未命中分配公网端口并建表
  → 改写 IPv4 源 IP、传输层源端口和校验和
  → TTL-1、重算 IPv4 头校验和 → ARP → 重写二层头 → 从 WAN 口发出
```

WAN → LAN 入方向：

```text
收包 → VLAN 准入 → 目的 MAC 是 WAN SVI
  → 先做反向 NAT：按 reply/reverse(translated) 查表
  → 命中：改写 IPv4 目的 IP、传输层目的端口和校验和，再查路由
  → 未命中：目的为 WAN SVI 则本机消费，否则丢弃
```

表的演进是两期的主线。第一期条目保存 `original`、`translated` 和过期时间，正反向各挂一条哈希链；第二期改成 `original`、`reply`、`nat_binding`、`state`、两个方向的 FIN 位和状态相关超时，UDP 以 `CT_UDP` 状态继续留在同一张 Conntrack 表里。端口分配规则两期一致：优先保留原源端口，否则在范围内顺序找第一个空闲端口，占用按键 `(proto, public_ip, public_port)` 全局唯一。

## 实验边界

拓扑里有 `sw`、h1、h2、h3 和 srv。h1/h2 在 VLAN 10，h3 在 VLAN 20（用于验证 LAN → LAN 路由不做 NAT），srv 在 VLAN 30 的 WAN 侧，运行 UDP echo `9070` 和 TCP echo `8080`。交换机的端口、VLAN、SVI、zone、三层转发、校验和工具和 trace 都在框架里；第一题只改 `src/nat.c`，第二题只改 `src/conntrack.c`。不实现 Basic NAT、DNAT、端口转发、ICMP 转换、分片、IPv6、多 WAN 口、多线程或完整 TCP 协议栈状态机。
