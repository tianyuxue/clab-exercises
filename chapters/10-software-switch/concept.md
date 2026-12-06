# 软件交换机：从二层到三层

## 先看现象

`sw` 上的 `eth1..eth4` 不接 Linux bridge。四个口直接暴露给一个用户态程序，帧进来之后怎么处理，全由这个程序决定。

第一题先把二层跑起来：h1 和 h2 在 VLAN 10，h3 在 VLAN 20，h4 是 trunk 主机。写完之后，h1 能通 h2，h4 的两个子接口各自能通本 VLAN，VLAN 10 的帧不会从 VLAN 20 的口出去。

第二题在同一个程序上增加三层：h1 把 10.0.10.254 当网关，h3 把 10.0.20.254 当网关。程序要自己应答 ARP、查直连路由、减 TTL、重算校验和、改写二层头，让 h1 和 h3 跨 VLAN 通。

## 问题在哪

交换机不是“把帧从 A 口搬到 B 口”这么简单。它得先知道帧属于哪个 VLAN，再按 `(MAC, VID)` 记住源地址；目的地址查不到时只能泛洪，查得到时只能从学习到的那个口出去。

加了三层之后，问题变成两条路径：目的 MAC 不是本机，就继续走二层；目的 MAC 是本机 SVI，或者 ARP 问的是 SVI 地址，就交给三层处理。三层还要回答“下一跳是谁”“从哪个 VLAN 出去”“TTL 减到 0 怎么办”。

## 先把术语说清楚

- **FDB（forwarding database）**：MAC 地址表，键是 `(MAC, VID)`，值是端口。
- **PVID**：access 口给无标签帧补的 VLAN ID。
- **Trunk**：多个 VLAN 共享的链路，帧带 802.1Q 标签。
- **SVI（switch virtual interface）**：交换机上某个 VLAN 的三层接口，有 IP 和 MAC。
- **ARP Responder**：主机问 SVI 的 IP 时，交换机替自己回答 MAC。
- **ARP Resolver**：交换机要往某个 IP 发包，先查邻居表；没有就发 ARP 问。
- **LPM（longest prefix match）**：路由表里选前缀最长的那条。
- **TTL**：每经过一个三层设备减 1，减到 0 就丢弃。

## 机制：一条帧的两条路径

```text
收包 → VLAN 准入 → 目的 MAC 是不是本机 SVI？
  ├─ 是：ARP / IPv4 交给三层
  │    查路由 → 查邻居 → TTL-1 → 重算校验和 → 重写 MAC → 从出口 VLAN 发出
  └─ 否：二层转发
       学源 MAC → 查 FDB → 命中单播 / 未命中或广播泛洪
```

广播 ARP 同时走两条路：VLAN 内泛洪，以及交给本机 ARP 处理。这是二层数据面和三层本地协议处理最容易混淆的地方。

## 实验

第一题只改 `src/br_fdb.c` 和 `src/br_forward.c`；第二题只改 `src/br_l3.c`。收发包、802.1Q 解析/插入、端口配置和 trace 都在框架里。
