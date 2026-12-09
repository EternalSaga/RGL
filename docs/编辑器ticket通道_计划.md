# 编辑器 ticket 通道：设计与落地计划

> **状态（2026-12-06 复核）**：设计保留，**代码未落地，当前暂不开工**。当前唯一编辑器 = CellMap；
> 旧 MeshDoc 的物理位姿查询 / `SimControl` 试玩不是本计划的消费者（CellMap 不建 `PhysicsWorld`，
> 拾取是本地对 doc 求交，试玩走格子规则）。开工条件见 §6.0。
>
> **一句话**：doc / view / 参数是**状态**，继续用单槽收敛；保存、试玩、按需查询这类**一次性操作**
> 才发**票据**——入队拿 ticket，帧边界执行，完成结果按 ticket 取一次。内核只回答“你这条 op
> 怎么了”，不主动推运行时状态，更不反写 doc。
>
> **上游**：`docs/网格编辑器_语义与进度.md` §0.2（单向权威、双向观测）与 P2b/P3 的现状、
> “未做”清单；已有的 ticket 实现见 `rgl/scene/render_graph_editor_service*.cppm` 与
> `rgl/frame/debug_rpc_graph*.cppm`（“第二个消费者出现再抽象”这条规则仍然有效）。

---

## 0. 这份文档解决什么

上一轮讨论的结论是：**通用 io_uring 不对症**——它改的是交接方式，不改权威归属；深队列、乱序完成、
共享缓冲恰好是这里最该避免的三样。但 io_uring 有一半值得借：**每条一次性操作有票据，完成恰好
一次，失败/取消可归因**。

代码里已经有一份这个形状：`RgGraphEditorService`（`rgl/scene/render_graph_editor_service.cppm`）
的 `submit / drain / poll(ticket) / cancelPending`。它服务的是**图事务**（试算、提交、读确定版本）。
本文把同一形状**只**扩到编辑器通道里真正需要回执的那一类操作，不推广成通用总线。

### 0.1 借与不借（io_uring）

| io_uring | 借不借 | 这里的形态 |
|---|---|---|
| 提交队列 / 完成队列 | 借形状 | `submit(op) -> ticket` / `poll(ticket) -> result` |
| `user_data` | 借 | `ticket`（单调递增，所有 op 共用计数器） |
| 深队列 | 不借 | 状态用单槽；命令队列小容量（先 8），满了当场拒绝 |
| 乱序完成 | 不借 | 严格 FIFO，完成序 = 入队序 |
| 注册缓冲 / 固定文件 | 不借 | 进出都是值拷贝，编辑器不持有内核内部引用 |
| SQPOLL / 内核主动读用户内存 | 不借 | 引擎只在帧边界 `drain`，不主动碰编辑器内存 |
| 取消 | 借 | 停机 `cancelPending`，未执行票据结算成 `cancelled` |
| linked ops / 依赖链 | 不借 | 编辑器自己保证顺序；通道不解释依赖 |

### 0.2 并发模型：是邮箱，不是 actor（2026-12-06 裁决）

票据通道的形状确实是 mailbox：单消费者、有界队列、消息是值、每条一个回执。但**不引入 actor
框架 / 运行时**：

1. **帧边界就是调度器。** actor 运行时通常自带执行器和“空闲即处理”的调度；这里所有 op 只在
   `ConfigReloadHook` 的帧边界 drain，顺序由帧号和 FIFO 决定。换成 actor 调度会把“同帧同输入
   ⟹ 同状态”这条确定性前提打掉。
2. **只有一个 actor，没有拓扑。** 需要隔离的状态只有“引擎 owner”；动态创建/销毁、地址路由、
   监督树都没有第二份状态要管。
3. **状态槽、UI 命令面、票据这三类语义不同，不能统一。** doc/view 是 last-write-wins
   （合并是特性）、`EditorUiLink` 是原子计数信号（丢一条无所谓）、票据是每条都要回执。
   把它们都变成消息，前两类会退化成深队列，undo / 选中语义会乱。
