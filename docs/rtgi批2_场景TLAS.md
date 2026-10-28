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
| 4 | 引擎侧 ray query compute pass：吃 TLAS、输出**命中事实**（不是颜色）到一张调试图 | ✅ **交付**（`c8b50ae`，范围改判为启动期一次性，理由 §1.7.1）：门开 bistro `90000 rays / hits=30849 miss=59151 / distinct=232 / 6.82 ms`；门关零调用（零显存归因、零 SPV 加载，主 agent 亲验）。🔴 **炸出刀 3 一个已提交的潜在缺陷**（TLAS 设备地址不是天然 256 对齐；那个地址在刀 3 里从未被引用过）。落盘方式改判为"内容变了才换文件"（§1.8，5 条变异全抓）；门关删产物被 owner 否掉（§1.8.1）。⚠ 已知缺口：位域赋值无单测、逐像素闭式对拍归刀 4b |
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

### 1.7 刀 4 的开工 brief（2026-10-28 调研后写定；**范围经主 agent 改判，理由在 §1.7.1**）

#### 1.7.1 改判：刀 4 第一版做**启动期一次性探针**，不做每帧 pass

调研把"每帧图外 compute"的接入成本量清了：在册图外工作已有 **4** 条（`kOffGraphWorkCount = 4`
是硬编码 constexpr，构造期核对不符即 throw），刀 4 若做每帧就是**第 5 条**，且必须同时改四处、
漏一处形态各不相同——`offGraphWorkDecls` 挂号（漏 → 运行期报"未申报"）、`offGraphGateActive`
门位规则（漏 → `nullopt` 出声）、`RgSyncEdgeId` + `syncEdgeDesc`（漏 → 编译不过）、
`RgComputeHazardEdge` hazard 表（漏 → 构造期 throw，**该表没有豁免位**）。
另有一条结构性事实：`RgPassKind` **至今没有 compute 档** ⟹ compute 进不了图的 pass 声明面，
barrier 仍必须由模块自己发（图只拿计划和校验，不拿发射权——AGENTS 项目哲学第 3 条）。

⟹ **把这些机制放在"验证 RT 到底打不打得中"之前，是拿最贵的集成风险去换最小的收益。**
启动期一次性形态有现成先例（`env_prefilter`：启动期 compute、调用方传入 CB、随上传 CB 提交），
且与批 1 的 5b 同交付形态。**每帧化留给刀 4b**，届时上面四处一次做齐。

#### 1.7.2 要交付什么

一枚**启动期跑一次**的 ray query 探针：从配置的相机生成逐像素主射线，追本刀之前建好的 TLAS，
把**命中事实**写进 buffer，然后落两张可看的东西：

1. 一张 **PPM**（`instanceIndex` 编码成颜色 + 距离编码成灰度，两个通道分开出图）—— 目检用；
2. 一份**原始命中事实 + 对应的射线**（ray origin/dir 也 dump 出来）—— 刀 4b 的闭式判据要用，
   本刀只负责把它写对、写全。

读回与落盘**照抄 `IzbShadow` 那条**（`recordDumpCopy` → 下一帧 `drainReadback` → `dumpMaskPpm`）：
它是全项目唯一一份"图外 compute 写 → staging → host 读 → 自己 `fopen` 落盘"的完整先例，
**零图改动、零 G-buffer 契约改动、零出厂锚风险**。
⚠ 不要走 `dump_gbuf` 通道（那张表就是 G-buffer 契约，改它要走 shader 契约流程），
也不要走 `/shot?attachment=`（它走 RT 缓存的 image 路，compute 写的 buffer 不是 RT 附件）。

#### 1.7.3 已定死的前提（调研实测，逐条带出处，别再查第二遍）

