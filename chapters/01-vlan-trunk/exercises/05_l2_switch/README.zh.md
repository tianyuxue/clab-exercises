# 05_l2_switch

`sw2` 的 `eth1..eth4` 现在归你写的程序接管。Linux 内核不再桥接这些口；帧进来后是
学习、泛洪还是从某个口转发出去，全由 `src/br_fdb.c` 和 `src/br_forward.c` 决定。

## 端口和拓扑

```text
h1(VLAN10) ─ sw1:eth1(access)          h3(VLAN10) ─ sw2:eth2(access)
h2(VLAN10) ─ sw1:eth2(access)          h4(VLAN20) ─ sw2:eth3(access)
             sw1:eth3 ─── trunk ─── sw2:eth1
                                        h5(VLAN10) ─ sw2:eth4(access)
```

`sw2` 的端口配置已经写在框架里：

| 端口 | 角色 | PVID / VLAN |
|---|---|---|
| eth1 | trunk | VLAN10 tagged |
| eth2 | access | PVID 10（h3） |
| eth3 | access | PVID 20（h4） |
| eth4 | access | PVID 10（h5，观察口） |

`sw1` 是参照用的 Linux bridge，负责把 h1/h2 的 VLAN10 流量送到 trunk。你不需要改它。

## 只改两个文件

- `src/br_fdb.c`：`br_fdb_update()`、`br_fdb_find()`。
- `src/br_forward.c`：`br_handle_frame_finish()`、`br_flood()`。

每个待实现函数上方都有就地 hint，说明输入、关键约束和对应的 Linux bridge 函数。
`src/main.c`、`src/br_private.h` 是框架，已经实现收发包、802.1Q 解析/插入和端口 VLAN
配置，不要改。

## 里程碑

1. **学习**：按 `(MAC, VID)` 记住源 MAC 从哪个口进来；同一个 MAC 换端口时要更新。
2. **泛洪**：广播和未知单播发给同 VLAN 的所有其他端口，跳过入端口。
3. **转发**：已知单播只发给学习到的端口；trunk 出方向带 `vlan 10`，access 口不带标签。
4. **隔离**：VLAN20 的 h4 不能收到任何 VLAN10 帧。

## 构建和验证

在练习目录里可以单独编译：

```sh
make
```

`clablings` 会用 `gcc:13` 重新构建，把 `l2-switch` 下发到 `sw2` 并启动。程序日志在
`sw2` 的 `/tmp/l2-switch.log`。

改完后删掉两个文件首行的 `// I AM NOT DONE`，按 Enter 验证。断言会依次检查：

- 两个文件已开始实现；
- h1 能 ping 通 h3；
- 未知单播会泛洪到 eth4；
- 已知单播不会再泛洪到 eth4（两个方向都查）；
- VLAN10 不会出现在 h4 的 VLAN20 口。

## 自己观察

```sh
# 在 sw2 上看进/出 eth4 的帧
docker exec <sw2> tcpdump -i eth4 -e -nn

# 看 VLAN20 口有没有 VLAN10 泄漏
docker exec <sw2> tcpdump -i eth3 -e -nn

# 冷表 + 静态邻居：向一个不存在的 MAC 发一帧，观察未知单播泛洪
docker exec <h1> ip neigh flush all
docker exec <h1> ip neigh replace 10.0.10.99 lladdr 02:00:00:00:10:99 nud permanent dev eth1
docker exec <h1> ping -c 1 -W 1 10.0.10.99
```

## 对照 Linux bridge

代码里的函数和内核源码一一对应，方便你继续往下读：

| 本项目 | Linux bridge（v6.12） |
|---|---|
| `br_fdb_update` / `br_fdb_find` | `net/bridge/br_fdb.c` |
| `br_handle_frame_finish` | `net/bridge/br_input.c` |
| `br_flood` / `br_forward` | `net/bridge/br_forward.c` |
| PVID、tag 的收/发 | `net/bridge/br_input.c`、`br_vlan.c` |

源码：<https://elixir.bootlin.com/linux/v6.12/source/net/bridge>

## 常见坑

- FDB 只用 MAC 做键：VLAN10 和 VLAN20 会互相覆盖。
- 泛洪时忘了跳过入端口：帧会被复制回入端口，产生重复帧和无谓转发；`br_flood` 必须显式跳过。
- 泛洪时忘了 `port_in_vlan()`：VLAN10 的帧会从 h4 的 access 口出去。
- 只在 access 口学习：h1 从 trunk 进来时学不到，h3 的回程会被泛洪。
