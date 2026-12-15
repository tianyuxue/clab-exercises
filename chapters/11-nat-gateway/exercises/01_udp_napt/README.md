# 01_udp_napt

在软件三层交换机上实现**有状态的 UDP NAPT**，只修改 `src/nat.c`。

拓扑和地址：

```text
h1 (VLAN10) 192.168.10.11/24 ── sw:eth1 ┐
h2 (VLAN10) 192.168.10.12/24 ── sw:eth2 ├─ 交换机 sw（3 个 SVI）
h3 (VLAN20) 192.168.20.13/24 ── sw:eth4 ┘   VLAN10 192.168.10.254（LAN）
srv (VLAN30) 203.0.113.10/24 ── sw:eth3     VLAN20 192.168.20.254（LAN）
                                            VLAN30 203.0.113.1（WAN）
```

`srv` 在 `203.0.113.10:9070/udp` 运行 echo 服务：收到 `data` 回 `echo:<data>`。
h1/h2 通过默认网关访问 `srv`；WAN 侧的返回报文初始目的 IP 是 WAN SVI 地址
`203.0.113.1`，必须在“发给本机地址”的判断之前做反向 NAT，才能还给内网主机。

## 只改一个文件

`src/nat.c` 里有 10 个函数，`src/nat.h` 固定了数据结构和接口，其它框架文件不要修改：

| 函数 | 职责 |
|---|---|
| `nat_init()` | 读取 `NAT_UDP_TIMEOUT_SEC`、`NAT_PORT_MIN`、`NAT_PORT_MAX`（缺省 `120`、`41000`、`41999`），清空条目池、双哈希桶和计数器 |
| `nat_lookup_outbound()` | 用 `original` 五元组查正向索引；命中刷新 `last_seen_ms`、`expires_at_ms` |
| `nat_lookup_reply()` | 用 `reverse(translated)` 查反向索引；命中刷新时间 |
| `nat_allocate_port()` | 按全局唯一规则分配公网端口，写回 `port_out` |
| `nat_outbound()` | LAN → WAN 编排：校验 zone、解析 IPv4/UDP、查表或建表、调用 `nat_snat()`；失败返回 `false` 丢包 |
| `nat_inbound()` | WAN → LAN 解析 IPv4/UDP，查反向索引；命中调用 `nat_reverse()` 返回 `true`，未命中不改包返回 `false` |
| `nat_snat()` | 改写 IPv4 源地址、UDP 源端口和 UDP 校验和 |
| `nat_reverse()` | 改写 IPv4 目的地址、UDP 目的端口和 UDP 校验和 |
| `nat_age()` | 扫描并删除 `expires_at_ms <= now_ms` 的条目，同时从正反向索引摘除 |
| `nat_snapshot()` | 导出当前有效条目，供测试、调试和断言观察 |

## 数据结构和双索引

- 固定条目池 `nat_entries[NAT_MAX_ENTRIES]`（256），两个桶数组
  `orig_buckets[NAT_HASH_BUCKETS]` 和 `reply_buckets[NAT_HASH_BUCKETS]`（64），
  桶头存条目下标，`-1` 表示空。
- 每个条目用 `next_orig` / `next_reply` 同时挂在两条哈希链上。删除或过期时
  **必须同时从两个索引摘除**，否则反向查表会命中已释放条目，端口也会泄漏。
- 正向 key 是 `original`：`(proto, 内网源 IP:源端口, 远端目的 IP:目的端口)`。
- `translated` 是把 `original` 的源端替换成 `(WAN SVI 公网 IP, 公网端口)` 得到。
- 反向 key 是 `reverse(translated)`：`(proto, 远端目的 IP:目的端口, 公网 IP:公网端口)`。
  比较必须逐字段完整比较，不能只按公网端口查表，否则伪造源地址/源端口也能命中。
- 哈希可用对 tuple 各字段固定顺序做的 FNV-1a；比较逐字段完整相等。
- 查表时按 `now_ms()` 做惰性过期；主循环每轮还调用 `nat_age(now_ms())`。
- 表满时先清理过期条目；仍然满就拒绝新建并 trace，不淘汰活动条目。

## 端口分配规则

- 占用判定键是 `(proto, public_ip, public_port)`，全表生效，不看远端地址。
- `preferred`（即原始源端口）在 `[port_min, port_max]` 内且空闲时优先保留；
  否则从 `port_min` 到 `port_max` 顺序找第一个空闲端口。
- 不做随机分配、不动态扩范围、不做 EIM 跨远端复用。同一内网源端口访问不同
  远端会得到不同公网端口。
- 找不到端口：拒绝新建并 trace `nat_alloc ok=false reason=port_exhausted`，丢弃当前包。
- 端口回收只能发生在条目过期/删除并同时从两个索引摘除之后。

## 校验和规则

- NAT 负责在修改 IP 地址或端口后**完整重算** UDP 校验和：IPv4 伪首部（源/目的 IP、
  协议 17、UDP 长度）+ UDP 头 + 负载一起做 RFC 1071 反码和；结果为 0 时写 `0xffff`。
- 读取原 UDP checksum，如果原来是 `0x0000`，改写后**保持 `0x0000`**，不要写入非零值。
  出方向和入方向都要遵守。
