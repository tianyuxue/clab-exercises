# 01_l2_switch

`sw` 的 `eth1..eth4` 归你写的程序接管。Linux 内核不再桥接这些口；帧进来后是学习、
泛洪还是从某个口转发出去，全由 `src/br_fdb.c` 和 `src/br_forward.c` 决定。

## 端口和拓扑

```text
h1 (VLAN10) ── sw:eth1 access pvid 10
h2 (VLAN10) ── sw:eth2 access pvid 10
h3 (VLAN20) ── sw:eth3 access pvid 20
h4 (trunk)  ── sw:eth4 trunk 10,20（eth1.10 / eth1.20）
```

| 端口 | 角色 | PVID / VLAN |
|---|---|---|
| eth1 | access | PVID 10（h1） |
| eth2 | access | PVID 10（h2） |
| eth3 | access | PVID 20（h3） |
| eth4 | trunk | VLAN 10、20 tagged，无 native VLAN（h4） |

端口成员表是 `{vid, egress_tagged}`：eth1–eth3 各有一条 `{10,false}` / `{20,false}`，eth4 是
`{10,true}`、`{20,true}`。`egress_tagged=false` 表示这个 VID 从该口出去时不带标签，
`egress_tagged=true` 表示带 802.1Q。

h4 的两个子接口共用 MAC `02:00:00:00:aa:04`。同一个 MAC 在两个 VLAN 里必须各有一条
FDB 表项。

## 只改两个文件

- `src/br_fdb.c`：`br_fdb_update()`、`br_fdb_find()`。
- `src/br_forward.c`：`br_handle_frame_finish()`、`br_flood()`。

每个待实现函数上方都有就地 hint。`src/main.c`、`src/br_private.h`、`src/trace.c` 是
框架，已经实现收发包、802.1Q 解析/插入、端口 VLAN 配置和 trace，不要改。

## 里程碑

1. **学习**：按 `(MAC, VID)` 记住源 MAC 从哪个口进来；同一个 MAC 换端口时要更新。
2. **泛洪**：广播和未知单播发给同 VLAN 的其他端口，跳过入端口。
3. **转发**：已知单播只发给学习到的端口；出口带不带标签由成员表的 `egress_tagged` 决定。
4. **隔离**：VLAN20 的 h3 不能收到 VLAN10 的帧。

## 构建和验证

```sh
make
```

`clablings` 会用 `gcc:13` 重新构建，把 `l2-switch` 下发到 `sw` 并启动。程序日志在
`/tmp/l2-switch.log`，trace 在 `/tmp/trace.jsonl`。

改完后删掉两个文件首行的 `// I AM NOT DONE`，按 Enter 验证。断言会检查同 VLAN 互通、
trunk 标签、未知单播泛洪、已知单播不泛洪和 VLAN 隔离。

## 自己观察

```sh
# 在 sw 上看 trunk 上的标签
docker exec <sw> tcpdump -i eth4 -e -nn

# 看 VLAN20 口有没有 VLAN10 泄漏
docker exec <sw> tcpdump -i eth3 -e -nn

# 冷表 + 静态邻居：向一个不存在的 MAC 发一帧
docker exec <h1> ip neigh flush all
docker exec <h1> ip neigh replace 10.0.10.99 lladdr 02:00:00:00:10:99 nud permanent dev eth1
docker exec <h1> ping -c 1 -W 1 10.0.10.99
```

## 对照 Linux bridge

| 本项目 | Linux bridge（v6.12） |
|---|---|
| `br_fdb_update` / `br_fdb_find` | `net/bridge/br_fdb.c` |
| `br_handle_frame_finish` | `net/bridge/br_input.c` |
| `br_flood` / `br_forward` | `net/bridge/br_forward.c` |
| PVID、tag 的收/发 | `net/bridge/br_input.c`、`br_vlan.c` |

源码：<https://elixir.bootlin.com/linux/v6.12/source/net/bridge>

## 常见坑

- FDB 只用 MAC 做键：h4 的同一个 MAC 在 VLAN10 和 VLAN20 会互相覆盖。
- 泛洪时忘了跳过入端口：帧会被复制回入端口。
- 泛洪时忘了 `port_in_vlan()`：`br_egress()` 会兜底丢弃，并在 trace 里留下 `egress_drop`；断言查的就是这条。
- 只在 access 口学习：h4 从 trunk 进来的帧学不到，回程会被泛洪。