| 事实 | 结论 | 出处 |
|---|---|---|
| heap 通路能不能绑 AS | ✅ **已实测**，不是"还没验证"。TC4 把 TLAS 以 `eAccelerationStructureKHR` 写进引擎 `VmaDescriptorHeap` 用户槽，并与经典 descriptor set 通路**逐字段对拍**；TC5 是阳性锚点（换槽里的 TLAS ⟹ 读数必须跟着变）；TC6 钉住两条前提 | `tests/test_rt_assembly.cppm` 的 `runTraceViaHeap` / TC4 / TC5 / TC6 |
| AS 描述符走哪个 union 成员 | `ResourceDescriptorInfoEXT.data.pAddressRange`——**union 里没有 AS 专属分支** | 同上，`runTraceViaHeap` 注释 |
| shader 侧要不要为 heap 改语法 | ❌ 不要。同一份 SPV 被经典 set 与 heap 两条通路吃 | `tests/shaders/rt_hit.comp.slang` + 两条 run 路径 |
| slang 编 ray query 要不要加 `-capability` | ❌ 不要。测试侧用的就是引擎那套 `compile_slang` 与同一组参数（`-target spirv -capability spvDescriptorHeapEXT -profile sm_6_6+spirv_1_6 -fvk-use-scalar-layout`）；slang 自己发 `OpCapability RayQueryKHR` | `cmake/RglSlang.cmake`、`tests/CMakeLists.txt` 编 `rt_hit.comp` 那行 |
| 🔴 **R7 闸门** | 新增 `ByteAddressBuffer` / `RWByteAddressBuffer` **声明即 ERROR**，而"命中事实输出 buffer"正是它点名的头号温床。唯一出路 = 契约 struct 住**可 import 的 `.slang`** + schema 登记 + 两侧吃反射生成物（样板 `rgl/shaders/cull_tables.slang`）。⚠ `tests/shaders/` 不在扫描面内，夹具当年用 `StructuredBuffer` 没撞上 ≠ 引擎侧能撞 | `tools/check_shader_deps.py` 的 R7 段 + `tools/checks/byte_address_baseline.json` |
| 🔴 `RtAssembly` 现在**拿不出 TLAS** | 公开面只有 `blasDeviceAddresses()` / `tlasWorldMatrices()`；TLAS 是 `Impl::tlas`（私有 `std::optional<TlasEntry>`）。且 **TLAS 的设备地址全仓从未查过**（`getAccelerationStructureAddressKHR` 只在 `buildBlas` 里给 BLAS 用过一次）⟹ 本刀要自己加出口 | `rgl/rt_assembly.cppm`、`rgl/rt_assembly_impl.cppm` |
| 🔴 barrier 的 dst 阶段 | **必须 `COMPUTE_SHADER`，不能写 `RAY_TRACING_SHADER`**（`VUID-VkMemoryBarrier2-dstStageMask-07946` 要 `rayTracingPipeline` 特性，本路线只开 ray query）。注释原话："这条会咬每一个照抄 pipeline 版示例的人" | `docs/rtgi批1_加速结构装配.md` §2b、`rgl/rt_assembly.cppm` 头 |
| 🔴 ray flags 的权威值 | `VkRayFlagsKHR` **在本环境的 Vulkan 头里根本不声明**（vcpkg 357 / 系统 363 都零命中）。权威值只能从 slang 侧实测：`NONE=0 / FORCE_OPAQUE=1 / CULL_FRONT=0x20 / CULL_BACK=0x10`。**写错成 `0x1` 的症状是剔除完全没发生、不报错不出声** | `docs/rtgi批1_加速结构装配.md` §2b |
| hazard 判据对 AS 是否盲 | 🟢 不盲。`reflection_tool compute-access` 认 `RaytracingAccelerationStructure`，实测产物 `{"param":"g_tlas","access":"read"}` | `docs/rtgi批1_加速结构装配.md` §4 |
| 射线生成的现成件 | **不是 SSR**（SSR 是"世界→屏幕"做 DDA，方向相反）。可抄的是 `readSkyInvViewProj()`（scene data @64，抖动后、与深度缓冲同口径）+ `skyClipToWorld()`，以及 `shadow.slang` 里那三行提 forward 的式子（`camRight=invVP.c0.xyz`、`camUp=invVP.c1.xyz`、`forward=cross(camUp,camRight)`）——**它有独立判据**（`tests/test_shadow_forward.cppm`，500 随机姿态 + 两种错误形态各验红）。⚠ 同处注释记着实测坑：曾用 `invVP.c2.xyz` 取反当 forward，`w=7.76≠0`，与真 forward 点积 −0.43，症状是"远处整片没影子且影边随相机前移" | `rgl/shaders/scene.slang`、`sky.slang`、`shadow.slang` |
| 🔴 渲染原点**没有任何 GPU 侧副本** | `RenderOrigin` 是纯 CPU 的 entt context；`rgl/shaders/` 全目录 grep `origin` 只命中**一行注释**，而那行注释说的恰恰是"为什么不能把原点加回去"。scene data 头区 @112..127 那 16B 是对齐填充（写侧不写、读侧不读），要塞要同时改 `scene.slang` + schema + `static_assert` 并 `just reflect` | `rgl/scene_context.cppm` 的 `RenderOrigin`、`rgl/shaders/scene.slang`、`rgl/scene_data.cppm` 头区 |
| 但**本刀绕开了这个加法** | 探针是启动期一次性、且**射线由我们自己生成**——直接按**绝对空间**造射线（相机位置本来就在绝对空间），不做"相对→绝对"那次加法。⟹ §1.6 那条硬约束在刀 4b（吃光栅那套 `eyePos`）才真正咬人，本刀只需在注释里点名它 | 本文 §1.6 |
| ⚠ 引擎 heap 统一步长公式**不含 AS** | 公式是 `max(bufferDescriptorSize, imageDescriptorSize)`。本机 32B ≥ AS 16B 装得下；换一台"AS 比 image 还宽"的机器 TC6 会红，那时 `createDescriptorHeap` 要把 AS 宽度也算进 max | `rgl/vkresources_impl.cppm` 的步长计算 + TC6 |

