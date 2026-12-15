# 02_tcp_conntrack

在第一期 UDP NAPT 的基础上实现**统一 Conntrack 表和 TCP 状态跟踪**，只修改 `src/conntrack.c`。

拓扑和地址与第一期相同：

```text
h1 (VLAN10) 192.168.10.11/24 ── sw:eth1 ┐
h2 (VLAN10) 192.168.10.12/24 ── sw:eth2 ├─ 交换机 sw（3 个 SVI）
h3 (VLAN20) 192.168.20.13/24 ── sw:eth4 ┘   VLAN10 192.168.10.254（LAN）
srv (VLAN30) 203.0.113.10/24 ── sw:eth3     VLAN20 192.168.20.254（LAN）
                                            VLAN30 203.0.113.1（WAN）
```

`srv` 同时运行 UDP echo `9070/udp` 和 TCP echo `8080/tcp`。TCP echo 原样返回收到的数据。

## 已经接好的框架

`src/nat.c` 已经改造成统一处理 UDP/TCP 的 NAT 层，学员不需要修改：

- `nat_outbound()` 解析 IPv4 + UDP/TCP，查 `ct_lookup_original()`；未命中时 UDP 直接建
  `CT_UDP`，TCP 只允许初始 SYN（`SYN=1 && ACK=0 && RST=0 && FIN=0`）建 `CT_NEW`，否则丢弃并
  trace `ct_syn_required`；新建时分配条目和公网端口、填写 `original` / `reply` / `nat`，调用
  `ct_insert()` 和 `ct_update()` 初始化计时；命中时先 `ct_update()` 再 `nat_snat()`。
- `nat_inbound()` 解析 IPv4 + UDP/TCP，按完整的 `reply` 五元组调用 `ct_lookup_reply()`；命中后
  先 `ct_update()` 再 `nat_reverse()`，未命中返回 `false`，由 `l3_handle_frame()` 决定本机消费
  或丢弃。
- `main.c` 启动时调用 `ct_init()` 和 `nat_init()`，主循环每轮调用 `ct_expire(now_ms())`。
- 端口分配仍按 `(proto, public_ip, public_port)` 全局唯一，优先保留源端口，否则顺序扫描
  `[NAT_PORT_MIN, NAT_PORT_MAX]`；过期条目会先被 `ct_expire()` 回收，端口才能复用。
- 第一期的 `nat_entry` 独立表和 `nat_snapshot` 已删除，UDP 和 TCP 共用 `ct_entries` 池和
  `conntrack_entry`。

`src/nat.h` 只保留公共 `flow_tuple` / `nat_binding` / `nat_config` 类型和
`nat_outbound()` / `nat_inbound()` hook；`src/conntrack.h` 固定了 `conntrack_entry`、
`ct_state`、`ct_dir`、API 原型和常量。

## 只改一个文件：`src/conntrack.c`

| 函数 | 职责 |
|---|---|
| `ct_init()` | 读取并校验超时环境变量（见下表，缺省值见 `conntrack.h`）；清空条目池、两个桶数组和 next 指针 |
| `ct_lookup_original()` | 用完整 `original` 五元组在正向哈希桶中查找；不刷新时间 |
| `ct_lookup_reply()` | 用完整 `reply` 五元组在反向哈希桶中查找；不刷新时间 |
| `ct_alloc()` | 找到第一个 `used == 0` 的池槽，清零并标记 `used = 1`（保留），`next_orig` / `next_reply = -1`；池满返回 `NULL` |
| `ct_insert()` | 按 `original` 和 `reply` 同时挂入正反向哈希链，两个索引指向同一个条目池槽 |
| `ct_remove()` | 从两个哈希链同时摘除，`used = 0`，重置 next 指针；对未插入的保留条目也要安全 |
| `ct_update()` | UDP 只刷新时间；TCP 按 flags 更新状态和两个方向的 FIN 位，再刷新 `last_seen_ms` / `expires_at_ms`；状态或 FIN 位变化返回 `true` |
| `ct_timeout_ms()` | 按协议/状态返回毫秒超时 |
| `ct_expire()` | 扫描 `used && expires_at_ms <= now_ms` 的条目：emit `ct_expire`，`ct_remove()`，emit `ct_destroy` |
| `ct_snapshot()` | 按池顺序导出 `used` 条目，供测试和调试使用（接口没有 `now` 参数，过期条目由 `ct_expire()` 回收） |