4. **慢操作不是 actor 能解决的。** 保存/导出慢，问题在“写文件发生在哪个线程”；票据只解耦调用方，
   不解耦执行方。真要异步 = 准备留在 owner 线程 + 后台 worker + 完成消息，不是 actor 运行时。

借 actor 的部分已经全在 §3.2：单所有者、值消息、有界邮箱、恰好一次回执、停机取消。不借的部分：
调度器、动态 actor、监督/重启、地址解析、跨进程位置透明。

**抽象时机**：仓库已有两个同形状实现（`RgGraphEditorService` / `EditorChannel`）。等第二个 game 级
消费者出现，再抽 `TicketMailbox<Op, Result>` 这种机制类型；现在不抽。

---

## 1. 现状：四条编辑器通道 + 一个图事务票据先例

| 通道 | 语义 | 现有实现 | 缺什么 |
|---|---|---|---|
| **状态槽** | last-write-wins，中间版本可丢 | `EditorChannel::docSlot` / `viewSlot`（`rgl/game/mesh_editor/editor_channel.cppm`） | 无（这是对的，不要改） |
| **UI 命令面** | 水平量 / 计数信号，丢了不要求补 | `EditorUiLink`（`rgl/game/mesh_editor/editor_ui_link.cppm`）：tool / undo·redo·rotate·scale·fit·level·delete 计数 | 无（这是对的，不要改） |
| **命令 FIFO** | 每条都执行，顺序固定 | `EditorChannel::runCommands`，容量 8，`pushRunCommand` / `takeRunCommand` | 没有票据、没有结果；**CellMap 当前没有消费者**（试玩运行期未实现） |
| **事实槽** | 最新值，窥视不消费 | `RunStatus` / `ApplyReport`，`publishStatus` / `publishApplyReport` | 只能表达“最新是什么”，不能表达“我这条怎样了” |
| **图事务票据** | 每条 edit/read 一个 ticket | `RgGraphEditorService`：队列 / 结果表 / `expectedRevision` / `cancelPending` | 已有；语义是图事务，不并入本计划 |

另外两条事实：

- **CellMap 的帧首 drain 已经在跑**：`wireCellMapDrain` → `makeCellMapDrain` 每帧
  `takeDoc → parse → apply → publishApplyReport`，再按 `view.docGeneration ≤ 已应用 doc 序号`
  裁决 `takeView`。它**不消费 `RunCommand`**。
- **CellMap 没有物理位姿 / 射线查询需求**：拾取、悬停、选中都在编辑器本地对 doc 求交；
  `qa/configs/mesh_cell` 不建 `PhysicsWorld`。原计划 T2 的物理位姿查询没有消费者。

---

## 2. 决策：什么数据走哪条通道

| 数据 / 操作 | 通道 | 理由 |
|---|---|---|
| doc、view、相机、参数当前值 | **状态槽** | 编辑器连续改 100 版只有最后一版值得执行；合并是特性 |
| 工具切换 / 撤销 / 重做 / 旋转 / 缩放 / 适配 / 层 / 删除 | **`EditorUiLink` 原子量 / 计数信号** | 水平量或“比上次多就执行一次”；不要求每条都送达，不要因为有了票据就搬进来 |
| 保存 doc | **票据（候选）** | 一次性副作用，需要“这次保存”的回执；先满足 §6.0 条件 |
| 试玩 Start / Stop | **票据（候选）**或 `RunCommand` FIFO + `RunStatus` | 需要顺序；是否需要逐条回执取决于运行期，先证明 `RunStatus` 不够 |
| sidecar / terrain 热重载 | **票据（候选，等热重载）** | 需要“这次重载成功/失败”的回执；读文件同样要拆准备/完成两段 |
| 物理位姿 / 射线 / 形状查询 | **当前不做** | CellMap 没有 `PhysicsWorld`；拾取是本地对 doc 求交 |
| 每帧都要看的高频观测量 | **状态槽（快照）** | 每帧覆盖一个 snapshot，比每帧发 query 便宜 |
| 选中 / 悬停 / 拾取 | **编辑器本地** | 不跨线程；不要因为有了票据就把本地计算搬进内核 |