#### 1.7.4 判据（本刀的成败在这）

**必须有（本刀交付）**：

1. 🔴 **非平凡性**：命中既不能全中也不能全空（批 1 TC4 自证激励的同一条口径）。
   全空 = 射线根本没打出去或 TLAS 是空的，而画面可以"看着像一片背景"。
   ⚠ 实测口径补一句（2026-10-28 刀 4）：**proc_scene 上门开跑是 hits=90000/90000（全中）**，
   这不是缺陷而是几何必然——相机俯角 27° > 竖向半视场 22.5° ⟹ 四角射线 `dirY ∈ [−0.633, −0.071]`
   全部朝下，而场景是"地坪 + 两面墙"围起来的（四角手算的 y=0 交点里有两个在地坪 24m 之外，
   那两条射线先打在墙上）。"全中"这条要读成**出厂档（bistro）才成立**：那里 hits=30849 / miss=59151
   / distinct=232，两个方向都非平凡。proc_scene 上的非平凡性由判据 3 的逐像素闭式对拍承担。
2. 🔴 **四枚预设都被认出来**：dump 出的 `instanceIndex` 集合必须**恰好等于**场景里那 9 个
   `objectSlot`（决定 A 让 `instanceIndex == objectSlot`，这条因此是**免费的强判据**），
   且**地面占的像素数必须远多于其它**（它是 24m 见方的地坪）。
   反过来若 `instanceIndex` 集合里出现越界值、或只有 1~2 个值，就是排布/地址接错了。
3. 🔴 **距离与"该像素画的是哪个面"自洽**：对**中心像素**（画面正中，落在地面上）
   断言命中距离与"相机到 y=0 平面的距离"一致——**期望值从相机配置与地面平面闭式手算**，
   不取引擎输出。地面顶面 y=0 是 `qa/configs/proc_scene/scene.lua` 里 scale=24 / 中心 y=−12 的
   闭式结果（不是抄来的数）。
   ⚠ **本条"（画面正中，落在地面上）"这个前提实测不成立**（2026-10-28 刀 4 交付时量出来的，
   刀 4b 别再照它写判据）：中心像素先撞上**中间那枚球 B**（球心 (−0.5, 0.5, −0.7)、r=0.5）——
   GPU 读数 `center idx=7 t=5.3005m`，而同一条射线到 y=0 的闭式距离是 6.5122m（球面闭式最近根
   = 5.3002，Δ=0.33mm = 球是网格化网格、不是解析球）。⟹ 中心像素的"距离自洽"只对**第一层表面**
   成立，对地面不成立。承重形态换成**逐像素**且已实跑：所有命中地面（`instanceIndex == 0`）的
   46495 个像素，`max|GPU t − (−eyeY/dirY)| = 3.6e-06 m`、`max|命中点 y| = 1.8e-06 m`
   （判据 = Python 重读落盘的 `rtgi_probe_{rays,hits}.bin` 独立复算，**不读引擎输出**）。
