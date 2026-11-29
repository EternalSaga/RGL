# 编辑器 ticket 通道：设计与落地计划

> ⚠ **历史标注**：文中把旧 MeshDoc 编辑器写成当前存在的段落写于 P2b-2c 之前；旧 MeshDoc 编辑器（含 `main_mesh_doc*` / `mesh_doc*` / `mesh_grid_rules` / qa/configs/mesh_grid）已删除，以下为历史记录，当前唯一编辑器 = CellMap。
>
> **一句话**：doc / view / 参数是**状态**，继续用单槽收敛；试玩、保存、查询这类**一次性操作**才发**票据**——入队拿 ticket，帧边界执行，完成结果按 ticket 取一次。内核只回答“你这条 op 怎么了”，不主动推运行时状态，更不反写 doc。
>
> **状态**：设计已定，代码未落地（2026-11-27）。本文是 T1 起的执行依据；落地时按批次改状态行，不另开讨论稿。
>
> **上游**：`docs/网格编辑器_语义与进度.md` §0.2（单向权威、双向观测）、`docs/网格回合编辑器_plan.md` §1.1（doc 与 registry 的写方向）、`docs/渲染图S5_运行期API_计划.md` §7（已有的 ticket 实现与“第二个消费者出现再抽象”）。

---

## 0. 这份文档解决什么

上一轮讨论的结论是：**通用 io_uring 不对症**——它改的是交接方式，不改权威归属；深队列、乱序完成、共享缓冲恰好是这里最该避免的三样。但 io_uring 有一半值得借：**每条一次性操作有票据，完成恰好一次，失败/取消可归因**。

代码里已经有一份这个形状：`RgGraphEditorService`（`rgl/scene/render_graph_editor_service.cppm`）的 `submit / drain / poll(ticket) / cancelPending`。它服务的是**图事务**（试算、提交、读确定版本）。本文把同一形状**只**扩到编辑器通道里真正需要回执的那一类操作，不推广成通用总线。

### 0.1 借与不借

| io_uring | 借不借 | 这里的形态 |
|---|---|---|
| 提交队列 / 完成队列 | 借形状 | `submit(op) -> ticket` / `poll(ticket) -> result` |
| `user_data` | 借 | `ticket`（单调递增，edit/query 共用计数器） |
| 深队列 | 不借 | 状态用单槽；命令队列小容量（先 8），满了当场拒绝 |
| 乱序完成 | 不借 | 严格 FIFO，完成序 = 入队序 |
| 注册缓冲 / 固定文件 | 不借 | 进出都是值拷贝，编辑器不持有内核内部引用 |
| SQPOLL / 内核主动读用户内存 | 不借 | 引擎只在帧边界 `drain`，不主动碰编辑器内存 |
| 取消 | 借 | 停机 `cancelPending`，未执行票据结算成 `cancelled` |
| linked ops / 依赖链 | 不借 | 编辑器自己保证顺序；通道不解释依赖 |

---

## 1. 现状：状态槽 + 命令 FIFO + 事实槽

| 车道 | 语义 | 现有实现 | 缺什么 |
|---|---|---|---|
| **状态槽** | last-write-wins，中间版本可丢 | `EditorChannel::docSlot` / `viewSlot`（`rgl/game/mesh_editor/editor_channel.cppm`） | 无（这是对的，不要改） |
| **命令 FIFO** | 每条都执行，顺序固定 | `EditorChannel::runCommands`，容量 8，`pushRunCommand` / `takeRunCommand` | 没有票据、没有结果；`main_mesh_doc` 的 drain 还没消费 |
| **事实槽** | 最新值，窥视不消费 | `RunStatus` / `ApplyReport`，`publishStatus` / `publishApplyReport` | 只能表达“最新是什么”，不能表达“我这条怎样了” |

另外两处事实：

- **图事务已经有票据**：`RgGraphEditorService` 的队列 / 结果表 / `expectedRevision` / `cancelPending` 是现成模板（`docs/渲染图S5_运行期API_计划.md` §7）。
- **运行期查询没有合法入口**：`PhysicsWorld::pose` 是同步函数，只能在引擎线程调；编辑器线程要显示物理位姿，现在没有路。

所以本文**不是再加第四条**：命令 FIFO 本来就是票据队列的雏形（只是没有回执）；T3 把它升级成票据，查询也走同一条。最终去程 = 状态槽 + 票据队列，回程 = 事实槽。

---

## 2. 决策：什么数据走哪条车道