**判据**：这条操作如果丢了，编辑器会不会做错决定？会 → 票据；不会 → 槽或计数信号。

---

## 3. 契约

### 3.1 值类型（先定不变量，字段由第一个真实消费者定）

放在 `rgl/game/mesh_editor/`，与 `editor_channel` 同层，保持“零设备、零 ECS、零 JSON”：

```text
EditorOpKind   { RunStart, RunStop, SaveDoc, ReloadSidecar, ... }   // 候选；首刀只留真实消费者
EditorOp       { ticket, kind, 按 kind 解释的 POD 参数 }
EditorResult   { ticket, ok, refusal?, 按 kind 解释的 POD 结果 }
```

约束：

- **不 import rlscene / 物理类型**。查询参数用槽号 / 射线值，结果用 `double[3]` / `float[4]`
  这类 POD；引擎侧适配器再翻译成 `PhysicsPose`。
- 失败原因用**码 + 可读串**，不要只有字符串（照 `RgRefusal` 的做法）。
- 不在类型里放指针、引用、`std::function`、内核内部句柄。
- **没有消费者的 kind 不预埋**；`EditorOpKind` 开工时只保留首个消费者需要的成员。

### 3.2 十一条不变量

1. **单写者**：只有引擎 owner 线程（渲染线程）执行 op；编辑器线程只 `submit` / `poll`。
2. **每 ticket 恰好一次**：成功 / 拒绝 / 取消，三选一；同一 ticket 二次 `poll` 返回空。
3. **执行点 = 帧边界**：挂在 `ConfigReloadHook` 链上，不在任意帧中执行；执行期单线程。
4. **完成序 = 入队序**：严格 FIFO，不做乱序完成，也不按优先级插队。
5. **队满立即拒绝**：`submit` 返回 `nullopt`，不阻塞、不扩容、不丢已有票据。
6. **停机收口**：`cancelPending()` 把未执行票据结算成 `cancelled`，每 ticket 一次；已弹出的那条照常完成。
7. **值拷贝**：进出都是值；编辑器拿不到内核内部对象的引用，内核也不读编辑器内存。
8. **状态槽与票据分开**：doc / view 继续 last-write-wins，不许把 doc 发布改成队列（否则中间版本重放 + undo 语义会炸）。
9. **票据不写 doc**：结果只带“这次 op 的结果”；registry 反写 doc 仍然禁止。
10. **`expectedRevision`（可选）只在执行时比较**：入队时不算，避免同一 tick 两条相同 base 的提交在收单侧就互相打架；语义照 `RgGraphEditorService`。
11. **慢操作不占帧边界**：可能阻塞的 op（保存/导出/烘焙）必须拆成“准备”和“完成”两段；准备可以在帧边界，执行不得阻塞 owner 线程。后台完成写结果表，ticket 语义不变。**票据不把 IO 变异步**。

### 3.3 容量与背压

- 一次性操作共用一条 FIFO，容量**先沿用现有命令队列的 8**；保存/试玩都是低频，8 够；以后接查询类若读数证明不够再抬，不自动扩容。
- 满了 = 当场 `nullopt`。UI 侧的正确反应是**合并/降频**（例如拖动中只保留最新意图），不是重试到成功。
- 高频连续量（gizmo 拖动、每帧位姿）**不准走票据**，走状态槽；这是容量能保持小的前提。
- **结果表不在容量 8 的约束内**：队列容量只算“还没执行”的；已完成的 ticket 留在结果表直到 `poll`。消费者必须每帧 poll 自己提交的 ticket；如果将来出现不每帧 poll 的消费者，先给结果表定清理策略，不能靠“队列只有 8”假设它不会长。