4. **目检**：PPM 读图——四个预设的颜色块边界对不对、球是不是圆的、墙是不是两条直带、
   距离灰度是不是"近深远浅"（或反之，但要单调）。
> 🔴 **目检在本线的定位：只配当"粗结构没崩"的核对，不当判据。** 本仓一天内两次实测误读：
> ① 程序化盒子被读成"缺顶面的开口壳"（真因是同色融地，见 §1.1 那段）；② 本刀的 instanceIndex 命中图
> 被读成"有一圈黑边 = 与 `miss=0` 矛盾"，而 **PPM 里纯黑像素数为 0**（首列黑的行数 0/225），
> 那圈边是显示环节弄的，不在文件里——一条读 `hits.bin` 的命令即可结掉。
> 两次都是"理由听起来很像样"的误读，且都在**几秒内**发生。
> ⟹ 图能给出的最强结论只有"九个实例都在、大致成形状、边界连续"这一级；
> **任何要判对错的量，走 `.bin` + 闭式**（本刀的 `planeMatch` / 中心距离 / 直方图都是这么设计的，
> 刀 4b 的逐像素闭式对拍同理）。反过来，bistro 那种 232 色的图连"粗结构"这一级都给不出，不必看。
5. 纯 CPU 判据：编码/解码（instanceIndex→颜色、distance→灰度）与射线生成里**任何抽成纯函数的部分**，
   期望值闭式手算 + 变异实跑。

**明确不在本刀（→ 刀 4b）**：逐像素闭式对拍（独立 CPU 追交器）。
卡点是一条**结构性**问题，不是工作量：`qa/configs/proc_scene` 的**实体 position/scale/rotation
只存在于 lua 里，没有任何常量或测试钉它**（半轴/半径在 `procedural_presets.cppm` 有 constexpr，
位置没有）。而 imgqa 的闭式解有一条硬约束：**不得 import 引擎**（`tools/imgqa/CMakeLists.txt` 里明写
"别把链 rlbase 这件事推广到闭式解"）⟹ 不能靠 import 预设常量来"不抄位置"。
刀 4b 要先裁"场景版面数据的单一来源"：走 `tools/qa_scenes.py` 那条（Python 拥有几何 → 生成
GLB + JSON manifest，闭式解吃 manifest，本仓唯一已跑通的"工具与引擎不抄常数"通道），
还是把判据降级成纯差分。**这个裁决由主 agent 做，不要工人自己定。**

🟢 **裁决已下（2026-10-28，owner 拍板）：走"测试自己吃引擎那两个来源"这条路。**
判据落在 `tests/`，而**测试二进制本来就链全部四层库**（`tests/CMakeLists.txt` 的决策：
「import rlvk」是编译期依赖，「需要 VkDevice」才是运行期依赖），所以它可以**同时**：
① `import procedural_presets` 取尺寸常量；② 解析 `qa/configs/proc_scene/scene.lua` 取摆位。
**两个来源都是引擎自己吃的那两份** ⟹ 不存在第二份真相，也不需要新增生成器。

⚠ 那条"闭式解不得 import 引擎"的约束**只约束 imgqa 的 `analytic.cpp`**（它的价值恰恰是
"独立第二实现"，import 引擎就退化成引擎自己的副本）。**测试不是闭式解**——测试判的是
"引擎算出来的东西对不对"，它当然可以读引擎的数据源，只要**期望值不是从引擎的输出抄的**。
这条区分要写进刀 4b 的判据文件头，否则后来者会拿 imgqa 那条约束来否掉这个做法。

⚠ 顺带纠正一个**我自己在调研任务书里写错的数**：我写"两面墙在 x=0 / z=0 平面"，实际是
**墙 A 在 z=−5、墙 B 在 x=−4**（`scene.lua` 的 entity position），且半厚 0.05 ⟹ **内表面在
z=−4.95 / x=−3.95**。照我那句写闭式判据会当场红。

#### 1.7.5 明确不做

- 不接 GI、不去噪、不做缓存、不写 `shadeHit` 的材质分支（`shadeHit` 的**签名规矩**要遵守：
  探针输出的就是"命中事实"，不许把派发上下文写进共享函数——但本刀没有共享函数，只有探针）。
