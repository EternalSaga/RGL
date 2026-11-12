# meshlet 任务线程剔除（task-thread culling）设计稿

> **状态**：调研（2026-11-10 立，**未开工**）。本文件只写 RGL 自己的契约、第一刀与验收条件；
> 外部样本（任天堂 Owl/NVN2 task shader）的观察与证据在
> [`参考资料/任天堂Owl引擎架构_调研.md`](参考资料/任天堂Owl引擎架构_调研.md)，**不搬外部代码/数据**。
> 现行 meshlet/MDI 主线仍以 [`mdi_plan.md`](mdi_plan.md) 为准；本文是它旁边一条独立设计稿。

## 0. 结论

RGL 现在的逐簇剔除是 **compute 剔除 + mesh 早退**：

- `rgl/shaders/meshlet_cull.comp.slang`：64 线程，一个线程一个 `MeshletCullItem`，算完写
  `clusterVisible[item]`；
- `rgl/shaders/meshlet.mesh.slang`：仍然按 `2 × L0 簇数` 发射，`clusterVisible == 0` 时
  `SetMeshOutputCounts(0,0)` 早退。

本设计稿要做的，是把这一步搬进 **task shader**：

- 一个 task 线程一个剔除项；
- 在 workgroup 内做**稳定压缩**；
- `DispatchMesh(2 × 可见项数)`，只给可见簇启动 mesh workgroup；
- mesh 侧从压缩表里取自己的 item，不再靠 `groupID.x` 反推原始簇号。

第一刀只做**逐对象**（per-object）任务剔除，不碰 MDI 行表；门 `meshlet.task_cull` 默认关，
关 = 今天这条 compute 路一行不动。等形状/读数稳定，再讨论整段 MDI 与阴影段。

## 1. 现状（代码事实）

| 文件 | 现状 |
|---|---|
| `rgl/shaders/meshlet_cull.comp.slang` | 64 线程；`MeshletCullItem` + `MeshletClusterHeader` + `MeshletCullPush`（6 平面 + `itemCount`，100B）；球测试与 CPU `sphereInFrustum` 同式；写 `clusterVisible`（u32/项） |
| `rgl/shaders/meshlet.mesh.slang` | 128 线程；每簇固定 2 槽（`groupID.x >> 1` = 簇，`& 1` = 半区）；`kTaskTris = 85`；`out vertices[256]` / `indices[85]`；读 `clusterVisible` 早退；`readObjectMvp(drawArgs.objectIndex)` |
| `rgl/meshlet_ranges.cppm` | `buildClusterCullItems` 按 objectSlot 升序、簇内序升序产出 item；`cullBase` 是前缀和，`cullBase + 簇内序` = 标志下标 |
| `rgl/main_meshlets.cppm` | 剔除服务容量 = 簇头表条数；`meshlet.cull` 门开时在 opaque 段之前 dispatch `meshlet_cull.comp` |
| `rgl/shaders/shadow_meshlet.task.slang` | **已有** task→mesh 通路：`numthreads(1)`、每 draw 一枚 task、`DispatchMesh(meshGroupCount,1,1,payload)`；它不是逐簇剔除，是批量派发 |
| `rgl/shaders/meshlet_cull.slang` | 反射契约：`MeshletCullItem{clusterIdx, objectSlot}`、`MeshletClusterHeader`、`MeshletCullPush` |

关键事实：**剔除项表已经长成了任务线程剔除需要的形状**——一个 item 就是「(簇, 实例)」，
有 `clusterIdx`、`objectSlot`，有前缀和 `cullBase`。不需要新造一套数据结构。

## 2. 目标形态

### 2.1 task shader

拟新增一个 task shader（文件名待定，尚未创建；与 shadow_meshlet.task.slang 分开）：

```hlsl
[shader("amplification")]
[numthreads(128, 1, 1)]
void main(uint ti : SV_GroupIndex, uint3 gid : SV_GroupID)
{
    // 每 workgroup 处理 128 个 item；itemBase 由 push 给（第一刀 = 本对象的 cullBase）
    const uint item = cullPush.itemBase + gid.x * 128u + ti;
    const bool visible = item < cullPush.itemBase + cullPush.itemCount
                      && cullTestFrustum(item);   // 与 meshlet_cull.comp 同式

    // 稳定压缩（workgroup 内前缀，不用全局 atomic）
    const uint localSlot = prefixVisible(ti, visible);
    if (visible)
        visibleItems.Store((listBase + localSlot) * 4u, item);

    // 本 workgroup 可见数由 shared memory 汇总
    if (visibleCount > 0u)
        DispatchMesh(2u * visibleCount, 1u, 1u, payload{ listBase });
}
```

