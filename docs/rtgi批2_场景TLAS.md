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
| 3 | **TLAS 装配**：实例数组（世界变换 + 指向 BLAS）+ 三条设备上限首次读数 + 显存/耗时账 | ✅ **交付**（`bef4531`，读数 §1.5）：1591 实例 / backing 360832 B / 实例数组 101824 B；决定 A 由「实例数 = `instancing:` 的 M」这条读数确认；三条设备上限首次落盘。⚠ 决定 B 的前提被实测推翻并改判为「只对残差出声」（§1.1），另立债-164 与刀 4 硬约束（§1.6）|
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
- 两份的空间**不同**：TLAS 住**绝对空间**，光栅住**减过渲染原点的相对空间**（`coordinate.rebase`
  出厂默认 true，`configs/runtime.lua:277`，批 5 门开）⟹ 它们**天然差一个原点平移**，这不是坏了。
  单变量实测（本机，门开冒烟）：

  | 配置 | 门开冒烟 | 原始偏差 |
  |---|---|---|
  | `--set rtgi.enabled=true` | `errors=0` | **1.102e+00**（= 渲染原点 x，原点 `(1.102, 0.750, 1.047)`）|
  | `--set rtgi.enabled=true --set coordinate.rebase=false` | `errors=0` | **0.000e+00**（1591 槽全比对）|

  ⟹ 分叉**完完全全只是渲染原点这一个纯平移**，没有别的成分。
- 🔴 **本刀的判据是「残差」，不是「原始偏差」（2026-10-28 改判，owner 拍定）**。原写法（偏差超阈值就响）
  在出厂配置下**每次启动必响、永远响**——而**恒响的警告等于没有警告**：它会把人训练成跳过
  `warnings=1`，于是真分叉来的时候它混在噪音里没人看见（同 `docs/rtgi_plan.md` 里 `layoutDrift`
  那一族"加了东西反而让判据失效"）。改判后：
  - **残差** = 逐槽比 `matrices[slot]` 与 `toRelative(TLAS_world[slot], 本帧渲染原点)`，取最大分量差
    —— 即把 TLAS 那份用**光栅同一个原点、同一条减法**搬进相对空间之后再比。
    🔴 必须复用 `coordinate_rebase::toRelative`，**不许自己写一遍减法**（自己写 = 给"渲染原点怎么参与"
    开第二个真相源，而这条检查判的正是它）。这也是对账函数住 `coordinate_rebase` 而不是
    `scene_context` 的原因（后者已被前者 import，反过来 import 就是同层循环）。
  - INFO 行**两个数都打**（残差 + 原始偏差 + 原点）：只剩残差的话，将来有人看到"残差 0 但两份数值
    不同"会以为检查没跑。WARN 只判残差（阈值 `kTlasReconcileWarn`）。
  - 于是行为变成：rebase 开 + spin 关（= 出厂）⟹ 残差 ~0 ⟹ **不响**（门开冒烟回到 `warnings=0`）；
    spin 开 / 有动态物体 / 资产变换算错 ⟹ 残差 ≠ 0 ⟹ **响**。
  - ⚠ **这条检查现在真正判的是「spin / 动态物体 / 资产变换算错」，不再判 rebase 平移**——后者是按
    设计的事实，由刀 4 显式处理（§1.6）。它同时是拍板 ⑥ 开工时的读数：残差非零的那部分 = refit 要还的债。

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
| 现成的取属性路：`device.getPhysicalDevice().getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceAccelerationStructurePropertiesKHR>()`（scratch 对齐那步已经在这么干，**不用动设备创建期 pNext**） | `rgl/rt_assembly_impl.cppm` 的 `queryAsProperties`（刀 3 起它是唯一属性查询口，scratch 对齐与三条上限同源；原名 `queryScratchAlignment`）|
| `rlvk.cppm` **缺**这些导出，按字典序补 `export using`（不要在业务文件 `#include` Vulkan 头）：`AccelerationStructureInstanceKHR`、`TransformMatrixKHR`、`AccelerationStructureDeviceAddressInfoKHR`、`AccelerationStructureGeometryInstancesDataKHR` —— 交付时补了这四条；🔴 **`GeometryInstanceFlagBitsKHR` 没补**：实例级 flags 恒 0（不覆盖任何行为），代码里不出现这个枚举名，而 rlvk 自己的维护规矩是"导出名单 = 全代码库实际用词"，以后真要 `eForceOpaque` 时再补 | `rgl/rlvk.cppm` 现有 AS 相关 `export using` 那三段 |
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

### 1.5 刀 3 交付实测（2026-10-28，本机 strixhalo-gentoo / RADV STRIX_HALO）

读数出处 = `build/rgl/smoke_run.log`（`just smoke --set rtgi.enabled=true`，VVL 默认常开）。

| 量 | 读数 |
|---|---|
| TLAS 实例数 | **1591**（= 同一次日志 `instancing:` 那行的 M，逐字相同）|
| TLAS backing | **360 832 B**（≈ 227 B / 实例；夹具 1 实例 448B、2 实例 704B 的同一量级）|
| 实例数组 buffer | **101 824 B** = 1591 × `sizeof(VkAccelerationStructureInstanceKHR)`(64) |
| TLAS 构建耗时 | **读数区间 1.85 ~ 4.74 ms**（含排布 + CPU 直写 + 尺寸查询 + 一次 GPU 往返）。逐次读数与出处：本轮两次 **2.33 / 4.22 ms**（日志在盘 `r2_smoke_on2_engine.log` / `r2_smoke_on_engine.log`）；第一轮两次 **3.40 / 4.74 ms**（引擎日志已被后续冒烟覆盖，只剩报告记录）；owner 亲跑另读到 **1.85 ms**。🔴 **未定因、别当基线用** —— 同一构建同一配置的 run-to-run 带，owner 拍定不追因 |
| 门开态总账 | BLAS 1591 条 / 471 MiB / 316~320 ms（与批 1 结案账一致）+ 本刀 TLAS 0.35 MiB |
| `maxInstanceCount` | **16 777 215**（= 2²⁴−1，与实例位域同宽）— 本仓首次落盘 |
| `maxGeometryCount` | **16 777 215** — 本仓首次落盘 |
| `maxPrimitiveCount` | **536 870 911**（= 2²⁹−1）— 本仓首次落盘 |
| 首帧对账（改判后）| 比对 1591 槽 / 光栅未写 0 / 越表 0 / **残差 1.192e-07**（槽 60）/ 原始偏差 1.102e+00 / rebase=true 原点 (1.102, 0.750, 1.047) ⟹ 残差 < 阈值 1e-6 ⟹ **不响**，门开冒烟 `warnings=0` |

