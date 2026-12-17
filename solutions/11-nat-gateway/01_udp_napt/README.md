# 01_udp_napt：参考实现

`solutions/11-nat-gateway/01_udp_napt/src/nat.c` 是 `chapters/11-nat-gateway/exercises/01_udp_napt/src/nat.c`
的完整参考实现。练习骨架已经提供表结构、双索引、哈希/查表/插入/摘链/过期回收和
`nat_init()`；参考实现只补全 `nat_allocate_port()`、`nat_outbound()`、`nat_inbound()`、
`nat_snat()`、`nat_reverse()` 五个 TODO。`verify.sh` 只覆盖/还原练习目录里的 `src/nat.c`，
学员骨架保持失败状态。

## 实现要点

- **固定表与双索引**：`NAT_MAX_ENTRIES=256` 条目池；`orig_buckets[64]` 按 `original`
  五元组索引，`reply_buckets[64]` 按 `reverse(translated)` 索引。插入、删除、惰性过期都
  同步维护 `next_orig` / `next_reply` 两条链。
- **哈希与比较**：FNV-1a 按固定顺序（`proto, src_ip, dst_ip, src_port, dst_port`）对网络
  字节序字段计算；两个查表函数都逐字段比较完整五元组，命中时刷新 `last_seen_ms` 与
  `expires_at_ms`。
- **配置**：`nat_init()` 读取 `NAT_UDP_TIMEOUT_SEC` / `NAT_PORT_MIN` / `NAT_PORT_MAX`，
  缺省或非法回落 `120 / 41000 / 41999`；超时至少 1 秒，端口必须在 `1024..65535` 且
  `port_min <= port_max`。
- **端口分配**：占用键是 `(proto, public_ip, public_port)`；优先保留落在范围内的
  `original.src_port`，否则从 `port_min` 顺序扫描。分配前回收过期映射；耗尽时返回 false。
- **报文处理**：出方向校验 `LAN -> WAN` zone，解析标准 IPv4（`ihl >= 5`、长度边界、
  `frag_off & 0x3fff == 0`）和 UDP；非 UDP 记录 `unsupported_proto`，畸形/分片记录
  `malformed` / `fragment`，表满记录 `table_full`，端口耗尽记录 `port_exhausted`。
  入方向先查 `reverse(translated)` 命中后再做反向改写，未命中不改包返回 false。
- **改写与校验和**：`nat_snat()` 改 IPv4 源 IP 和 UDP 源端口；`nat_reverse()` 改 IPv4
  目的 IP 和 UDP 目的端口。两者都按 IPv4 伪首部 + UDP 头 + 负载完整重算 UDP checksum，
  结果 0 写 `0xffff`，原 checksum 为 0 时保持 0。IPv4 头 checksum 仍由框架在 TTL 递减后
  统一计算。
- **Trace**：`src/nat.c` 是纯答案，不含 trace；动画/调试需要的 trace 事件在
  `trace/nat.c.patch` 中。补丁按 spec §7.1 添加 `nat_outbound_lookup`、`nat_alloc`、
  `nat_insert`、`nat_translate`、`nat_inbound_lookup`、`nat_expire`、`nat_drop`；学员
  实现不需要发 trace，判分断言也不检查 trace。`nat_insert` 带整数 `public_port`；
  `nat_expire` 带 `entry_id/proto/tuple/reason`；`nat.c` 保留 spec §7.2 的 `@view` 与
  `@step` 标记。

## 动画 trace 补丁

抓动画 trace 时，在纯答案副本上应用补丁：

```sh
cp solutions/11-nat-gateway/01_udp_napt/src/nat.c /tmp/nat.c
patch /tmp/nat.c < solutions/11-nat-gateway/01_udp_napt/trace/nat.c.patch
```

## 验证

```sh
cd solutions/11-nat-gateway/01_udp_napt
./verify.sh              # lint + 覆盖答案 + clablings test（12 条断言）+ 还原
./verify.sh --negative   # 骨架必须失败，答案必须通过
./verify.sh --keep       # 只覆盖答案并打印手动命令
./verify.sh --lint-only  # 只跑 clablings lint
```

C 单元测试（8 个用例：端口保留/冲突、UDP checksum 与 0 保持、反向过滤、超时回收、
非 UDP 丢弃、LAN→LAN zone 防护、端口范围耗尽、表满清理）：

```sh
cd chapters/11-nat-gateway/exercises/01_udp_napt
sh tests/run.sh          # 骨架失败；reference nat.c 输出 nat test ok
```