- NAT 不负责 IPv4 头校验和；`l3_forward()` 在 NAT 和 TTL 递减全部完成后统一计算一次。
- 只支持标准 IPv4 头（`ihl >= 5`，按 `ihl * 4` 定位传输层）和 UDP；分片、畸形包、
  非 UDP（例如 TCP）在出方向返回 `false` 并 trace 对应原因。

## Trace 约定

`--trace` 输出 JSONL，每条事件都有公共字段 `seq/t_us/ev/code`；`nat.c` 需要按下列时机和字段调用 trace：

| 事件 `ev` | 关键字段 | 触发点 |
|---|---|---|
| `nat_outbound_lookup` | `id`, `dir`（`out`）, `tuple`, `hit` | 出方向正向查表后 |
| `nat_alloc` | `id`, `proto`, `requested_port`, `public_ip`, `allocated_port`, `ok`, `reason` | 端口分配后（成功 `reason="ok"`；耗尽 `ok=false reason="port_exhausted"`） |
| `nat_insert` | `id`, `entry_id`, `original`, `translated`, `public_port`（整数） | 新建并插入正反向索引后 |
| `nat_translate` | `id`, `dir`（`out` / `in`）, `tuple_before`, `tuple_after` | `nat_snat()` / `nat_reverse()` 改写后 |
| `nat_inbound_lookup` | `id`, `tuple`, `hit`, `reason` | WAN 入方向反向查表后（未命中 `reason="no_mapping"`） |
| `nat_expire` | `entry_id`, `proto`, `tuple`, `reason` | 条目过期删除前后（`reason="timeout"`） |
| `nat_drop` | `id`, `dir`, `reason` | 丢包时，`reason` 取 `unsupported_proto` / `fragment` / `malformed` / `no_mapping` / `port_exhausted` / `table_full` |

`tuple` 使用 `proto:src_ip:src_port->dst_ip:dst_port` 字符串，IP 为点分十进制；`entry_id` 是条目池下标 + 1。trace 只是观测输出，不改变数据面行为；集成断言会检查查表命中/未命中、成功分配、出/入方向改写、插入和超时回收等事件字段。

## 常见坑

- **反向 NAT 必须先于本机地址判断**：回包目的 IP 是 WAN SVI 地址，如果框架先判断
  “目的 IP 是本机”并消费掉，`nat_inbound()` 永远看不到回包。框架已在
  `l3_handle_frame()` 里把它放在前面，不要改框架。
- **UDP checksum 0 被改成非 0**：有些测试包特意用 checksum 0（表示未计算），保持 0。
- **端口冲突**：h1/h2 都用源端口 41000 时，h2 必须分到 41001，不能覆盖 h1 的映射
  或只按源端口做 key。
- **校验和顺序**：先完成 IPv4 地址和 UDP 端口的全部改写，再重算 UDP 校验和；IPv4
  头校验和由 `l3_forward()` 在 TTL 递减后计算，别在 NAT 里提前算最终值。
- **表删除只摘一个索引**：过期后反向索引还可能命中；`nat_age()`、惰性过期和重建
  都要保持两处一致。
- **按目的 IP 是否“像公网”决定 NAT**：应只看入 zone / 出 zone 和协议；LAN → LAN
  （h1 ↔ h3）不能做 SNAT。

## 观察和验证

```sh
make                    # 构建 nat-gateway
sh tests/run.sh         # C 单元测试：端口保留/冲突、校验和 0、反向过滤、超时回收、非 UDP 丢弃
```

`clablings` 会构建并下发到 `sw`，以
`NAT_UDP_TIMEOUT_SEC=5 NAT_PORT_MIN=41000 NAT_PORT_MAX=41999` 启动，trace 在
`/tmp/trace.jsonl`，日志在 `/tmp/nat-gateway.log`，抓包为 `/tmp/eth1.pcap` …
`/tmp/eth4.pcap`。

手动观察：

```sh
# 查看 trace 中的 NAT 事件
docker exec <sw> sh -c 'grep -E "\"ev\":\"nat_(insert|translate|expire|drop|alloc)\"" /tmp/trace.jsonl'

# 在 WAN 口看源地址/端口转换
docker exec <sw> tcpdump -r /tmp/eth3.pcap -nn -e "udp and host 203.0.113.10"

# 用 tshark 校验转换后的 IPv4/UDP 校验和
docker exec <sw> tshark -r /tmp/eth3.pcap -o ip.check_checksum:TRUE \
  -o udp.check_checksum:TRUE -Y "udp and src host 203.0.113.1" \
  -T fields -e ip.checksum.status -e udp.checksum.status

# h1 从固定源端口 41000 发 UDP 并等待 echo 回包
docker exec <h1> python3 -c '
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("0.0.0.0", 41000)); s.settimeout(3)
s.sendto(b"h1-req", ("203.0.113.10", 9070))
print(s.recvfrom(4096)[0])'
```

集成断言覆盖：`nat.c` sentinel、h1 UDP echo、eth1/eth3 出向 pcap、回程 pcap、
tshark 校验和、h1/h2 同源端口并发、超时回收与端口复用、h1↔h3 跨 VLAN LAN → LAN
回归，以及 trace 事件字段和异常检查。
