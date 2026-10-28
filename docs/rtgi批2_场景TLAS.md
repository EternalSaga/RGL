# RTGI 批 2 —— 场景 TLAS 装配（把批 1 的 BLAS 变成"射线打得到的世界"）

> **状态**：现行（2026-10-28 立，批 1 收满之后）。批 1 = `docs/rtgi批1_加速结构装配.md`。
> 立项与裁决依据 = `docs/rtgi_plan.md` §8（拍板 ⑤ 已裁 ray_query 为三形式统一原语、阶梯 1→3→2
> 定死）与 §8.1（拍板 ⑥ 动态物体必须参与）。资产侧前置 → `docs/rtgi资产调研.md`。

## 0. 本批在阶梯里的位置

批 1 交付的是**孤立的 BLAS**：1591 枚、471 MiB、启动 315 ms，但**没有任何射线能打它们**——
ray query 只能对 **TLAS** 发射（`traceRayEXT` 的入参是 TLAS 句柄），BLAS 只作为 TLAS 实例数组里的
`accelerationStructureReference` 被引用。所以本批第一刀不是"接 GI"，是**把批 1 那堆句柄接成一个
可追的世界**。

排期（每格独立可交付、独立有判据）：

| 刀 | 交付 | 状态 |
|---|---|---|
| 3 | **TLAS 装配**：实例数组（世界变换 + 指向 BLAS）+ 三条设备上限首次读数 + 显存/耗时账 | ⬜ |
| 4 | 引擎侧 ray query compute pass：吃 TLAS、输出**命中事实**（不是颜色）到一张调试图 | ⬜ |
| 5 | 形式 1（载入预烘）：世界空间 irradiance 缓存 + 闭式对拍（双平面场有解析解） | ⬜ |

⚠ 刀 4 之前，"RT 在引擎里跑通"这句话只到"数据在 GPU 里躺着"为止，**别提前当成已验证**。

## 1. 刀 3 的开工 brief（设计前提全部实测或带出处，逐条别再查第二遍）

### 1.1 两个设计决定（主 agent 拍定，实现照做；要改先在本文写明理由）

**决定 A：实例数组的下标 = `objectSlot`，稠密无洞。**
依据两条已实测的事实：
- ray query 提交命中后 `CommittedInstanceIndex()` 返回的是**TLAS 实例数组下标**，
  **不是** `instanceCustomIndex`（分辨器：把 customIndex 写成 0xAA/0xAB，读数落在 {0,1}）
  → `docs/rtgi批1_加速结构装配.md` §2 **Q3**。
- 槽位由 `NextObjectSlot` 单调领取（`rgl/builtin_geometry_impl.cppm` 与 `rgl/model_importer_impl.cppm` 里
  `meshRef.objectSlot = rg.ctx().get<NextObjectSlot>().next++` 那两行）⟹ 天然稠密 `0..M-1`。

⟹ 把数组按 slot 排布，**刀 4 的着色器就能用 `instanceIndex` 直接当 `objectIndex` 查
`ObjectDraw` / 材质表，不需要任何反查表**。这是本刀唯一必须做对的排布约束，做错了刀 4 要背一张
永久映射表。

**决定 B：实例的世界变换取 `Transform::absolute`（注册期定型的静态真相源），但**必须**配一条
"与光栅那份对账"的运行时检查，不许把"两者相等"当假设。**
- 静态真相源 = `Transform::absolute`（double，唯一被写的世界矩阵；运行期无 system 改写它）。
- 光栅每帧吃的是 `RenderListState::matrices[slot]` = `spin.matrix × toRelativeModel(tf.absolute)`
  （`rgl/render_list_impl.cppm` 里 `state.matrices[meshRef.objectSlot] = toRelativeModel(...)` 那行）。
- 二者在 **spin 关 + rebase 恒等** 时逐位相等（出厂 `configs/scene.lua` 的 `spin = false`，
  且 `tests/test_coordinate_rebase.cppm` 钉着这条）。
- ⚠ 但"相等"是**配置条件**，不是结构保证：spin 一开，TLAS 就与主画面分叉，而**画面照样是满的**、
  GI 只会"看着有点不对"。⟹ 本刀要落一条**一次性对账**：首帧把 `matrices[slot]` 与建 TLAS 用的
  那份逐槽比，超阈值打 WARN 带最大偏差。**这条检查是本刀的护栏，不是可选项**——它把"静默分叉"
  变成"出声"，也正是拍板 ⑥ 开工时的第一个读数（差多少 = 每帧 refit 要还的债）。