## 数据结构与双索引

- 固定条目池 `ct_entries[CT_MAX_ENTRIES]`（256），两个桶数组
  `orig_buckets[CT_HASH_BUCKETS]` 和 `reply_buckets[CT_HASH_BUCKETS]`（64），桶头存条目下标，
  `-1` 表示空。`ct_entries` 定义在 `conntrack.c` 中并在 `conntrack.h` 声明，框架用池下标 +
  1 作为稳定的 trace `entry_id`。
- 每个条目用 `next_orig` / `next_reply` 同时挂在两条哈希链上。删除、过期或新建失败释放时
  **必须同时从两个索引摘除**，否则反向查表会命中残留条目，公网端口也会泄漏。
- `original` 是出方向 SNAT 前的完整五元组：`(proto, 内网源 IP:源端口, 远端目的 IP:目的端口)`。
- `reply = reverse(translated)`，其中 `translated` 把 `original` 的源端替换成
  `(nat.public_ip, nat.public_port)`；因此 `reply` 是入方向反向 NAT 前的五元组：
  `(proto, 远端 IP:远端端口, 公网 IP:公网端口)`。
- 哈希可用对 tuple 五个字段按固定顺序做的 FNV-1a；查表必须逐字段完整比较，不能只按公网端口
  匹配。`ct_lookup_*()` 只查找，不负责过期；主循环和新建表项前的 `ct_expire()` 负责回收。

## TCP 简化状态机

| 事件 | 状态变化 |
|---|---|
| 出方向初始 SYN（未命中新建） | `CT_NEW` |
| 重传 SYN（已命中 `original`） | 保持 `CT_NEW`，只刷新时间 |
| 返回方向 SYN-ACK（命中 `reply`，`CT_NEW`） | `CT_NEW → CT_ESTABLISHED` |
| 后续 ACK / 双向数据 | 保持原状态，刷新 `last_seen_ms` / `expires_at_ms` |
| 任一方向 FIN | 置该方向 `original_fin_seen` / `reply_fin_seen`，进入 `CT_FIN_SEEN`（第一个 FIN 不删除） |
| 双向 FIN 都出现 | `CT_FIN_SEEN → CT_CLOSED` |
| 任一方向 RST | `→ CT_RESET`（由较短 RST 超时回收，不立即删除） |
| UDP 任一方向 | 保持 `CT_UDP`，只刷新时间 |

`ct_update()` 的不变式：先完成状态/FIN 位变化，再设置
`last_seen_ms = now_ms`、`expires_at_ms = now_ms + ct_timeout_ms(e)`。`ct_timeout_ms()` 根据当前
状态选择超时：`CT_UDP → udp`、`CT_NEW → syn`、`CT_ESTABLISHED → est`、`CT_FIN_SEEN → fin`、
`CT_CLOSED → closed`、`CT_RESET → rst`。

## 超时配置

`ct_init()` 读取下列环境变量（1 秒起；非法或缺省时回退默认值）：

| 环境变量 | 含义 | 默认 | 实验值 |
|---|---|---|---|
| `NAT_UDP_TIMEOUT_SEC` | UDP / `CT_UDP` | 120 | 5 |
| `NAT_TCP_SYN_TIMEOUT_SEC` | `CT_NEW` | 30 | 3 |
| `NAT_TCP_EST_TIMEOUT_SEC` | `CT_ESTABLISHED` | 300 | 30 |
| `NAT_TCP_FIN_TIMEOUT_SEC` | `CT_FIN_SEEN` | 30 | 3 |
| `NAT_TCP_CLOSED_TIMEOUT_SEC` | `CT_CLOSED` | 10 | 3 |
| `NAT_TCP_RST_TIMEOUT_SEC` | `CT_RESET` | 5 | 2 |

`ct_init()` 从 `NAT_UDP_TIMEOUT_SEC` 读取 UDP / `CT_UDP` 超时（其余五个变量对应 TCP 状态）。
框架里的 `nat_init()` 读取 `NAT_PORT_MIN` / `NAT_PORT_MAX` 供端口分配使用；它也会解析
`NAT_UDP_TIMEOUT_SEC`，但 UDP 超时以 `ct_init()` 的配置为准。