- 不做每帧、不进渲染图、不加 `RgPassKind` compute 档、不动 `kOffGraphWorkCount`。
- 不动 `kSceneMatrixCapacity`、不碰仓库 `configs/`（出厂锚会动）。

### 1.8 探针的落盘副作用：改成"内容变了才换文件"（2026-10-28 owner 拍板，**不加开关**）

**问题**：探针门开即往 CWD 写 4 个固定名字的文件（两张 PPM + 射线/命中两份 `.bin`），
每次启动都写，而重复启动时内容逐字节相同。

**owner 否掉了"另开一个调试键"这个方案**，理由值得记下来：
> 一个连设计者都答不上来"默认该开还是该关"的键，就是未来的错案——
> 你会拿着一张不知道是新是旧的图去下结论。

⟹ 这条通用形态以后还会反复遇到：**当一个副作用的"要不要发生"取决于人记不记得开，
就不要用开关，改成让它自己判断**。（本仓已有的同类先例：configs 副本走
`copy_if_different`，只源更新才覆盖 ⟹ 改副本调试不会被静默复原。）

**做法：跑，但只在内容变了才落盘。** 先写临时文件，与已有的逐字节比，相同就不换。

🔴 **为什么不用"哈希输入、输入没变就跳过"**：那个哈希必须列全所有能改变输出的东西——
场景、相机、分辨率、预设、**以及探针 shader 自己的二进制**。漏一项的后果是
**给出一张看起来很新的过期命中图**，而"过期但看着像当前"是本项目最贵的那类错法
（`rtgi_plan.md` 立项哲学点名的"看起来已完工的半吊子"）。
**比输出就不用列清单**：比较对象本身就是全部输入的函数，没有能漏的东西。
代价是探针照跑，但它本来就便宜（9 万条射线、几毫秒），省的是磁盘动作不是计算。

⚠ 两条实现约束：
1. **比较与替换要防半写**：写临时文件 → 比 → `rename` 替换（同目录内 rename 是原子的）。
   直接 `fopen(wb)` 截断后再写，中途失败会留下半张图，而半张图能被读成"命中变少了"。
2. **首次没有旧文件时必须写**（别把"没有可比对象"读成"相同"）。判据：删掉产物 → 跑 → 文件出现且非空；同配置再跑 → **mtime 不变**（这条是唯一能机器验证"确实没重写"的读数，光比内容比不出来——内容本来就相同）。

🟢 **本节的交付实测**（2026-10-28，本机）：首次跑 `写入 4 / 跳过 0`；同配置再跑
`写入 0 / 跳过 4` 且**四个文件 mtime 逐位不动**；换机位再跑 `写入 4 / 跳过 0`。
判据 = `tests/test_rtgi_probe.cppm` 的 `writeIfChanged` 用例（32 断言），
**5 条变异全部被抓到**（W1 从不写盘 / W2 从不跳过 / W3 只比长度 / W4 把"存在但为空"读成"不存在"
/ W5 跳过时不清临时文件），每条还原后基线复绿。
⚠ 写的时候踩到一次**判据自身的脆性**：原本用"`mtime` 变了"证"确实重刷了"，那依赖时钟粒度会偶发
假红 ⟹ 改成用**内容**证；而"`mtime` 没变"那条不脆，且是"确实没碰磁盘"的唯一读数，保留。

### 1.8.1 不做的事：门关时删产物（owner 当场否掉，理由记下来防复发）

改完上面这条后我提出一个"新风险"：门开着跑过一次、之后关着门跑，四个文件会留在原地，
"有人可能拿过期图当现在的"，并建议门关时删掉。**owner 一句话否掉**：
> 关了 RT 为什么还要去读探针文件？根本不应该读。

⟹ 成立。那个"风险"是我为了给删除方案找理由**编出来的行为**，不是会发生的行为。
而且**删除本身是新风险**：有人就想拿上次开门的产物去对比，一次无关的关门运行会把它删掉。

🔴 **唯一真实的同类场景，修法也不在启动路径上**：将来刀 4b 让 imgqa 读 `rtgi_probe_hits.bin` 时，
**读的一方必须是"自己把引擎开着 RT 起跑"的那一方**——谁起引擎谁负责门的状态。
⚠ 删除对那个场景**反而是错的**：工具读到"文件不存在"很可能当成"零命中"，比读到过期更糟。
⟹ 约束落在**消费方**，写进刀 4b 的前置，不动本刀代码。