| 数据 / 操作 | 车道 | 理由 |
|---|---|---|
| doc、view、相机、参数当前值 | **状态槽** | 编辑器连续改 100 版只有最后一版值得执行；合并是特性 |
| 试玩 Start / Stop | **票据队列**（替换现有无回执 FIFO） | 需要知道“这条命令被执行了 / 被拒了 / 停机取消了” |
| 保存 / 导出 / 烘焙 | **票据队列** | 一次性副作用，必须恰好一次回执 |
| 物理位姿查询、射线查询、有效参数查询 | **票据队列** | 需要“这次请求的结果”，不是“最新是什么” |
| 每帧都要看的高频观测量 | **状态槽（快照）** | 每帧覆盖一个 snapshot，比每帧发 query 便宜；票据只用于低频按需查询 |
| 选中 / 悬停 / 拾取 | **编辑器本地** | 不跨线程；不要因为有了票据就把本地计算搬进内核 |

**判据**：这条操作如果丢了，编辑器会不会做错决定？会 → 票据；不会 → 槽。

---

## 3. 契约

### 3.1 值类型（先定不变量，字段由第一个真实消费者定）

放在 `rgl/game/mesh_editor/`，与 `editor_channel` 同层，保持“零设备、零 ECS、零 JSON”：

```text
EditorOpKind   { QueryPhysicsPose, QueryRaycast, RunStart, RunStop, SaveDoc, ... }
EditorOp       { ticket, kind, 按 kind 解释的 POD 参数 }
EditorResult   { ticket, ok, refusal?, 按 kind 解释的 POD 结果 }
```

约束：

- **不 import rlscene / 物理类型**。查询参数用槽号 / 射线值，结果用 `double[3]` / `float[4]` 这类 POD；引擎侧适配器再翻译成 `PhysicsPose`。
- 失败原因用**码 + 可读串**，不要只有字符串（照 `RgRefusal` 的做法）。
- 不在类型里放指针、引用、`std::function`、内核内部句柄。

### 3.2 十条不变量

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

### 3.3 容量与背压