⚠ `kSceneMatrixCapacity = 4096` 仍是真正先到的墙（出厂已用 39%），设备上限那三条差三个数量级以上。

**与 §1.3 brief 的三处偏离（都是交付时判断"照抄 brief 会更坏"，逐条写明）**
1. `TlasInstanceDesc::world` 用 `glm::dmat4` 而不是 brief 写的 `glm::mat4`：brief 同时要求"取
   `Transform::absolute`"，而它是 `dmat4`。用 double 让 **double→float 的收窄只发生在
   `placeTlasInstances` 一处**（并被单测钉住），用 float 则收窄散在调用点（第二个消费者出现就是两种答案）。
2. `BlasInput` 新增 `assetId` 字段：地址表要按资产 id 排（决定 A），而"按 `buildBlas` 的调用顺序隐含
   排布"在调用点改了之后**没有任何编译错误**，只会让 TLAS 把 A 网格挂到 B 实例上。
3. 批 1 的 `createBlasEntry` 改成模板 `createAsEntry<EntryType>`（BLAS/TLAS 共用）：TLAS 需要同样的
   "背身 buffer + 句柄"那一对，复制 16 行会造出第二个可漂点。`BlasEntry` 本体**没改名**（本文件
   §1.2 那条"成员声明顺序是功能性的"按这个名字记着，改名会让它悬空），TLAS 用的是同构的 `TlasEntry`。

**门开首跑被 VVL 抓到的一条（已修，记在这里免得被读成"一次通过"）**：
`geometry.instances.sType must be VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR`
——`VkAccelerationStructureGeometryDataKHR` 是**联合体**，`geom{}` 不会把 `instances` 那段的 `sType`
初始化，`vkGetAccelerationStructureBuildSizesKHR` 与 `vkCmdBuildAccelerationStructuresKHR` 各报一条
error。单元测试与门关冒烟都抓不到它（不碰设备 / 不碰 AS 入口）。

### 1.6 🔴 刀 4 的硬约束：TLAS 在绝对空间，光栅在相对空间（本刀不解决，刀 4 必须处理）

**事实**：本刀建出来的 TLAS，实例世界矩阵是 `Transform::absolute` —— **绝对空间**。而光栅着色器里
所有世界坐标都**减过渲染原点**（`coordinate.rebase` 出厂默认门开，原点每帧跟相机走并 snap 到级联
纹素粒度）。两个空间差的就是那一个原点平移。

**⟹ 刀 4 的 ray query pass 必须把渲染原点加回射线原点**（`rayOrigin_relative + origin` 再去追），
或等价地把命中点减回相对空间再参与后续着色/合成。**不做这一步的后果**：GI 整体偏移一个原点量，
而**画面照样"看着像对的"** —— 偏移是平滑的、没有断裂，单帧截图看不出任何异常，只有闭式对拍或
已知几何的差分才量得出来。

**实测依据** = §1.1 那张单变量表（rebase 开 = 偏差 1.102e+00 = 原点 x；rebase 关 = 0.000e+00，
1591 槽全比对）。首帧对账的 INFO 行现在同时打**残差**与**原始偏差**，后者就是这个偏移量的实时读数。

⚠ **另有一条本刀不解决的风险，必须一起读**：`VkTransformMatrixKHR` 是 **float32、没有 double 形态**
（`vulkan_core.h` 里就是 `float matrix[3][4]`），而整个相对坐标工程存在的理由恰恰是"绝对 float32
会飘"（债-85 ①：抖动量级由**相机离原点多远**决定，实测 0.5px 爬行触发点 ≈ 7.6e5 世界单位）。
把绝对世界矩阵塞进 float32 实例矩阵，在远工作点上会**重新引入**那条被 rebase 消掉的误差 ——
本刀**不解决**：出厂 bistro 就在原点附近（原点量级 1.1 m），float32 在这个量级上的 ULP 是 1e-7，
平移对它无影响。这条风险已登记为独立债 → `docs/还债总账.md`。刀 4 之后若把 RT 推到远工作点场景，
先读那条债，别在这里临时发明方案。

## 2. 验收口径（每刀都跑，不许省）

- `just gates` 四步全绿（读法：`>日志 2>&1; echo RC=$?`，**别用管道判绿**）。
  ⚠ 债-162：`just test` 构建步会偶发 clang 前端崩溃（`exit 139`/`135`），**那是工具崩了不是判据红**，
  重跑一次再判定。
- **三枚截图锚各连跑两次**（单次不算数）：门关三脚 `7ab9c6b6…` / 出厂默认 `6a3f48b0…` /
  湿面消融 `2fee04a3…`。配方 → `docs/还债总账.md` 的对应条目。
- 门开 / 门关两次冒烟各一次，`errors=0`。
- 变异：纯 CPU 判据那部分照 `skill rgl-test-discipline` 实跑并留"红在哪一行"。