### 1.9 刀 4b-0 的开工 brief：预设参数进数据档（**债-165 的触发条件到了**）

#### 1.9.1 为什么现在做（不是顺手，是被顶出来的）

刀 4b-1 要做**逐像素闭式对拍**：独立第二实现算出"这条射线该打中哪个实例、多远"，与探针落盘的
`rtgi_probe_hits.bin` 对拍。它需要知道程序化场景的几何——**半轴 / 半径 / 面数 / 摆位**。现状是：

| 需要的量 | 现在住在哪 | 闭式侧能不能拿 |
|---|---|---|
| 实体摆位 `position/scale/rotation` | `qa/configs/proc_scene/scene.lua` | ✅ 解析 lua（数据，不是引擎代码） |
| 预设半轴 / 半径 / 面数 | 🔴 `rgl/procedural_presets.cppm` 的 **C++ constexpr** | ❌ 拿不到 |

拿不到的原因是一条**有真理由的**约束：`tools/imgqa/CMakeLists.txt` 里明写
「闭式解 `analytic.cpp` 仍**不得** import 引擎——那条边界有真理由，别照本行推广」。
闭式解的价值就是"独立第二实现"，import 引擎 ⟹ 退化成引擎自己的那份副本。

**本仓现有的绕法是手抄 + 绊线**（`tools/imgqa/aa_coverage.h`：「与 `rgl/aa_target.cppm`
namespace aaTarget 逐字同值；绊线见文件头」）。**本刀不走这条路**，理由：
AGENTS 项目哲学第 1 条——「单一来源不承重，**访问路径必须消费那个来源**才承重」。
绊线能拦"抄错了"，拦不住"改一处没改另一处后绊线本身也跟着改错"，而且它天然长成
一份写得很好的副本。⟹ 让**两侧都消费同一份数据**。

顺带：这正是 owner 提过的"可能需要另外加一档专门的程序化配置"，当时没有消费者，现在有了。
债-165 的触发条件（"GI 需要调反照率 / 曝光余量时"）由本刀提前顶到。

#### 1.9.2 要做什么（设计决定已拍死，照做）

**一份数据档承载四枚预设的参数，引擎与工具两侧都读它。**

1. **位置 = 源码树里的数据档，不是运行期配置。** 建议新增一个 lua 档放在 rgl 下的 data 子目录里
   （目录要新建；档路径经编译期定义传给引擎，先例 = `RGL_GATE_LINT_GOLDEN_DIR` / `RGL_SHADER_SRC_DIR` 这类
   `-D` 定义）。🔴 **为什么不进 `configs/`**：进配置系统就会被 `--config-base` 复制走，
   于是"每份验证配置各带一份内置资产几何"——那是**按目录复制的第二个真相源**，
   而内置资产的几何是**源码事实**，不该被运行期配置静默改。
   ⚠ 若你判断该进 `configs/`，**必须在本文写明理由**并处理上面那条复制语义问题。
2. **档里放什么**：每枚预设的 `{ 类型名, 去重键, 几何参数, 外观 }`。
   几何参数 = 盒半轴 / 墙三个半轴 / 球半径与 stacks·slices；外观 = baseColor / metallic / roughness。
   🔴 **类型名与去重键也进档**，但 C++ 侧保留 `proceduralPresetOf` 那张**唯一查表**作为消费者——
   不许出现"档里一份名单、代码里一份名单"。
3. **装载时机与失败口径**：预设首次合成之前装载一次（进程内 static）。
   文件缺失 / 解析失败 / 少一枚预设 / 数值非法（半轴 ≤ 0、metallic 越界…）⟹
   **启动期抛可归因错误**，不许回落默认值（先例：资产 sidecar 对账失败是 `throw`，
   理由见 `main_assets.cppm` 的 `loadAndMergeProfile` 注释——"登记错了炸在登记处，
   比带着错值渲染完再查便宜"）。
