# 02_tcp_conntrack

在第一期 UDP NAPT 的基础上实现**统一 Conntrack 的报文决策和 TCP 状态跟踪**，只修改 `src/conntrack.c`。

> 本章复用三层交换机的转发框架，`sw` 同时扮演 VLAN 网关和 LAN/WAN 边界网关。NAT 是路由器/网关边界上的功能，WAN 直连是聚焦 NAT 原理的简化；框架定位和后续演进见 `../../concept.md` 的「框架定位与后续演进」。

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

框架已经提供 Conntrack 表的存储和增查改删，以及报文解析和 NAT 改写；学员只需要写“什么时候查表、建表、更新、回收”的决策逻辑，以及 TCP 状态机和状态超时。

`src/ct_table.c` 提供表脚手架：

- 固定条目池 `ct_entries[CT_MAX_ENTRIES]`、正反向桶数组和 `ct_init()`；
- `ct_lookup_original()`、`ct_lookup_reply()`：按完整五元组查正反向索引，不刷新时间；
- `ct_alloc()`、`ct_insert()`、`ct_remove()`：条目分配、双索引挂链和摘链；
- `ct_expire()`、`ct_snapshot()`：过期回收和快照导出；
- `ct_init()` 读取并校验超时环境变量（见下表），结果放在 `ct_timeout_cfg`。

`src/nat_port.c` 提供 `nat_init()` 和 `nat_allocate_port()`：端口占用键是
`(proto, public_ip, public_port)`，优先保留源端口，否则在 `[NAT_PORT_MIN, NAT_PORT_MAX]`
顺序扫描。

`src/nat.c` 提供 IPv4/UDP/TCP 解析、`nat_snat()` / `nat_reverse()` 和校验和：

- `nat_outbound()` 解析出向报文后调用 `ct_outbound()`；如果返回可转发条目，就做 SNAT；
- `nat_inbound()` 解析入向报文后调用 `ct_inbound()`；命中才做反向 NAT，未命中返回 `false`；
- 解析失败、非初始 SYN、表满、端口耗尽等情况由框架记录 drop trace。

`main.c` 启动时调用 `ct_init()` 和 `nat_init()`，主循环每轮调用 `ct_expire(now_ms())`。
第一期的 `nat_entry` 独立表和 `nat_snapshot` 已删除，UDP 和 TCP 共用 `ct_entries` 池和
`conntrack_entry`。

`src/nat.h` 保留公共 `flow_tuple` / `nat_binding` / `nat_config` 类型、
`nat_outbound()` / `nat_inbound()` hook，以及报文字段读写、校验和、环境变量解析辅助函数；
`src/conntrack.h` 固定了 `conntrack_entry`、`ct_state`、`ct_direction`、API 原型、常量和超时配置结构。

## 只改一个文件：`src/conntrack.c`

| 函数 | 职责 |
|---|---|
| `ct_outbound()` | 用 `original` 查表：命中则 `ct_update()` 并返回条目；未命中时只允许 UDP 或初始 TCP SYN 建表（新建前 `ct_expire()`、`ct_alloc()`、`nat_allocate_port()`，填写 `original` / `reply` / `nat` / 初始状态并 `ct_insert()`），否则返回对应的 DROP 状态 |
| `ct_inbound()` | 用 `reply` 查表：未命中返回 `NULL`，不能新建条目；命中后 `ct_update()` 并返回条目供反向 NAT |
| `ct_update()` | UDP 只刷新时间；TCP 按 flags 更新状态和两个方向的 FIN 位，再刷新 `last_seen_ms` / `expires_at_ms`；状态或 FIN 位变化返回 `true` |
| `ct_timeout_ms()` | 按协议/状态从 `ct_timeout_cfg` 返回毫秒超时 |

## 数据结构与双索引

- 固定条目池 `ct_entries[CT_MAX_ENTRIES]`（256），两个桶数组（64 桶）和 `ct_timeout_cfg`
  在框架 `ct_table.c` 中定义；表操作保证条目同时挂在正反向索引上，并原子地从两边摘除。
- 池下标 + 1 可作为参考实现和工具的稳定 `entry_id`。
- `original` 是出方向 SNAT 前的完整五元组：`(proto, 内网源 IP:源端口, 远端目的 IP:目的端口)`。
- `reply = reverse(translated)`，其中 `translated` 把 `original` 的源端替换成
  `(nat.public_ip, nat.public_port)`；因此 `reply` 是入方向反向 NAT 前的五元组：
  `(proto, 远端 IP:远端端口, 公网 IP:公网端口)`。
- 查表必须比较完整五元组，不能只按公网端口匹配；这由框架 `ct_table.c` 保证。
  `ct_lookup_*()` 只查找，不负责过期；主循环和新建表项前的 `ct_expire()` 负责回收。

## TCP 简化状态机

| 事件 | 状态变化 |
|---|---|
| 出方向初始 SYN（未命中新建） | `CT_STATE_NEW` |
| 重传 SYN（已命中 `original`） | 保持 `CT_STATE_NEW`，只刷新时间 |
| 返回方向 SYN-ACK（命中 `reply`，`CT_STATE_NEW`） | `CT_STATE_NEW → CT_STATE_ESTABLISHED` |
| 后续 ACK / 双向数据 | 保持原状态，刷新 `last_seen_ms` / `expires_at_ms` |
| 任一方向 FIN | 置该方向 `original_fin_seen` / `reply_fin_seen`，进入 `CT_STATE_FIN_SEEN`（第一个 FIN 不删除） |
| 双向 FIN 都出现 | `CT_STATE_FIN_SEEN → CT_STATE_CLOSED` |
| 任一方向 RST | `→ CT_STATE_RESET`（由较短 RST 超时回收，不立即删除） |
| UDP 任一方向 | 保持 `CT_STATE_UDP`，只刷新时间 |

