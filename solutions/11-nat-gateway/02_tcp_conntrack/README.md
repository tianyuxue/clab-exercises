# 02_tcp_conntrack：参考实现

`solutions/11-nat-gateway/02_tcp_conntrack/src/conntrack.c` 是
`chapters/11-nat-gateway/exercises/02_tcp_conntrack/src/conntrack.c` 的完整参考实现。
`verify.sh` 只覆盖/还原练习目录里的 `src/conntrack.c`，学员骨架保持失败状态。

## 实现要点

- **固定条目池与双索引**：定义 `struct conntrack_entry ct_entries[CT_MAX_ENTRIES]`（框架用
  池下标 + 1 作为稳定的 trace `entry_id`），`orig_buckets[64]` 按 `original` 索引，
  `reply_buckets[64]` 按 `reply` 索引；`ct_insert()` 一次把同一条目挂入两条链，
  `ct_remove()` 安全地从两条链同时摘除（对已 `ct_alloc()` 但未插入的保留条目也安全）。
- **哈希与完整比较**：FNV-1a 按固定顺序对 `proto / src_ip / dst_ip / src_port / dst_port`
  的网络字节序字段计算；正向、反向查表均逐字段比较完整五元组，只按公网端口匹配会被拒绝。
- **配置**：`ct_init()` 读取 `NAT_UDP_TIMEOUT_SEC`（默认 120）和五个 TCP 状态超时
  `NAT_TCP_SYN_TIMEOUT_SEC`（30）、`NAT_TCP_EST_TIMEOUT_SEC`（300）、
  `NAT_TCP_FIN_TIMEOUT_SEC`（30）、`NAT_TCP_CLOSED_TIMEOUT_SEC`（10）、
  `NAT_TCP_RST_TIMEOUT_SEC`（5）；只接受纯十进制且至少 1 秒、乘以 1000 不溢出 `uint32_t`
  的值，非法或缺省回落默认值。同时清空条目池与两个桶数组。
- **条目生命周期**：`ct_alloc()` 取第一个 `used == 0` 的槽，清零并置 `used = 1`、两个
  next 指针为 `-1`；`ct_insert()` 标记 `used = 1` 并头插两个桶；`ct_remove()` 清
  `used = 0` 并重置 next 指针，便于释放端口和复用槽位；`ct_snapshot()` 按池顺序导出
  `used` 条目。因为 `conntrack.h` 的签名没有 `now` 参数（且单元测试只链接
  `conntrack.c + trace.c`，不能引入 `now_ms()` 依赖），它不做时间过滤；主循环每轮调用
  `ct_expire(now_ms())` 负责把过期条目摘除，与头文件注释和单元测试的合成时间戳保持一致。
- **TCP 简化状态机**：UDP 只刷新时间；TCP 中 `RST → CT_RESET`（终止态直到超时），`FIN`
  按方向独立置位 `original_fin_seen` / `reply_fin_seen`，单向 FIN 进入 `CT_FIN_SEEN`，
  双向 FIN 进入 `CT_CLOSED`，`CT_NEW` 收到返回方向 SYN+ACK 进入 `CT_ESTABLISHED`；
  重传 SYN 和后续 ACK/数据保持状态。`ct_update()` 先完成状态/FIN 位变化，再按新状态刷新
  `last_seen_ms = now_ms` 和 `expires_at_ms = now_ms + ct_timeout_ms(e)`；状态或 FIN 位变化
  返回 `true`。
- **超时表**：`CT_UDP → udp`，`CT_NEW → syn`，`CT_ESTABLISHED → est`，`CT_FIN_SEEN → fin`，
  `CT_CLOSED → closed`，`CT_RESET → rst`；`NULL` 返回 0。
- **过期与 trace**：`src/conntrack.c` 是纯答案，`ct_expire()` 扫描
  `used && expires_at_ms <= now_ms` 的条目并调用 `ct_remove()`；动画需要的
  `ct_expire` / `ct_destroy` trace 在 `trace/conntrack.c.patch` 中（`entry_id`、`proto`、
  `tuple` 为 `udp|tcp:src_ip:src_port->dst_ip:dst_port`、`reason="timeout"`）。
  `ct_lookup`、`ct_create`、`ct_state` 由框架 `nat.c` 产生（`ct_create` 含 `state`，
  `ct_state` 仅在状态/FIN 位变化时产生）。