4. 🔴 **债-165 点名的那半步，缺这一步等于把判据删了**：
   `tests/test_procedural_presets.cppm` 现在读的是 **C++ 常量**（「四枚颜色两两不同（色度距离）」、
   「地面明显暗于其余三枚」、「墙是薄板」）。值一旦来自档，这些测试**必须改成对
   实际加载进来的值跑同一条检查**——否则改档把地面调回纯白，测试照样绿。
   同时**新增**一条启动期校验（与测试同一判据、跑在真实加载值上），让"配置被人改坏"出声。
   ⚠ 拓扑类判据（盒/墙恒 12 三角形、球 2976）**不用改**——那是生成器的结构性质，与参数值无关。
5. **工具侧**：本刀**不写**闭式追交器（那是 4b-1）。只要求数据档**可被独立解析**——
   给一条读数证明之（例如一个 stdlib-only 的 python 片段解析它并打印四枚预设的参数，
   与引擎日志里的加载行逐字对照）。🔴 不许为了"顺手"在本刀顺手实现闭式对拍。

#### 1.9.3 明确不做

- 不做逐像素闭式对拍（4b-1）；不做每帧化（4b-2）；不动 `configs/`（出厂锚会动）。
- 不碰 shader / schema（本刀零 shader 改动，因此**不需要** `just reflect`）。
- 不引入 vec3 scale（`SceneEntityDesc::scale` 保持单个 float，理由见 `scene_config.cppm` 注释：
  非均匀缩放会连带弄坏 world 法向的 mat3）。
- 不把**几何**做成运行期可调（见 1.9.2 第 1 条）；外观随档一起变成"改档即生效"，
  但**仍然不是运行期配置**——这一条要写进档的注释，防止后来者以为能 `--set`。

#### 1.9.4 判据与验收

- 判据 = 上面第 4 条（加载值跑同一条检查）+ 第 3 条（非法输入必须炸，正反两半都要）+
  第 5 条（工具可独立解析的读数）。
- 变异照例实跑，**必须包含**：① 把地面外观改成与盒同色（"两两不同"该红，且**启动校验**也该响）；
  ② 把墙的某个半轴写成与另两个相等（"薄板"该红）；③ 删掉档里一枚预设（启动该炸）；
  ④ 把档路径改错（启动该炸，而不是静默用默认值）。
  ⚠ 三条老坑：变异保留变量使用；工装进场/还原都要**先重建**；红了要读**哪一行**。
- 其余验收沿用本文 §2（gates 四步 + 三枚截图锚各两次 + 门开/门关冒烟 + `just test-gpu`）。
  🔴 本刀**动了启动路径**（预设合成前多一次装载），所以三枚锚一条都不能省。

#### 1.9.5 可行性已核（主 agent 2026-10-28，别重查）

- **分层成立**：`lua_read.cppm`（`rgl/CMakeLists.txt` 第 268 行）与 `procedural_presets.cppm`
  （第 250 行）**同在 `RGL_BASE_MODULE_SOURCES`（242..320）** ⟹ 预设模块 import `lua_read`
  是同层依赖，不违反"依赖只向下"，configure 期归属闸门不会红。
- **编译期路径有现成挂点**：`target_compile_definitions(rlbase PUBLIC ${RGL_GLM_DEFINES})`
  （第 561 行）旁边加一条即可。⚠ 别照 `RGL_GATE_LINT_GOLDEN_DIR` 抄——那条只定义在
  `rgl_tests` 上（`tests/CMakeLists.txt:352`），**引擎侧没有**；引擎侧的先例是
  `RGL_ENGINE_SHADER_DIR` / `RGL_SHADER_SRC_DIR` 那一族。
- **`rtgi_probe` / `rt_assembly` 在 rlgfx（322..365）**，本刀不动它们。

## 2. 验收口径（每刀都跑，不许省）

- `just gates` 四步全绿（读法：`>日志 2>&1; echo RC=$?`，**别用管道判绿**）。
  ⚠ 债-162：`just test` 构建步会偶发 clang 前端崩溃（`exit 139`/`135`），**那是工具崩了不是判据红**，
  重跑一次再判定。
- **三枚截图锚各连跑两次**（单次不算数）：门关三脚 `7ab9c6b6…` / 出厂默认 `6a3f48b0…` /
  湿面消融 `2fee04a3…`。配方 → `docs/还债总账.md` 的对应条目。
- 门开 / 门关两次冒烟各一次，`errors=0`。
- 变异：纯 CPU 判据那部分照 `skill rgl-test-discipline` 实跑并留"红在哪一行"。