- 命令 + 查询共用一条 FIFO，容量**先沿用现有命令队列的 8**；查询类接进来后若读数证明不够再抬，不自动扩容。
- 满了 = 当场 `nullopt`。UI 侧的正确反应是**合并/降频**（例如拖动中只保留最新意图），不是重试到成功。
- 高频连续量（gizmo 拖动、每帧位姿）**不准走票据**，走状态槽；这是容量能保持小的前提。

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
文件热重载 → 编辑器 doc drain → shader 热重载 → RPC tick → 图 drain
```

新增 `编辑器 ticket drain` 建议排在**图 drain 之后**：

- 都在 system 链之前，所以 `RunStart` 本帧就能让物理看到；
- 排在后面，查询读到的是本帧已提交的图 / 上一帧末的物理状态；
- 若以后需要“本帧物理步进之后”的查询，另开 postCamera 快照，不要把 drain 挪进 system 链（帧边界单写者的前提会破）。

### 4.2 查询看到的是哪一帧

帧边界 drain 在物理步进之前，所以 `QueryPhysicsPose` 读到的是**上一帧末**的位姿，最多落后一帧。这是可接受的口径，但必须在结果里说清楚（结果带 `frameId`，或文档钉死“落后 ≤1 帧”）。不要为了“同帧”把查询塞进物理 system。

---

## 5. 与现有模块的接线

| 位置 | 改什么 |
|---|---|
| `rgl/game/mesh_editor/editor_channel.cppm` | 增加票据队列 + 结果表 + `cancelPending`；保留 doc/view/事实槽不动 |
| rgl/app/main_mesh_doc.cppm | 消费 `RunCommand`（改走票据）；实现 `drainEditorOps`；暴露 `wireEditorTicketDrain(registry)`（从 ctx 取通道） |
| `rgl/app/main_impl.cppm` | 在 `wireGraphEditorDrain` **之后**调 `wireEditorTicketDrain`——执行序 = 图 drain 之后（§4.1） |
| `rgl/app/main_wiring.cppm` | 不碰票据语义；只保留通用的 `appendConfigReloadHook` |
| 引擎侧适配器（新小模块或 `main_mesh_doc` 内） | `EditorOpKind` → `PhysicsWorld` / `SimControl` / 文件保存；switch 穷尽，不写 `default` |
| `physics_scene` / `sim_clock` | 不加新接口；票据只是它们现有同步入口的调用者 |

**边界**：`rlgame` 不认识 `registry` / `PhysicsWorld`；引擎侧适配器住 `rgl/app`，不要塞进 `editor_channel`。依赖方向仍是 `rgl(app) → rlgame → rlscene/rlbase`，不许反向。

---

## 6. 落地批次

### T1：纯通道（rlgame，零设备）

- 值类型 + `submit` / `poll` / `cancelPending`。
- 判据：tests/test_editor_ticket.cppm（计划新增，见 §7）。
- 完成标准：不接引擎也能证明“恰好一次、顺序、容量、取消、跨线程不撕裂”。

### T2：只读查询（第一个真实消费者：物理位姿）

- 引擎侧 `drainEditorOps` + `QueryPhysicsPose` 适配器。
- 挂进 `ConfigReloadHook`（图 drain 之后）。
- 判据：headless 场景里查询一个已知静态体 / 动态体，结果与 `PhysicsWorld::pose` 同值；门关 = 零行为。
- 🔴 先只做**一个**查询。不要一次性把 raycast、shape query、有效参数全铺开——那是“先建总线再找消费者”。

### T3：一次性命令（Run Start/Stop）

- 把现有 `RunCommand` FIFO 升级成票据；消费 `SimControl`（pause / step / speed 已有，不新增物理接口）。
- 停止时丢弃运行期、doc 不变；`RunStatus` 继续作为事实槽。
- 判据：Start 后 `SimControl` 状态正确、Stop 后运行期丢弃、停机时未执行票据 `cancelled`。

### T4：按真实消费者追加

- 保存 / 导出：等序列化格式（`docs/编辑器地基_三议题_讨论稿.md` §4）拍板后再接。
- 射线 / 形状查询：等编辑器真的需要“按物理位姿拾取”或“贴地吸附”时再加。
- 每加一个 op，先加一条测试再接线；没有消费者的 op 不预埋。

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

### 7.2 变异红线

- 把“每 ticket 恰好一次”改成结果表不清 → 二次 poll 用例红。
- 把 FIFO 改成按 kind 分桶 / 乱序 → 顺序用例红。
- 队满改成阻塞或扩容 → 容量用例红。
- `cancelPending` 不结算 / 结算两次 → 停机用例红。
- 结果里塞内核引用 / 指针 → 跨线程用例（或编译期）红。

### 7.3 不做动态数据竞争证明

与 `RgGraphEditorService` 一样：互斥量 + 值拷贝，并发证据是确定性用例，不是 TSan 全量证明。确定性判据来自顺序、恰好一次、容量、取消四条。

---

## 8. 明确不做

1. **不做通用消息总线 / 通用 ring**：`docs/渲染图S5_运行期API_计划.md` §7.1 的规则仍然有效——第二个**子系统**出现再抽。
2. **不做共享内存环 / 注册缓冲**：编辑器不持有内核内部引用；值拷贝是防线。
3. **不做内核主动回调 / 推送**：完成队列只回答“你提交的 op”，不广播“世界变了”。
4. **不让票据写 doc**：doc 仍由编辑器唯一拥有；试玩结束丢弃 registry。
5. **不把 doc/view 改成深队列**：中间版本可丢是设计，不是缺陷。
6. **不做 undo/redo 协议**：撤销 = 编辑器发一份新状态，内核无历史。
7. **不做跨进程 / 网络**：RPC 只是薄适配层，不反向定义通道。
8. **不加超时**：票据不自动过期；编辑器 poll 不到就降频或 `cancelPending`（停机路径），不要引入定时器语义。

---

## 9. 未决问题

- **查询清单**：T2 只做物理位姿；射线查询是否值得在编辑器侧做，而不是继续用 doc 本地求交？
- **高频观察**：物理位姿是否应该改成“每帧快照槽”而不是按需查询？如果编辑器每帧都要画 gizmo 跟随，快照更合适。
- **结果丰富度**：失败原因用几个码就够，还是需要结构化 `RgRefusal` 同款？
- **与 `RgGraphEditorService` 合并**：两套 ticket 现在分居 rlscene / rlgame，语义不同（图事务 vs 编辑器操作）；等第二个 game 级消费者出现再抽公共类型，不提前合并。
- **`RunCommand` 迁移**：T3 是直接替换现有 FIFO，还是保留 FIFO 另加票据？建议直接替换——同一语义不留两条路。

---

## 10. 判据写在哪

- tests/test_editor_ticket.cppm（T1，纯 CPU；计划新增）
- tests/test_editor_ticket_drain.cppm（T2，引擎侧适配器 + 假执行器；无设备；计划新增）
- T2 / T3 各一条 headless 日志读数（查询值 / 运行态），进 `just shot` 或 `just smoke` 的可核对输出
- `just gates` 覆盖编译 / 测试 / 严格检查；不新增门禁脚本