### 3.4 生命周期

- `EditorChannel` 仍是 `shared_ptr`，住在 `registry.ctx()`；编辑器线程与渲染线程各持一份。
- 渲染线程退出前调一次 `cancelPending`，之后不再 drain；通道析构时不得留下未结算票据。
- 票据不跨进程；将来若编辑器出进程，这张表变成 IPC 的**传输格式**，不改变本契约。

---

## 4. 执行时序

```text
编辑器线程                                渲染线程（帧边界 ConfigReloadHook 链）
  submit(op) ──► queue(mutex)             drain:
  ticket = n                                 pop 一条（FIFO）
                                             switch(kind) 在 owner 状态上执行
                                             写 result(ticket)（mutex）
  poll(ticket) ◄── results(mutex)           ...
```

### 4.1 挂在链的哪里

现有链（`main_impl.cppm` 的 `wireFrameBoundaryServices`）：

```text
文件热重载 → CellMap doc drain → shader 热重载 → RPC tick → 图 drain
```

新增 `编辑器 ticket drain` 建议排在**图 drain 之后**：

- 都在 system 链之前，所以 `RunStart` 本帧就能让运行期看到；
- CellMap doc drain 在它之前，所以保存/试玩看到的是**本帧已应用的 doc**；
- 图 drain 也在它之前，所以同一帧提交的图编辑对 ticket 可见；
- 若以后需要“本帧物理步进之后”的查询，另开 postCamera 快照，不要把 drain 挪进 system 链（帧边界单写者的前提会破）。

### 4.2 ticket 看到的是哪一帧

CellMap doc drain 在 ticket drain 之前，所以 `SaveDoc` / `RunStart` 读到的是**本帧已应用**的 doc，
不是上一帧的。将来若接物理位姿查询，它在物理步进之前执行，读到的是**上一帧末**的位姿，最多落后
一帧；这是可接受的口径，但必须在结果里说清楚（结果带 `frameId`，或文档钉死“落后 ≤1 帧”）。不要
为了“同帧”把查询塞进物理 system。

### 4.3 慢操作（保存 / 导出）

票据不改变执行线程。如果首个消费者是保存/导出：

- **准备段**留在 owner 线程：从 `CellMapSession` 拿 doc、`toLuaSource` / 打包成待写字节；
  这一段本身有成本（1500² 约 11MB），先量；
- **执行段**放到后台线程（专用 worker 或现有 IO 线程）：写盘 / 导出 / 烘焙；完成时把 `EditorResult` 写进结果表；
- **结果表**照旧按 ticket 取一次；`poll` 在完成前返回空；
- 如果实测证明同步写盘不卡帧，可以先同步做，但读数要落盘；不要凭“文件不大”假设。

不引入定时器、超时、取消回调；停机时 `cancelPending` 只结算“还没开始执行”的票据，后台已经开始的
写盘照常完成并写结果（或者由 worker 自己的生命周期收口，不能在退出后回调已销毁的对象）。

---

## 5. 与现有模块的接线

| 位置 | 改什么 |
|---|---|
| `rgl/game/mesh_editor/editor_channel.cppm` | 增加票据队列 + 结果表 + `cancelPending`；保留 doc/view/事实槽不动 |
| `rgl/app/main_cell_map.cppm` | 消费 `RunCommand`（改走票据或保留 FIFO）；实现 `drainCellMapOps`；暴露 `wireCellMapTicketDrain(registry)`（从 ctx 取通道） |
| `rgl/app/main_impl.cppm` | 在 `wireGraphEditorDrain` **之后**调 `wireCellMapTicketDrain`——执行序 = 图 drain 之后（§4.1） |
| `rgl/app/main_wiring.cppm` | 不碰票据语义；只保留通用的 `appendConfigReloadHook` |
| `rgl/app/main_cell_map_ui.cppm` | UI 侧 `submit` / `poll`；保存按钮（若保存是首个消费者）；不要把现有原子计数搬进票据 |
| `rgl/game/mesh_editor/mesh_cell_session.cppm` | 保存/导出的数据出口（`toLuaSource` 已有）；不在这里做 registry/ECS 适配 |
| `rgl/app/main_cell_map_probe.cppm` | 无头验收路径：同一条 op 能从探针触发，不能只有 wx 按钮 |
| `physics_scene` / `sim_clock` | **不接**；CellMap 的试玩是格子规则（`planStep` / `planPush`），不是 `SimControl` / Jolt |