## Trace 约定

`nat.c` 产生 `ct_lookup`（`dir=orig|reply`, `tuple`, `hit`, `entry_id`）、`ct_create`
（`entry_id`, `proto`, `original`, `reply`, `public_ip`, `public_port`, `state`）、`ct_state`
（`old_state`, `new_state`, `original_fin_seen`, `reply_fin_seen`）以及 `nat_alloc` /
`nat_translate` / `nat_drop`。

`ct_expire()` 负责产生：

- `ct_expire`：`entry_id`（池下标 + 1）、`proto`、`tuple`（`proto:src_ip:src_port->dst_ip:dst_port`）、`reason="timeout"`；
- `ct_destroy`：`entry_id`、`reason="timeout"`，在从两个索引摘除并释放后产生。

## 常见坑

- **只摘一个索引**：过期或删除后反向链还指向池槽，后续 `ct_lookup_reply()` 可能命中错误条目，
  端口也无法复用。
- **只按公网端口查反向键**：必须比较完整 `reply` 五元组（远端 IP/端口 + 公网 IP/端口）。
- **`ct_alloc()` 不标记保留**：连续分配可能返回同一槽；池满要返回 `NULL`，插入失败要释放。
- **UDP 也用 TCP 超时**：`CT_UDP` 必须使用 UDP 超时（实验值 5 秒），不能用 SYN 的 3 秒。
- **RST 立即删除**：RST 只把状态置为 `CT_RESET`，等待 `NAT_TCP_RST_TIMEOUT_SEC` 再回收。
- **第一个 FIN 就删除**：必须先进入 `CT_FIN_SEEN` 并保留表项，等双向 FIN 才 `CT_CLOSED`。
- **时间戳刷新顺序**：若先按旧状态算 `expires_at_ms` 再改状态，新状态的超时会不生效。

## 观察和验证

```sh
make                    # 构建 nat-gateway
sh tests/run.sh         # C 单元测试：双索引、UDP 刷新、TCP 状态机、RST、过期、超时表
```

`clablings` 会构建并下发到 `sw`，以实验超时环境变量和端口范围 41000–41999 启动，trace 在
`/tmp/trace.jsonl`，日志在 `/tmp/nat-gateway.log`，抓包为 `/tmp/eth1.pcap` …
`/tmp/eth4.pcap`。

手动观察：

```sh
# 查看 Conntrack 事件
docker exec <sw> sh -c 'grep -E "\"ev\":\"ct_(lookup|create|state|expire|destroy)\"" /tmp/trace.jsonl'

# 查看 WAN 侧 TCP 转换
docker exec <sw> tcpdump -r /tmp/eth3.pcap -nn "tcp and port 8080"

# 用 tshark 校验转换后的 IPv4/TCP 校验和
docker exec <sw> tshark -r /tmp/eth3.pcap -o ip.check_checksum:TRUE \
  -o tcp.check_checksum:TRUE -Y "tcp and src host 203.0.113.1" \
  -T fields -e ip.checksum.status -e tcp.checksum.status

# h1 从固定源端口 42000 建立 TCP 连接并发送 hello
docker exec <h1> python3 -c '
import socket
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("0.0.0.0", 42000)); s.settimeout(4)
s.connect(("203.0.113.10", 8080)); s.sendall(b"hello")
print(s.recv(4096)); s.close()'
```

集成断言覆盖：`conntrack.c` sentinel、TCP 三次握手与 echo、WAN/LAN pcap 五元组和 IPv4/TCP
校验和、trace `ct_create`/`ct_state`/双向 lookup 同一 `entry_id`、双向数据保持
`CT_ESTABLISHED`、FIN 双向关闭到 `CT_CLOSED` 与回收、RST 到 `CT_RESET` 与源端口复用、
孤立 ACK/FIN/RST/SYN-ACK 被丢弃（`ct_syn_required`）且不建表、同源端口重传 SYN 复用同一
表项和公网端口、UDP 回包/并发/超时回归、同源端口 TCP 并发（源端口 41000）分配
41000/41001 不串包，以及 trace 泄漏和异常丢包检查。