### 1.2 已定死的事实（读代码/规范得到，别再推断）

| 事实 | 出处 |
|---|---|
| 引擎侧**从未调用过** `vkGetAccelerationStructureDeviceAddressKHR`（全 `rgl/` 零命中，只有测试夹具用） | 调研（grep 全仓）⟹ 本刀要补一条"逐资产 AS 设备地址"出口 |
| `RtAssembly::Impl::entries` 是私有 `std::vector<BlasEntry>`，**无访问器**；`BlasEntry{backing, acceleration}` 成员声明序是**功能性的**（逆序析构 = 先毁句柄再毁 buffer） | `rgl/rt_assembly_impl.cppm` 的 `BlasEntry` 与 `Impl::entries` |
| raii 入口名**去掉了 `Device`**：`getAccelerationStructureAddressKHR(AccelerationStructureDeviceAddressInfoKHR)`，走 hpp dispatcher，**不必手写 PFN 表** | `vulkan_raii.hpp:5248`、`:23258-23268` |
| `VkTransformMatrixKHR` = `float matrix[3][4]`（**3×4 行主序 48B**），而对象矩阵表是 4×vec4 列主序 64B ⟹ **不能 memcpy**，转置式 `matrix[r][c] = m[c][r]`（已实测，A1 变异担保） | `vulkan_core.h:17823-17825`、`docs/rtgi批1_加速结构装配.md` §1「对象矩阵表不能直接喂 TLAS」条 + §2 **Q4** |
| **没有 `instanceIndex` 这个字段**；位域是 `instanceCustomIndex:24 / mask:8 / instanceShaderBindingTableRecordOffset:24 / flags:8`，加 `accelerationStructureReference:u64`，整枚 64B | `vulkan_core.h:17840-17847`、`vulkan_structs.hpp:4893-4900` |
| TLAS 构建：`geometryType` **必须** `eInstances`、`geometryCount` **必须** 1、`primitiveCount` = 实例个数 | `Vulkan-Docs/chapters/accelstructures.adoc:844-850`、`:2413-2421` |
| 实例数组来源 buffer 的 usage：`ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_KHR`（`VUID-…-geometry-03673`，同一条 VUID 也管 `instances.data`）+ `SHADER_DEVICE_ADDRESS`；`arrayOfPointers=FALSE` 要 **16B 对齐**（VMA 基址已实测只落 64/128 ⟹ **天然满足**，不像 scratch 那次要手动 `alignUp`） | `…/build_acceleration_structure_device_common.adoc:29-37`、`:121-136`；VMA 对齐实录 → `rgl/rt_assembly_impl.cppm` 里 `queryScratchAlignment` 的调用点注释 |
| 每个 `accelerationStructureReference` 必须是 0 或 `vkGetAccelerationStructureDeviceAddressKHR` 对合法 BLAS 的返回值 | `…device_common.adoc:143-150`（`-pInfos-12281`） |
| 夹具已跑通过的 TLAS 形态与尺寸账：2 实例 `as=704B`、1 实例 `448B` | `tests/test_rt_assembly.cppm` 的 `buildTlas`、`docs/rtgi批1_加速结构装配.md` §2 **Q1** |
| 三条设备上限 `maxInstanceCount` / `maxGeometryCount` / `maxPrimitiveCount` **本仓零落盘读数**（规范里没有 `maxAccelerationStructureInstanceCount` 这个名字） | 调研（全仓 grep）⟹ 本刀首次读数 |
| 现成的取属性路：`device.getPhysicalDevice().getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceAccelerationStructurePropertiesKHR>()`（scratch 对齐那步已经在这么干，**不用动设备创建期 pNext**） | `rgl/rt_assembly_impl.cppm` 的 `queryScratchAlignment` |
| `rlvk.cppm` **缺**这些导出，按字典序补 `export using`（不要在业务文件 `#include` Vulkan 头）：`AccelerationStructureInstanceKHR`、`TransformMatrixKHR`、`AccelerationStructureDeviceAddressInfoKHR`、`GeometryInstanceFlagBitsKHR`、`AccelerationStructureGeometryInstancesDataKHR` | `rgl/rlvk.cppm` 现有 AS 相关 `export using` 那三段 |
| 现成的分配路 `allocateGpuBuffer(device, resources, bytes, usage, name)`；CPU 写回用 `VmaBuffer::getMappedData()` | `rgl/rt_assembly_impl.cppm` 的 `allocateGpuBuffer`、`rgl/VmaBuffer.cppm` 的 `getMappedData` |
| 实例数天花板：`kSceneMatrixCapacity = 4096`（出厂 bistro 已用 39%）。`docs/rtgi_plan.md` §3.2 明确登记"RT 的 instance 表顶到同一堵墙"，且**用户那条"表够用"裁决的作用域不含 RT** | `rgl/scene_data.cppm` 的 `kSceneMatrixCapacity` |