**边界**：`rlgame` 不认识 `registry` / `PhysicsWorld`；引擎侧适配器住 `rgl/app`，不要塞进
`editor_channel`。依赖方向仍是 `rgl(app) → rlgame → rlscene/rlbase`，不许反向。

---

## 6. 落地批次

### 6.0 开工条件（先于 T1）

T1 是纯通道，代码量不大，但它只有在**下面四条同时成立**时才值得开；缺一条就先用现有通道做，
不要先造一个没有邮件的邮箱。

1. **有真实的一次性操作，且“最新事实槽”不够用。**
   判据：需要“我这一次请求的结果”（成功/拒绝/取消），或者需要多条在途按 ticket 关联；
   如果 UI 只关心“最新状态是什么”，事实槽就够，不要票据。

2. **执行位置已定，慢操作不占帧边界。**
   票据不改变执行线程。帧边界一瞬间能做完的（切运行态、拷一个位姿）可以直接做；
   可能阻塞的（写文件、读文件、导出、烘焙）必须先定：慢的那一段放后台，owner 线程只做必须
   在 owner 状态上做的准备与收口，完成后再写结果表（§3.2 第 11 条）。没有这个拆分，不要用
   票据把慢操作塞进 drain。

3. **语义归属已定。**
   - 保存：写哪个文件、覆盖 doc 还是另存、sidecar 谁覆盖谁；
   - 试玩：运行期状态归引擎、停止丢弃、doc 不变。
   这些要写进 `docs/网格编辑器_语义与进度.md` 的对应批次，不能只在本计划里假设。

4. **有可测的消费路径。**
   除 wx 交互外，必须有 headless 探针或单测能触发同一条 op；只有“点按钮看画面”不算验收。

**2026-12-06 现状对照**：

| 候选首个消费者 | 现状 | 条件 1 | 条件 2 | 条件 3 | 条件 4 | 结论 |
|---|---|---|---|---|---|---|
| 保存 doc | `CellMapSession` 有 `toLuaSource`；没有写文件出口；UI 没有保存按钮 | 看需求：只关心最新结果 → 事实槽够；要按请求关联 → 票据 | 未定：11MB 级序列化 + 写盘放哪 | 未定：doc vs sidecar 谁覆盖谁 | 可做 headless 探针 | **先定 1/2/3，再开工** |
| 试玩 Start/Stop | 运行期未实现；`RunCommand` FIFO 没有消费者 | 未必：`RunStatus` 事实槽可能就够 | 帧边界切换，天然满足 | 未定：运行期状态怎么建/怎么丢 | 可做 headless 探针 | **先做运行期，再决定要不要票据** |
| 物理位姿查询 | CellMap 不建 `PhysicsWorld` | 没有消费者 | — | — | — | **不做 / 删除** |
| 射线、形状查询 | 拾取是本地 doc 求交 | 没有消费者 | — | — | — | **不做 / 删除** |
| sidecar / terrain 热重载 | 装配期只读一次，热重载未做 | 若做热重载，需要“这次重载”回执 | 读文件，需拆两段 | 未定：重载后 doc 怎么办 | 可做 headless 探针 | **等热重载排期** |
| 图事务 | 已有 `RgGraphEditorService` | 已有 | 已有 | 已有 | 已有 | **不并入** |