手动观察（先 `./verify.sh --keep`，再按练习 README 启动拓扑；或用 `clablings run`）：

```sh
# 查看 trace 事件（JSONL，可用 jq；需先应用 trace/nat.c.patch）
docker exec <sw> sh -c 'jq -c "select(.ev|startswith(\"nat_\"))" /tmp/trace.jsonl'

# 检查 trace 中关键事件（需先应用 trace/nat.c.patch）
docker exec <sw> sh -c 'grep -E "\"ev\":\"nat_(insert|translate|expire|alloc|drop)\"" /tmp/trace.jsonl'

# WAN 口观察源地址/端口改写与回程还原
docker exec <sw> tcpdump -r /tmp/eth3.pcap -nn -e "udp and host 203.0.113.10"
docker exec <sw> tcpdump -r /tmp/eth1.pcap -nn -e "udp and host 192.168.10.11"

# tshark 校验转换后的 IPv4/UDP checksum
docker exec <sw> tshark -r /tmp/eth3.pcap -o ip.check_checksum:TRUE \
  -o udp.check_checksum:TRUE -Y "udp and src host 203.0.113.1" \
  -T fields -e ip.checksum.status -e udp.checksum.status

# h1 固定源端口 41000 发 UDP 并等待 echo
docker exec <h1> python3 -c '
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("0.0.0.0", 41000)); s.settimeout(3)
s.sendto(b"h1-req", ("203.0.113.10", 9070))
print(s.recvfrom(4096)[0])'
```

## 负向校准结果

以下每项只临时注入一处缺陷，运行对应用例确认失败，然后恢复参考实现并核对文件哈希。

| # | 注入点 | 预期失败 | 实测结果 |
|---|---|---|---|
| 1 | `update_udp_checksum()` 不写回新 checksum | h1 UDP echo / tshark checksum 失败 | `verify.sh` 退出 1：h1 echo、回程 pcap、tshark checksum、并发和超时重发失败；出向 pcap 仍通过 |
| 2 | `nat_lookup_reply()` 只按 `proto + public_port` 匹配（忽略远端 IP/端口与完整 tuple） | 反向过滤单元测试失败 | `test_reverse_lookup_and_filter` 在错误源端口处失败（`!nat_inbound(&bf)`），其余用例通过 |
| 3 | `port_in_use()` 恒返回 false（去掉端口冲突检查） | 端口冲突/并发映射断言失败 | 单元测试 `test_port_preserve_and_conflict`、`test_port_exhaustion` 失败；集成断言「WAN pcap 同时出现 41000 和 41001」失败 |
| 4 | 框架 `l3.c` 把 WAN 入方向本机地址判断移到 `nat_inbound()` 之前 | h1 UDP 回包失败 | 临时修改练习 `src/l3.c` 后 `verify.sh` 退出 1：h1 echo、回程 pcap、checksum、并发和超时重发失败；随后恢复 `l3.c`（未提交） |
| 5 | `nat_outbound()` 去掉 `out_zone == WAN` 校验（LAN→LAN 误执行 SNAT） | hook 决策单元测试失败 | `test_zone_guard_no_nat` 失败（`!nat_outbound(&f, LAN, LAN)`），其余用例通过 |
| 6 | `update_udp_checksum()` 不再对原 checksum 0 提前返回 | checksum 为 0 保持 0 的单元测试失败 | `test_udp_checksum_and_zero` 在零 checksum 出向帧处失败（期望仍为 0） |

所有校准注入均已还原；参考实现、练习骨架和练习框架 `l3.c` 与提交内容一致。

## Trace 事件核对（动画补丁）

用主机侧探针（把 `trace/nat.c.patch` 应用到 `nat.c` 副本，再链接 `trace.c`，桩
`now_ms()` / `l3_svi_for_vid()`）产生并解析 JSONL trace，确认补丁包含：

- `nat_outbound_lookup`：`id/dir/tuple/hit`
- `nat_alloc`：`id/proto/requested_port/public_ip/allocated_port/ok/reason`
- `nat_insert`：`id/entry_id/original/translated/public_port`
- `nat_translate`：`id/dir/tuple_before/tuple_after`（出向 SNAT、入向 Reverse NAT 各一条）
- `nat_inbound_lookup`：`id/tuple/hit/reason`
- `nat_drop`：`id/dir/reason`（如 `unsupported_proto`）
- `nat_expire`：`entry_id/proto/tuple/reason`（超时后正常出现）