- `listBase = cullPush.itemBase + gid.x * 128u`：**固定分区**，一个 task workgroup 一段；
- `visibleItems` 是 `u32 × cullItemCount`，每个 workgroup 只写自己那段；
- `DispatchMesh` 的 payload 只带 `listBase`（可以再加 `itemBase`/计数，按需要）；
- 门关时这个 SPV 不存在，走今天的 compute 路。

### 2.2 mesh 侧

新增一个 mesh 变体（`MESHLET_TASK` 宏或独立 mesh shader 文件；按 RGL 既有纪律，
**选 SPV/管线，不在 shader 里跑运行时 flag**）：

```hlsl
const uint listBase = payload.listBase;
const uint item = visibleItems.Load((listBase + (groupID.x >> 1u)) * 4u);
const uint half = groupID.x & 1u;

const MeshletCullItem it =
    cullItems.Load<MeshletCullItem>(item * uint(sizeof(MeshletCullItem)));
const uint clusterIdx = it.clusterIdx;
const uint objectSlot = it.objectSlot;
// 后续段寻址/去索引/UV 手性与 meshlet.mesh.slang 逐字同源
// readObjectMvp(objectSlot) 取代 readObjectMvp(drawArgs.objectIndex)
```

这样 mesh 侧不再依赖 `drawArgs.objectIndex` 反推 `range`，而是**由 item 自报家门**。
这也顺便为“一个 task 覆盖多个对象”留了口子，但第一刀不要求。

### 2.3 第一刀的范围

- **per-object**：每个对象一次 `drawMeshTasksEXT(ceil(itemCount/128), 1, 1)`；
  `itemBase = range.cullBase`，`itemCount = range.count`；
- 不碰 `mdi_rows.cppm`、不碰 `shadow_meshlet.task`、不碰整段 MDI 行表；
- `visibleItems` 按 `cullItemCount` 分配（与 `clusterVisible` 同量级，u32/项）；
- 门 `meshlet.task_cull` 默认 `false`；关 = 今天路径，开 = 新 task 路径。

## 3. 绑定与数据

- task 复用 `meshlet_cull.comp.slang` 的输入：`cullItems`（ByteAddressBuffer）、`clusters`
  （ByteAddressBuffer）、`scene_tables` 的 `ObjectMatrix`（binding 23）、`cullPush`；
- 新增 `visibleItems`（`RWByteAddressBuffer`，建议 binding 22，取 mesh 现有 17-21 之后的下一个空号）；
  task 写、mesh 读；
- `MeshletCullPush` 增加 `itemBase`（100B → 104B，Scalar Block Layout 4 字节对齐；C++ 生成物与
  `test_meshlet_cull_layout` 类测试同步）；
- **不用 `StructuredBuffer`**（R3 规则）：新 buffer 一律 `ByteAddressBuffer`/`RWByteAddressBuffer`；
- task 与 mesh 的 binding 并集由装配层统一登记（`meshlet_cull_service_impl.cppm` 的 binding→槽表、
  heap 槽段），不能只改 shader 不改装配。

## 4. 门与配置

建议键：`meshlet.task_cull`（布尔，放在 `runtime_config` 的 `meshlet` 块）。

- **严格类型**：与 `meshlet.assets` / `meshlet.cull` 同族，写成字符串/数字 = 启动失败点名键，
  不静默回落；
- **与 `meshlet.cull` 的关系**：`meshlet.cull` 是“要不要剔除”的总门；`meshlet.task_cull` 是
  “剔除在哪跑”的实现选择。`task_cull = true` 而 `cull = false` 建议 **fail-fast**（配置自相矛盾），
  规则进 `gate_lint`；
- **选路在装配期**：`task_cull` 决定管线/SPV 变体与 draw 形态，不是运行期 `if`；
- 键轨迹 + 未知键 lint + 覆盖率断言照 `runtime_config` 现有机制走。

## 5. 顺序与逐位不变

这是第一刀最大的风险，先写清楚：

- 今天的路径按 `cullItems` 序发射；`clusterVisible` 只是让不可见簇早退；
- 如果 task 用 `atomicAdd` 做全局压缩，可见项顺序 = 线程调度序，`coplanar = equal/ne` 那类
  共面双臂的像素结果可能变（`eNotEqual` 对写回顺序敏感）；
- 所以第一刀**只用固定分区 + workgroup 内稳定前缀**：
  - `gid.x` 决定 list 段；
  - `SV_GroupIndex` 决定段内顺序；
  - 不跨 workgroup 用 atomic；
  - 这样 item 顺序 = `(task workgroup, 组内序)`，与原始 `cullItems` 序一致。
- 即使这样，**不同 task workgroup 在 Vulkan 里没有执行顺序保证**；今天的 mesh workgroup 同样
  没有。对不透明、无混合的图，最终像素应相同；对 `eEqual/eNotEqual` 共面档，需要实测。