**顺序不由本计划定**：`docs/网格编辑器_语义与进度.md` 的“下一步”把试玩生命周期排在 #4，
保存路径在 P3 未做 #6；本计划只要求第一个真实消费者先落地，谁先由进度文档拍板。

**结论：当前不开 T1。** 先把“保存”或“试玩”其中一个做成真实消费者；出现必须按请求回执的场景，
再回来开 T1。条件满足时，按下面批次执行。

### 6.1 T1：纯通道（rlgame，零设备）

- 值类型 + `submit` / `poll` / `cancelPending`；只加首个消费者需要的 kind。
- 判据：tests/test_editor_ticket.cppm（**计划新增，磁盘上还没有这个文件**；见 §7。
  不写反引号是刻意的：doc 的反引号指针判据把「反引号里的斜杠路径」当作既有文件核对，
  这里指的是将来要建的文件，用反引号会被读成"指针已失效"）。
- 完成标准：不接引擎也能证明“恰好一次、顺序、容量、取消、跨线程不撕裂”。
- 开工前提：§6.0 四条全满足；否则不开。

### 6.2 T2：第一个真实消费者（二选一）

**T2-A 保存 doc**（若先定 §6.0 条件 2/3）：

- `CellMapSession` 已有 `toLuaSource`；补“写回哪个文件”的出口与失败归因。
- 引擎侧 `drainCellMapOps` + `SaveDoc` 适配器；挂在 ticket drain。
- 慢 IO 按 §4.3：序列化在帧边界，写盘在后台；完成写结果表。
- 判据：headless 保存 → 重读 → 与内存 doc 逐字段相等；失败路径可归因；门关 = 零行为。

**T2-B 试玩 Start/Stop**（若运行期先落地）：

- 把 `RunCommand` FIFO 升级成票据，或保留 FIFO + `RunStatus` 事实槽（先证明需不需要逐条回执）。
- 运行期 = 格子规则（`planStep` / `planPush`），不接 `SimControl` / `PhysicsWorld`。
- 停止时丢弃运行期、doc 不变；`RunStatus` 继续作为事实槽。
- 判据：Start 后运行态正确、Stop 后运行期丢弃、停机时未执行票据 `cancelled`。

**不要**一次把保存、试玩、sidecar 热重载全铺开——那是“先建总线再找消费者”。

### 6.3 T3：第二个消费者

- 等 T2 的消费者稳定后再接第二个；优先选与 T2 共享同一执行位置的（例如保存之后接导出）。
- 每加一个 op，先加一条测试再接线；没有消费者的 op 不预埋。

### 6.4 T4：按真实消费者追加

- 物理位姿 / 射线 / 形状查询：CellMap 当前不需要；只有将来接入物理或场景查询时才重新评估。
- sidecar / terrain 热重载：等热重载排期；读文件同样要拆准备/完成两段。
- 保存/导出：等 §6.0 条件 2/3 拍板。
- 图事务：继续由 `RgGraphEditorService` 服务，不合并。

---

## 7. 测试

### 7.1 必有用例

| 用例 | 阳性锚点 / 反向 |
|---|---|
| 空队列 | `submit` 前 `poll` 为空；提交后票据单调 |
| 顺序 | 提交 A/B/C，drain 后结果序 = A/B/C（不是集合相等） |
| 恰好一次 | 同一 ticket 二次 `poll` 为空；结果不会被下一次 drain 复用 |
| 容量 | 第 N 条成功、第 N+1 条 `nullopt`；已有票据一条不丢 |
| 停机 | 未执行票据全部 `cancelled`；已执行的不被改写；每 ticket 一次 |
| 空 op | `submit` 空动作 / 未知 kind = 拒绝，不入队 |
| 跨线程 | 双线程各提交 N 条，结果不丢、不串、无撕裂（概率性判据只作辅助） |
| 隔离 | 两个 channel 各自一份队列与结果表 |
| 慢操作（若 T2-A） | 完成前 `poll` 为空；完成后恰好一次；停机不产生第二次回执 |