`ct_update()` 的不变式：先完成状态/FIN 位变化，再设置
`last_seen_ms = now_ms`、`expires_at_ms = now_ms + ct_timeout_ms(e)`。`ct_timeout_ms()` 根据当前
状态选择超时：`CT_STATE_UDP → udp`、`CT_STATE_NEW → syn`、`CT_STATE_ESTABLISHED → est`、`CT_STATE_FIN_SEEN → fin`、
`CT_STATE_CLOSED → closed`、`CT_STATE_RESET → rst`。

## 超时配置

`conntrack.h` 提供的 `ct_init()` 读取下列环境变量（1 秒起；非法或缺省时回退默认值）：

| 环境变量 | 含义 | 默认 | 实验值 |
|---|---|---|---|
| `NAT_UDP_TIMEOUT_SEC` | UDP / `CT_STATE_UDP` | 120 | 5 |
| `NAT_TCP_SYN_TIMEOUT_SEC` | `CT_STATE_NEW` | 30 | 3 |
| `NAT_TCP_EST_TIMEOUT_SEC` | `CT_STATE_ESTABLISHED` | 300 | 30 |
| `NAT_TCP_FIN_TIMEOUT_SEC` | `CT_STATE_FIN_SEEN` | 30 | 3 |
| `NAT_TCP_CLOSED_TIMEOUT_SEC` | `CT_STATE_CLOSED` | 10 | 3 |
| `NAT_TCP_RST_TIMEOUT_SEC` | `CT_STATE_RESET` | 5 | 2 |

`ct_init()` 从 `NAT_UDP_TIMEOUT_SEC` 读取 UDP / `CT_STATE_UDP` 超时（其余五个变量对应 TCP 状态），
结果写入 `ct_timeout_cfg`。框架里的 `nat_init()` 读取 `NAT_PORT_MIN` / `NAT_PORT_MAX` 供端口
分配使用；它也读取 `NAT_UDP_TIMEOUT_SEC`，但 UDP 超时以 `ct_timeout_cfg` 为准。

## Trace（动画/参考实现）

框架会按 `--trace` 输出事件：`ct_table.c` 产生 `ct_expire` / `ct_destroy`，`nat.c` 产生
`nat_translate` / `nat_drop`。参考实现在 `trace/conntrack.c.patch` 中为
`ct_outbound()` / `ct_inbound()` 添加 `ct_lookup` / `ct_create` / `ct_state` / `nat_alloc`，
仅供动画和调试使用。学员实现 `conntrack.c` 时**不需要**产生任何 trace 事件，判分断言也不检查 trace。

## 常见坑

- **TCP 非初始 SYN 也建表**：出方向未命中时，TCP 只允许 `SYN=1 && ACK=0 && RST=0 && FIN=0` 建 `CT_STATE_NEW`，孤立 ACK/FIN/RST/SYN-ACK 必须返回 `CT_OUTBOUND_DROP_SYN`。
- **入方向新建表项**：`ct_inbound()` 只能查 `reply` 并更新命中条目，未命中返回 `NULL`，不能创建反向映射。
- **端口分配失败忘记释放槽位**：`ct_alloc()` 已经保留槽位，`nat_allocate_port()` 失败时必须 `ct_remove(e)` 再返回 `CT_OUTBOUND_DROP_PORT`。
- **忘了先回收过期条目**：新建前先调用 `ct_expire(now_ms)`，否则过期条目仍占端口，可能误判端口耗尽。
- **UDP 也用 TCP 超时**：`CT_STATE_UDP` 必须使用 UDP 超时（实验值 5 秒），不能用 SYN 的 3 秒。
- **RST 立即删除**：RST 只把状态置为 `CT_STATE_RESET`，等待 `NAT_TCP_RST_TIMEOUT_SEC` 再回收。
- **第一个 FIN 就删除**：必须先进入 `CT_STATE_FIN_SEEN` 并保留表项，等双向 FIN 才 `CT_STATE_CLOSED`。
- **时间戳刷新顺序**：若先按旧状态算 `expires_at_ms` 再改状态，新状态的超时会不生效。

## 观察和验证

```sh
make                    # 构建 nat-gateway
sh tests/run.sh         # C 单元测试：双索引、UDP 刷新、TCP 状态机、RST、过期、超时表
```

`clablings` 会构建并下发到 `sw`，以实验超时环境变量和端口范围 41000–41999 启动，日志在
`/tmp/nat-gateway.log`，抓包为 `/tmp/eth1.pcap` … `/tmp/eth4.pcap`。框架会按 `--trace`
写 `/tmp/trace.jsonl`；参考实现的 `ct_lookup` / `ct_create` / `ct_state` / `nat_alloc`
需要应用 `trace/conntrack.c.patch`，学员代码可以忽略。

手动观察：

```sh
# 查看参考实现的 Conntrack trace 事件（可选；需先应用 trace/conntrack.c.patch）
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
校验和、双向数据保持连接、FIN 双向关闭与等待回收、RST 超时与源端口复用、孤立
ACK/FIN/RST/SYN-ACK 发送回归、同源端口重传 SYN 共用同一个公网端口、UDP 回包/并发/超时
回归、同源端口 TCP 并发（源端口 41000）分配 41000/41001 不串包。`tests/run.sh` 的 C 单测
覆盖双索引、TCP 状态机、RST、过期和超时表。判分不要求 trace。