### 1.3 要做什么

1. **`RtAssembly` 加 TLAS**（同模块，不新开 `.cppm`——TLAS 天生引用 BLAS 句柄，分开持有只会把
   析构次序变成人肉契约）：
   - 逐资产 AS 设备地址的出口（决定 A 的排布 ⟹ 地址数组按资产 id 排）。
   - `buildTlas(实例数组)`：实例 = `{objectSlot, assetId, glm::mat4 world}`；内部做转置、填位域、
     分配实例 buffer（host-visible，CPU 直写）、`cmdBuildAccelerationStructuresKHR`（TLAS 用
     **自己的** scratch，但可复用那块倍增逻辑）。
   - 汇总日志一行：**实例数、TLAS backing 字节、实例数组字节、耗时 ms、三条设备上限读数**。
     这行是本刀主要可观测产物，也是 §3.2 那笔"TLAS 多少字节"的**首次结账**。
   - `maxInstanceCount < 实例数` ⟹ 返回 Error（不是静默截断）。
2. **接线**（`rgl/main_impl.cppm`）：门开、且 `buildSceneBlas` 成功之后，扫
   `registry.view<MeshRef, Transform>()` 建实例数组（`MeshRef.asset` → 哪枚 BLAS，
   `MeshRef.objectSlot` → 数组下标），调 `buildTlas`。门关一行不执行。
   ⚠ 时序：`MeshRef` 在实体注册期才成形（`main.cppm:613` 已写明），**晚于** `uploadModelAssets`。
3. 🔴 **决定 B 的那条一次性对账**（首帧，WARN 带最大偏差）。
4. **纯 CPU 判据**（`just test` 就跑，落 rlbase）：转置与位域打包这段是纯函数，必须独立测——
   期望值**闭式手算**（单位阵 / 纯平移 / 纯缩放 / 一次旋转各给一份手算的 3×4），
   **不许取被测码的输出当期望值**。阳性锚点：拿一个非对称矩阵（转置了才相等）钉住"没转置"这个失效。
5. **设备侧判据** = 引擎冒烟：`just smoke --set rtgi.enabled=true` 要求 `errors=0` **且** TLAS 汇总行
   出现、实例数与 `instancing:` 那行的 M 一致。门关态要求**没有** TLAS 行、零分配。

### 1.4 明确不做（做了就是没有消费者的预留）

- **不建 descriptor heap 槽、不写 shader、不 dispatch**——那是刀 4。
- **不做每帧 refit / rebuild**——那是拍板 ⑥，本刀只留"对账检查"把它的第一条读数拿到手。
- **不动 `kSceneMatrixCapacity`**（`static_assert` 冻着，且裁决作用域已登记）。
- 不碰 shader / schema / 仓库 `configs/`（碰了要 `just reflect`，且会动出厂锚）。

## 2. 验收口径（每刀都跑，不许省）

- `just gates` 四步全绿（读法：`>日志 2>&1; echo RC=$?`，**别用管道判绿**）。
  ⚠ 债-162：`just test` 构建步会偶发 clang 前端崩溃（`exit 139`/`135`），**那是工具崩了不是判据红**，
  重跑一次再判定。
- **三枚截图锚各连跑两次**（单次不算数）：门关三脚 `7ab9c6b6…` / 出厂默认 `6a3f48b0…` /
  湿面消融 `2fee04a3…`。配方 → `docs/还债总账.md` 的对应条目。
- 门开 / 门关两次冒烟各一次，`errors=0`。
- 变异：纯 CPU 判据那部分照 `skill rgl-test-discipline` 实跑并留"红在哪一行"。