### 7.2 变异红线

- 把“每 ticket 恰好一次”改成结果表不清 → 二次 poll 用例红。
- 把 FIFO 改成按 kind 分桶 / 乱序 → 顺序用例红。
- 队满改成阻塞或扩容 → 容量用例红。
- `cancelPending` 不结算 / 结算两次 → 停机用例红。
- 结果里塞内核引用 / 指针 → 跨线程用例（或编译期）红。
- 慢操作未完成就预先写结果 / 完成后写两次 → 慢操作用例红。

### 7.3 不做动态数据竞争证明

与 `RgGraphEditorService` 一样：互斥量 + 值拷贝，并发证据是确定性用例，不是 TSan 全量证明。
确定性判据来自顺序、恰好一次、容量、取消四条。

---

## 8. 明确不做

1. **不做通用消息总线 / 通用 ring**：`rgl/scene/render_graph_editor_service*.cppm` 里“第二个**子系统**出现再抽”的规则仍然有效。
2. **不做 actor 框架 / 调度器 / 监督树**：帧循环就是调度器；只有一个 owner，没有动态 actor 拓扑（§0.2）。
3. **不把状态槽 / `EditorUiLink` 改成队列**：前者的合并是特性，后者的计数信号丢一条无所谓；票据只服务一次性操作。
4. **不做共享内存环 / 注册缓冲**：编辑器不持有内核内部引用；值拷贝是防线。
5. **不做内核主动回调 / 推送**：完成队列只回答“你提交的 op”，不广播“世界变了”。
6. **不让票据写 doc**：doc 仍由编辑器唯一拥有；试玩结束丢弃 registry。
7. **不做 undo/redo 协议**：撤销 = 编辑器发一份新状态，内核无历史。
8. **不做跨进程 / 网络**：RPC 只是薄适配层，不反向定义通道。
9. **不加超时**：票据不自动过期；编辑器 poll 不到就降频或 `cancelPending`（停机路径），不要引入定时器语义。
10. **没有消费者的 op 不预埋**：没有真实调用点的 `EditorOpKind` 不加；先有消费者再开 T1。

---

## 9. 未决问题

- **首个消费者**：保存 doc 还是试玩 Start/Stop？保存更近（`toLuaSource` 已有），但 doc vs sidecar 的写回口径未定；试玩要先把运行期做出来。
- **`RunStatus` 够不够**：Start/Stop 如果只关心最新运行态，事实槽就够；什么场景才需要逐条回执？
- **保存的 IO 位置**：1500² 约 11MB 序列化 + 写盘；先量同步成本，再决定要不要后台 worker。
- **结果表的清理**：`poll` 取走后删除；如果编辑器长时间只 submit 不 poll，结果表会一直长——队列容量 8 不约束它。消费者“每帧 poll”是约定，不是机制；要不要给结果表加窗口/上限，等第一个非每帧消费者出现再定。
- **与 `RgGraphEditorService` 合并**：两套 ticket 现在分居 rlscene / rlgame，语义不同（图事务 vs 编辑器操作）；等第二个 game 级消费者出现再抽公共类型，不提前合并。
- **`RunCommand` 迁移**：T2-B 是直接替换现有 FIFO，还是保留 FIFO 另加票据？先证明事实槽不够，再决定；同一语义不留两条路。
- **物理查询是否永远不做**：CellMap 不需要；如果将来有物理场景，再单独评估，不要借本计划预埋。

---

## 10. 判据写在哪

- tests/test_editor_ticket.cppm（T1，纯 CPU；**计划新增，尚未落地**）
- tests/test_cell_map_ticket.cppm（T2，引擎侧适配器 + 假执行器；无设备；**计划新增，尚未落地**）
- T2 各一条 headless 日志读数（保存后重读一致 / 运行态正确），进 `just shot` 或 `just smoke` 的可核对输出
- `just gates` 覆盖编译 / 测试 / 严格检查；不新增门禁脚本