- **代码标记**：保留 spec §7.2 的 `@view` 标记：`ct_init`、`ct_lookup_original`、
  `ct_lookup_reply`、`ct_insert`、`ct_remove`、`ct_update`、`ct_expire`。

> 端口示例说明：实验端口范围是 41000–41999，TCP 源端口 42000 不在范围内，按框架规则顺序
> 分到公网端口 41000（h2 同源端口并发时为 41001）；WAN 侧 pcap 应看 `203.0.113.1:41000`。

## 验证

```sh
cd solutions/11-nat-gateway/02_tcp_conntrack
./verify.sh              # lint + 覆盖答案 + clablings test（20 条断言）+ 还原
./verify.sh --negative   # 骨架必须失败，答案必须通过
./verify.sh --keep       # 只覆盖答案并打印手动命令
./verify.sh --lint-only  # 只跑 clablings lint
```

C 单元测试（7 个用例：双索引插入/删除/完整五元组反向过滤、UDP 刷新、TCP 状态机、
重传 SYN 保持同一表项、RST、过期同步摘除双索引、超时表）：

```sh
cd chapters/11-nat-gateway/exercises/02_tcp_conntrack
# 参考答案覆盖后：
make && sh tests/run.sh  # 输出 conntrack test ok；骨架输出 7 test(s) failed
```

集成断言覆盖：`conntrack.c` sentinel、TCP 三次握手与 echo、WAN/LAN pcap 五元组和 IPv4/TCP
校验和、双向数据保持连接、FIN 双向关闭与等待回收、RST 超时与源端口复用、孤立
ACK/FIN/RST/SYN-ACK 发送后未发往 WAN、同源端口连续两次 SYN 共用同一个公网端口、UDP
回包/并发/超时回归、同源端口 TCP 并发分配 41000/41001 不串包。判分不检查 trace；
`tests/run.sh` 的 C 单元测试覆盖双索引、TCP 状态机、RST、过期和超时表。动画需要的
`ct_expire` / `ct_destroy` trace 在 `trace/conntrack.c.patch` 中，判分和纯答案不依赖它。

## 动画 trace 补丁

抓动画 trace 时，在纯答案副本上应用补丁：

```sh
cp solutions/11-nat-gateway/02_tcp_conntrack/src/conntrack.c /tmp/conntrack.c
patch /tmp/conntrack.c < solutions/11-nat-gateway/02_tcp_conntrack/trace/conntrack.c.patch
```

手动观察（先 `./verify.sh --keep`，再按练习 README 启动拓扑；或用 `clablings run`）：

```sh
# 查看 Conntrack 事件（JSONL，可用 jq；需先应用 trace/conntrack.c.patch）
docker exec <sw> sh -c 'grep -E "\"ev\":\"ct_(lookup|create|state|expire|destroy)\"" /tmp/trace.jsonl'

# WAN 口 TCP 转换（42000 在范围外，按规则分配 41000）
docker exec <sw> tcpdump -r /tmp/eth3.pcap -nn "tcp and port 8080"

# tshark 校验转换后的 IPv4/TCP checksum
docker exec <sw> tshark -r /tmp/eth3.pcap -o ip.check_checksum:TRUE \
  -o tcp.check_checksum:TRUE -Y "tcp and src host 203.0.113.1" \
  -T fields -e ip.checksum.status -e tcp.checksum.status

# h1 固定源端口 42000 建立 TCP 连接
docker exec <h1> python3 -c '
import socket
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("0.0.0.0", 42000)); s.settimeout(4)
s.connect(("203.0.113.10", 8080)); s.sendall(b"hello")
print(s.recv(4096)); s.close()'
```

## 负向校准结果