- **验收口径**：
  - 无剔除场景：`task_cull` 开/关截图逐位相同（构造性阳性对照）；
  - 有剔除场景：开/关可见集相同（CPU 剔除参考或 `clusterVisible` 读回对照）；
  - `coplanar = off` 的出厂锚必须逐位不变；`equal/ne` 两臂若因顺序变化，先记录读数，
    不强行改锚，必要时让 task 剔除只对 `coplanar = off` 生效。

## 6. 验证计划

1. **CPU/布局层**：`MeshletCullPush` 加 `itemBase` 后的逐字段偏移、`visibleItems` 容量、
   task 段映射（`listBase`、`item`、`half`）进 `tests/` 的契约测试；
2. **GPU 行为**：
   - 门关：`just regress` / 出厂锚逐位不变；
   - 门开：`just shot` + `imgqa`；无剔除场景逐位相同；
   - 有剔除场景：读回 `visibleItems` 或与 CPU `buildClusterCullItems` + `sphereInFrustum` 对账；
3. **命令数/工作量**：记录 task workgroup 数、`DispatchMesh` 的 mesh 组数、被剔簇数；
   与旧路径的 `2 × L0` 组数对比；
4. **设备下限**：`DispatchMesh` 的 X 不超过设备 `maxMeshOutput*`/`maxMeshWorkGroupCount`
   （128 item × 2 = 256 组/task workgroup；本机与目标设备实测确认）；
5. **`just gates`**：新 shader 进 DEP 表、schema/反射生成物、`shader_dep_check` 的 R3/R5/R7
   全部过；`meshlet_spec_checks` 的常量对账同步。

## 7. 第一刀清单

1. `MeshletCullPush.itemBase` + `visibleItems` 绑定 + 装配层槽表；
2. 新增 task shader：128 线程、每线程一 item、视锥球测试、workgroup 内稳定前缀、
   `DispatchMesh(2 × visible)`；
3. 新增 mesh 变体（或 `MESHLET_TASK` 变体）：从 `visibleItems` 取 item，其余段寻址
   与 `meshlet.mesh.slang` 同源；
4. per-object draw：`drawMeshTasksEXT(ceil(itemCount/128),1,1)`；门开时跳过
   `meshlet_cull.comp` 的 dispatch；
5. `meshlet.task_cull` 严格解析 + gate_lint + 键轨迹 + 覆盖率；
6. 上述验收与读数。

## 8. 后续（不在第一刀）

- **cone culling**：`MeshletClusterHeader` 增法线锥（axis + cutoff），packer/schema/生成物同步；
- **粗深度网格**：先有 Z-prepass / Hi-Z 或粗深度附件，再让 task 逐格走；RGL 现在没有这层，
  这是任天堂样本里真正省 GPU 的部分，但需要渲染图新增 pass 与附件；
- **整段 MDI**：一个 task 覆盖多个对象 → `meshCmdX` 从“mesh 组数”变成“task 数”，
  `mdi_rows.cppm` 的不变量 3b / `sumMeshGroupCount` / `test_mdi_shadow_emit` 要一起改；
  主 opaque 段还受“一次 draw 一个材质”约束，先不做；
- **阴影段**：阴影没有材质绑定，最容易做“整段 task 剔除”；`shadow_meshlet.task.slang` 现在是
  批量派发，改成逐簇剔除是自然的第二站；
- **非 mesh GPU 回退**：RGL 的 meshlet 路径依赖 mesh shader；如果以后要覆盖无 mesh 的设备，
  可参考 compute + 生成 vertex 的形态，但不在本稿范围。

## 9. 不做与边界

- 不引入 NVN2 的 stage buffer/ISBE ABI；RGL 继续用 Slang 的 mesh 输出与 Vulkan `DispatchMesh`；
- 不把外部（Hookshot/游戏）代码或字符串搬进仓库；
- 不在 shader 里加运行时 `if (task_cull)`：门选 SPV/管线；
- 不为了 task 剔除改变 `meshlet.cull` 的“门关逐位不变”契约；关路径必须一行不动。

## 10. 相关文件

- [`mdi_plan.md`](mdi_plan.md) — 现行 MDI/meshlet 主线与拍板；
- [`参考资料/任天堂Owl引擎架构_调研.md`](参考资料/任天堂Owl引擎架构_调研.md) — 外部样本与证据；
- `rgl/shaders/meshlet_cull.comp.slang`、`rgl/shaders/meshlet.mesh.slang`、
  `rgl/shaders/shadow_meshlet.task.slang`；
- `rgl/meshlet_ranges.cppm`、`rgl/main_meshlets.cppm`、`rgl/main_meshlet_tables.cppm`；
- `rgl/shaders/meshlet_cull.slang`、`rgl/shaders/meshlet_cull_schema.lua`。
