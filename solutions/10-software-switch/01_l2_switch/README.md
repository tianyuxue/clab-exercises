# 01_l2_switch 参考实现

这道题让学员在 `sw` 上实现一个 VLAN-aware 用户态交换机。框架负责 AF_PACKET
收发包、802.1Q 的解析/剥离/插入和端口 VLAN 配置；学员只写 FDB 和转发决策。

## 文件

- `src/br_fdb.c`：`br_fdb_update()`、`br_fdb_find()`，纯答案，不含 trace。
- `src/br_forward.c`：`br_handle_frame_finish()`、`br_flood()`，纯答案，不含 trace。
- `trace/br_fdb.c.patch`：动画/调试用 trace 插桩补丁，仅用于应用在纯答案副本上。

两个源码与练习目录 `chapters/10-software-switch/exercises/01_l2_switch/src/` 同名，覆盖即可。
`src/main.c`、`src/br_private.h` 是框架，不需要改。

## 动画 trace 补丁

`src/` 保持纯答案，`verify.sh` 和代码视图都使用它。需要抓动画 trace 时，在副本上应用补丁：

```sh
cp solutions/10-software-switch/01_l2_switch/src/br_fdb.c /tmp/br_fdb.c
patch /tmp/br_fdb.c < solutions/10-software-switch/01_l2_switch/trace/br_fdb.c.patch
```

补丁只增加 `fdb_learn` / `fdb_lookup` 的 trace 输出；`br_forward.c` 没有需要插桩的 trace。

## 实现要点

### `br_fdb_update`

- 键是 `(MAC, VID)`；同一个 MAC 在 VLAN10 和 VLAN20 是两条表项。
- 表项已存在：刷新 `port` 和 `last_seen_ms`，这就是 MAC move。
- 表项不存在：插入空槽；表满时淘汰 `last_seen_ms` 最旧的表项。

### `br_fdb_find`

- 只返回同时匹配 `mac` 和 `vid` 的端口，否则返回 `NULL`。
- 端口下标必须落在 `br_ports[]` 范围内。

### `br_handle_frame_finish`

1. 先在入端口学习源 MAC；
2. 目的 MAC 的组播位（`dst[0] & 0x01`）为 1：广播/组播，调用 `br_flood`；
3. 否则查 FDB：
   - 命中：`br_forward(dst_port)`；
   - 未命中：`br_flood`；
4. 不回发入端口（`br_forward` 和 `br_flood` 都做了这个检查）。

### `br_flood`

- 遍历 `br_ports[]`；
- 跳过入端口；
- 用 `port_in_vlan(p, vid)` 跳过非本 VLAN 成员；
- 对其余端口调用 `br_forward`。

`br_forward()` 故意不做 VLAN 成员检查：这个判断是 `br_flood` 的职责，忘了就会让
VLAN10 的帧从 h3 的 VLAN20 access 口漏出去。

## 和 Linux bridge 对照

| 本项目 | Linux bridge（v6.12） |
|---|---|
| `br_fdb_update` | `net/bridge/br_fdb.c:br_fdb_update()` |
| `br_fdb_find` | `net/bridge/br_fdb.c:br_fdb_find_rcu()` |
| `br_handle_frame_finish` | `net/bridge/br_input.c:br_handle_frame_finish()` |
| `br_flood` | `net/bridge/br_forward.c:br_flood()` |
| `br_forward` | `net/bridge/br_forward.c:br_forward()`、`should_deliver()` |
| 框架的 VLAN 处理 | `net/bridge/br_input.c`、`br_vlan.c:br_handle_vlan()` |
| FDB 键 | `struct net_bridge_fdb_key { addr, vlan_id }` |

源码：<https://elixir.bootlin.com/linux/v6.12/source/net/bridge>

内核里的 `br_handle_frame_finish` 还处理 STP 状态、组播 snooping、netfilter、
local delivery 等；这里只保留最小交换机的学习、泛洪和转发路径，便于对照主线。

## 验证

```sh
# 默认：lint + 覆盖答案 + clablings test + 自动还原
./verify.sh

# 先跑骨架确认失败，再跑答案确认通过
./verify.sh --negative

# 只覆盖答案，不跑 test，打印 clablings run / docker exec 命令
./verify.sh --keep

# 只跑 lint
./verify.sh --lint-only
```

脚本从 `CLABLINGS_BIN` 或 PATH 找 `clablings`；非 root 时用 `sudo` 调绝对路径。
默认会用 `trap` 备份并还原练习目录的两个源文件。

## 手动观察

用 `./verify.sh --keep` 覆盖答案后：

```sh
# 启动实验（进入 watch 后按 q 可保留容器）
clablings --sudo run 10-software-switch/01_l2_switch --root /path/to/clab-exercises

# 另一个终端：找到 sw 容器
docker ps --filter label=clab-node-name=sw --format '{{.Names}}'

# 交换机日志
docker exec <sw> cat /tmp/l2-switch.log

# h1 ping h3；先在 h1 上清邻居表，保证有 ARP 广播
docker exec <h1> ip neigh flush all
docker exec <h1> ping -c 3 10.0.10.3

# 未知单播：向一个不存在的 MAC 发一帧
docker exec <h1> ip neigh replace 10.0.10.99 lladdr 02:00:00:00:10:99 nud permanent dev eth1
docker exec <h1> ping -c 1 -W 1 10.0.10.99

# eth4 应该看到 h1 的广播和未知单播，但看不到 h1->h2 的 ICMP
docker exec <sw> tcpdump -i eth4 -e -nn

# eth3 应该看到 h4 自己的帧，但看不到任何 h1 帧
docker exec <sw> tcpdump -i eth3 -e -nn
```

还原骨架：

```sh
git checkout -- chapters/10-software-switch/exercises/01_l2_switch/src
```