> 注：下列记录包含移除 trace 断言之前的历史校准；当前练习判分不再检查 trace，
> FIN/RST 等状态机回归由 `tests/run.sh` 的 C 单元测试覆盖。

以下每项只临时注入一处缺陷，运行对应用例确认失败，然后恢复参考实现并核对文件哈希。
`conntrack.c` 参考基线 SHA-256：
`6afd43f187938b8ab3d724f7b0e08105494cf01f78a8001bbe1978c300f22074`；练习骨架
`conntrack.c`、`nat.c` 在测试结束后均已还原（哈希与 `HEAD` 一致）。

| # | 注入点 | 预期失败 | 实测结果 |
|---|---|---|---|
| 1 | `ct_update()` 收到第一个 FIN 后直接 `ct_remove(e)` | TCP 正常关闭断言失败 | `verify.sh` 退出 1：h1 双向数据、trace `CT_ESTABLISHED`、trace FIN/`CT_CLOSED` 回收、trace 泄漏检查失败 |
| 2 | `ct_update()` 忽略 `CT_TCP_RST`（不进入 `CT_RESET`） | RST 回收断言失败 | `verify.sh` 退出 1：仅 trace「记录 CT_RESET 和 RST 超时回收」失败，数据面重连仍通过（证明必须靠 trace 断言捕获） |
| 3 | `ct_lookup_reply()` 只按 `proto + 公网端口` 比较，不比较完整五元组 | 错误源过滤单元测试失败 | 单元测试退出 1：`test_lookup_insert_remove_both_indexes` 在 `test_reply_lookup_full_tuple_filter` 失败（`ct_lookup_reply(&miss) == NULL`） |
| 4 | `ct_lookup_original()` 跳过 `CT_NEW`，使重传 SYN 找不到原表项而重新建表/分配端口 | 重传 SYN 单元测试失败 | 单元测试退出 1：`test_syn_retransmit_keeps_entry`（及 `test_lookup_insert_remove_both_indexes`）在 `ct_lookup_original(&orig_key) == e` 失败 |
| 5 | `ct_insert()` 跳过 UDP 条目（UDP 不进入 Conntrack 索引） | UDP 回归断言失败 | `verify.sh` 退出 1：h1 UDP echo、h2 UDP 并发、UDP 超时重发失败；TCP 断言仍全部通过 |
| 6 | 临时将练习框架 `nat.c` 的 `update_l4_checksum()` 置为空操作（迁移后不更新校验和） | tshark/TCP/UDP 断言失败 | `verify.sh` 退出 1：TCP 握手/echo、抓包、tshark IPv4/TCP checksum、FIN/RST、UDP echo 等数据面断言失败 |

所有校准注入均已还原；练习 `src/conntrack.c` 仍是失败的学员骨架，练习 `src/nat.c` 与
`HEAD` 一致，未提交任何校准改动。

### 与 spec §6.4 其余条目的对应关系

- IPv4/UDP checksum、UDP checksum 为 0、反向查找过滤、端口冲突、Reverse NAT hook 顺序、
  LAN→LAN 误 SNAT 等框架/第一期条目在第一期 `solutions/11-nat-gateway/01_udp_napt/README.md`
  的负向校准中记录；第二期回归继续覆盖 UDP 路径（上表第 5、6 项）。
- 孤立/非初始 TCP 报文：集成断言在 h1 用 raw socket 发送 ACK/FIN/RST/SYN-ACK 四个孤立
  报文，并在 WAN pcap 确认它们没有被 SNAT 后转发；框架 `nat.c` 负责丢弃非初始 SYN。
- 重传 SYN：单元测试 `test_syn_retransmit_keeps_entry` 验证 `ct_lookup_original()` 命中
  同一 `CT_NEW` 表项且不新建第二条；集成断言用 raw socket 从同一源端口连续发送两次 SYN，
  检查 LAN/WAN pcap 中各有两个 SYN 且 WAN 公网源端口相同。
- 表满/端口耗尽：由框架 `nat.c` 的 `table_full`/`port_exhausted` 路径防护；当前集成断言
  未构造表满或端口范围耗尽的场景（属于框架路径，不在学员修改范围）。
