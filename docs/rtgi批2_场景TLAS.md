# RTGI 批 2 —— 场景 TLAS 装配（把批 1 的 BLAS 变成"射线打得到的世界"）

> **状态**：现行（2026-10-28 立，批 1 收满之后）。批 1 = `docs/rtgi批1_加速结构装配.md`。
> 立项与裁决依据 = `docs/rtgi_plan.md` §8（拍板 ⑤ 已裁 ray_query 为三形式统一原语；实际执行
> 1→2→3，原「1→3→2」已被 2026-11-05 的排期取代）与 §8.1（拍板 ⑥ 动态物体必须参与）。
> 实时链现状 → `docs/rtgi_realtime_plan.md`。资产侧前置 → `docs/rtgi资产调研.md`。

## 0. 本批在阶梯里的位置

批 1 交付的是**孤立的 BLAS**：1591 枚、471 MiB、启动 315 ms，但**没有任何射线能打它们**——
ray query 只能对 **TLAS** 发射（`traceRayEXT` 的入参是 TLAS 句柄），BLAS 只作为 TLAS 实例数组里的
`accelerationStructureReference` 被引用。所以本批第一刀不是"接 GI"，是**把批 1 那堆句柄接成一个
可追的世界**。

排期（每格独立可交付、独立有判据）：

| 刀 | 交付 | 状态 |
|---|---|---|
| 3 | **TLAS 装配**：实例数组（世界变换 + 指向 BLAS）+ 三条设备上限首次读数 + 显存/耗时账 | ✅ **交付**（`bef4531`，读数 §1.5）：1591 实例 / backing 360832 B / 实例数组 101824 B；决定 A 由「实例数 = `instancing:` 的 M」这条读数确认；三条设备上限首次落盘。⚠ 决定 B 的前提被实测推翻并改判为「只对残差出声」（§1.1），另立债-164（**2026-11-02 结案**：TLAS 与光追消费者统一进 RT 原点空间 → §1.6）|
| 4 | 引擎侧 ray query compute pass：吃 TLAS、输出**命中事实**（不是颜色）到一张调试图 | ✅ **交付**（`c8b50ae`，范围改判为启动期一次性，理由 §1.7.1）：门开 bistro `90000 rays / hits=30849 miss=59151 / distinct=232 / 6.82 ms`；门关零调用（零显存归因、零 SPV 加载，主 agent 亲验）。🔴 **炸出刀 3 一个已提交的潜在缺陷**（TLAS 设备地址不是天然 256 对齐；那个地址在刀 3 里从未被引用过）。落盘方式改判为"内容变了才换文件"（§1.8，5 条变异全抓）；门关删产物被 owner 否掉（§1.8.1）。⚠ 已知缺口：位域赋值无单测、逐像素闭式对拍归刀 4b |
| 4b-0 | 预设参数从 C++ constexpr 搬进**数据档**，引擎与工具两侧都消费它（§1.9） | ✅ **交付**（2026-10-28，读数 §1.9.6）：`rgl/data/procedural_presets.lua` + 三个新模块（types / data / presets）；判据从"常量是对的"改成"实际加载进来的值是对的"，并新增一条**启动期**可用性校验（同一判据跑真实加载值，违反即抛）。三枚截图锚逐位不变、brief 点名的四条变异全抓（含"只有启动响、测试不响"那条命门的反例修正，见 §1.9.6）。🔴 **第二轮返工**（owner 审后）：寻址从"烘源码树绝对路径"改成本仓惯例的 **CWD 相对 + `rgl_copy_files`**，装载改**惰性**（`proc_` 前缀）⟹ 出厂场景对这份档**零依赖**；三条新判据 + 四条变异读数在 §1.9.6 末。🔴 **同一天再拆一刀**：`procedural_preset_data_impl.cppm` 实测 475 代码行 / 上限 500，按"贴着上限主动拆到有余量"把**解析与校验**分给新模块 `procedural_preset_parse`（缝 = 输入形态：路径 vs 查表请求），拆后 92 + 404，非注释行多重集差 0 行被删改，全部读数复跑见 §1.9.6 |
| 4b-1 | 逐像素闭式对拍仪器 `rtgi-hits`（§1.10） | ✅ **交付**（`c318995`，读数 §1.10.7）：盒/墙/地面最大偏差 **3.6e-06 m**（比值 0.02~0.04，只有 float32 舍入）；球最大比值 **0.9785**（界由网格参数逐像素推导，**零手调数**）。🔴 **命门变异主 agent 亲放**：球界改成固定大数 ⟹ **正半该红不红（PASS）**、反半与 selftest 界锚双双 FAIL ⟹ 这是本批三次"判据必须成对"里唯一一次给出"只写正半等于零"的实证。⚠ 决定 C 的 `1.071 mm` 是 brief 低估（弦矢高 vs 面内最远点，真值 1.672 mm），已就地订正。bistro **只跑弱判据**（闭式侧无 glb 模型），边界写进 `-h` 防误读。改动面仅 `Justfile` + `tools/imgqa`，引擎 no-op |
| 4b-2 | 探针**每帧化** + 四处图外机制一次做齐（`kOffGraphWorkCount` 4→5、门位规则、同步边、hazard 表） | 🟡 **最小 refit 已落地（2026-11-05，门 `rtgi.dynamic_tlas` 默认关）**：同一 TLAS 句柄逐帧重发实例数组 + `eBuild`，实例/scratch 按 `kFramesInFlight` 分槽，`offgraph_sync` 加 4 atom/3 边/1 门，`kOffGraphWorkCount` 4→5；判据 = spin 开门关 WARN 6.474e-3 → 门开 1.192e-7 且 WARN 消失。**未做**：拍板 ⑥ 的 RT 原点随相机走、探针/GT 的每帧化（仍启动期一次性）、per-entity 动画激励。⚠ 开工前先读 §1.7.1；**债-164 已结案**（空间统一 → §1.6）。*每帧 refit**（TLAS 原点随相机变 + 重写实例数组，形态写在 `RtAssembly::rtOrigin()` 注释里）。🔴 **2026-10-28 性质改判**：本刀 = **往图外平行层加第 5 个客户**（挂号 / 门位规则 / 同步边 / hazard 表 四处一次做齐，漏一处失效形态各不同），是**加深债-16 ②「两套执行世界观」**，不是中性接线；而「compute 不进渲染图」已裁为伪结论（→ `docs/compute_调研.md` §2）⟹ 本刀正是那条债新触发条件点名的时刻，**开工前先裁要不要顺势纳图** |
| 5 | 形式 1（载入预烘）：世界空间 irradiance 缓存 + 闭式对拍（双平面场有解析解） | ✅ **交付**（2026-10-28，读数 §1.11.7）：SH9 探针网格 256 枚 + 启动期一次性烘焙 + 落盘 5 件 + 闭式对拍 14 条全 PASS。✅ **消费者已接**（2026-11-01 `bb4862e`，GT 刀 6-G）：9 枚 3D 贴图装进 `Resources` 采样槽 → `light.frag` 的 GI 项；`ao.in_lighting` 同时把 SSAO 改成只乘 IBL 漫反射。门关 = 三枚截图锚逐位不变；口径/读数/复现命令 → `docs/rtgi_gt_参考路径追踪.md` §3.3/§4。仍**不是**逐帧图外客户（启动期一次性）。🔴 本刀两次「判据有效性」实证：① 我给的逐格界公式漏了 `4π` 归一化（子 agent 纠正，照字面实现后比值掉到 1e-3 = 形同不判）；② 变异 ④ 证明 `ref-l2` 的上限会被参考自身误差放大 ⟹ `ref-self` 不是冗余 |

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
- 两份的空间**不同**（2026-10-28 原文；**债-164 已改**：TLAS 现在也住减过 RT 原点的相对空间，
  现行事实 → §1.6；下面这段作为当时"TLAS 绝对 / 光栅相对"的取证记录保留）：TLAS 住**绝对空间**，
  光栅住**减过渲染原点的相对空间**（`coordinate.rebase`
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
  - ⚠ **这条检查现在真正判的是「spin / 动态物体 / 资产变换算错」，不再判原点平移**——两个原点各由
    自己的消费者声明（TLAS = `rtOrigin`，光栅 = `RenderOrigin`），对账显式补上它们之差（现行形态 →
    §1.6）。它同时是拍板 ⑥ 开工时的读数：残差非零的那部分 = refit 要还的债。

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
- ~~不做每帧 refit / rebuild~~ **2026-11-05 更新**：最小 refit 已落地（门 `rtgi.dynamic_tlas` 默认关，同一句柄、固定 RT 原点）；拍板 ⑥ 的完整形态（rtOrigin 随相机走 + 探针/GT 每帧化）仍未做。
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

### 1.6 🔴 空间统一（2026-11-02 改判，债-164 结案）：TLAS 与光追消费者都在 **RT 原点空间**

**现行事实**：`buildTlas(instances, origin)` 的 `origin` = **构建时刻的相机位置**
（`Camera::position`，绝对层 double），记进 `RtAssembly::rtOrigin()`；实例矩阵在
`placeTlasInstances` 里经 `coordinate_rebase::toRelative(tf.absolute, rtOrigin)` 搬进这个空间
（double 域减、最后一步收窄成 float32）。所有光追消费者（`runRtgiProbe` / `runRtgiGridBake` /
GT sky / bounce / GT 主射线）的 eye/target/AABB **减同一个原点**，因此射线与几何同空间。

**为什么锚在相机**：光追的射线都从相机出发，把原点搬到相机让射线起点与场景都保持小量级。
光栅侧的 `RenderOrigin::position` 是**另一个消费者**的原点（snap 到级联纹素粒度的相机位置），
两者差一个纯平移（量级 ≤ 半个最粗纹素）。

**⟹ 两条空间之间不允许"加回原点"的补丁**：射线不再住绝对空间，旧硬约束
（`rayOrigin_relative + origin` 再去追）**作废**；新增光追消费者必须从 `RtAssembly::rtOrigin()`
取原点并用 `toRelative` 换算。漏一处 = 射线与几何差一个平移，而画面照样"看着像对的"。

**首帧对账（决定 B 第三版）**：`RtgiTlasSnapshot` 存的是 RT 原点空间矩阵 + 该空间原点
（`origin` 字段）。对账把 `RenderOrigin::position − snapshot.origin`（double 域）作为
`reconcileTlasTransforms` 的 `origin` 参数——补上两份空间那一个纯平移后，只对残差出声。
🔴 **不能传零原点**：两个原点不相等（snap 偏移），传零 = 假设它们重合 ⟹ 残差 = snap 偏移
（出厂实测 **3.125e-03** ≫ 阈值 1e-6），回到"每次启动必响"。对齐后实测残差 **1.192e-07**、
`warnings=0`（读数 → `docs/还债实测数据.md` §3.8）。

**交付锚（实测）**：出厂默认图与上一代门开锚只差 **74 像素 / 0.0080 % / 最大 1 LSB / 均值亮度
差 0.000018**（bbox `x[638,848] y[585,719]`），全部来自 TLAS 实例矩阵与烘焙射线的 float32 末位；
RT 关锚与门关三脚 / 湿面消融两锚**逐位不变**。

⚠ **旧风险已被本结案消掉**：`VkTransformMatrixKHR` 仍是 float32、规范没有 double 形态，但实例
矩阵现在存的是"绝对 − 相机"的小量级（远工作点上也是米级），不再把绝对大坐标塞进 float32。
每帧 refit 已落最小一格（2026-11-05，门 `rtgi.dynamic_tlas`；固定 RT 原点）——当前实时链是每帧消费者；完整拍板 ⑥（rtOrigin 随相机走）仍未做，refit 的
正确形态写在 `RtAssembly::rtOrigin()` 的注释里（同一次快照写原点 + 实例矩阵，别各取一份）。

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
| 但**本刀绕开了这个加法** | 探针是启动期一次性、且**射线由我们自己生成**——当时（2026-10-28）直接按**绝对空间**造射线，不做"相对→绝对"那次加法。🔴 **债-164 起已改**：TLAS 与射线一起搬进 RT 原点空间（射线减 `rtOrigin`），"加回原点"这条路不再存在 → §1.6 | 本文 §1.6 |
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

#### 1.9.6 刀 4b-0 交付实测（2026-10-28，本机 strixhalo-gentoo / RADV STRIX_HALO）

**交付物**

| 文件 | 是什么 |
|---|---|
| `rgl/data/procedural_presets.lua` | **参数本体**（四枚预设的 type / key / role / 几何 / 外观）。源码树里的数据档，**不进 `configs/`**；构建期由 `rgl_copy_files` 拷到 `build/rgl/data/`（第二轮返工，见下） |
| `rgl/procedural_preset_types.cppm`(+`_impl`) | 内存形态 + **判据本体**（阈值 / 值域判据 / 可用性判据）。零解析依赖 ⟹ 谓词自身能不碰磁盘被单测 |
| `rgl/procedural_preset_parse.cppm`(+`_impl`) | **解析与校验**（一个路径 → 一张校验过的表：沙箱执行 / 段读取 / 逐条解析 / 几何继承 / 结构判据 / 值域判据）。终态二次拆，见下 |
| `rgl/procedural_preset_data.cppm`(+`_impl`) | **装载生命周期**（按哪条路径装载 / `proc_` 惰性 / 进程内一份 `procPresets()` / 失败即抛 / 装载日志） |
| `rgl/procedural_presets.cppm` | 只剩「加载参数 → 网格 → 模型 → 外观」；**本文件里一个参数都不写死** |
| `tools/proc_preset_data.py` | 工具侧**独立解析**的读数（stdlib-only，无第三方依赖） |
| `tests/test_procedural_preset_data.cppm` | 新增：装载器 + 三条谓词的正反两半（非法输入必须炸 / 合法档装得上） |
| `tests/test_procedural_presets.cppm` | 三条判据改吃加载值；`test_scene_config.cppm` 的白名单绊线改**遍历加载表** |
| `cmake/RglRuntimeAssets.cmake` | 新增 `copy_proc_preset_data`：数据档按本仓运行期资源惯例进 `build/rgl/data/` |

**寻址（第二轮返工后的最终形态）**：数据档走本仓**运行期资源惯例**——
`cmake/RglRuntimeAssets.cmake` 里 `rgl_copy_files(... data ...)` 拷进 `build/rgl/data/`，
引擎按 **CWD 相对路径** `data/procedural_presets.lua` 读（常量 `kProcPresetDataRelativePath`
是唯一出处；它与 CMake 的 DEST_SUB 是同一条路径的两处拼写，绊线 = 测试里那条
「相对路径常量与构建期拷贝同一条路径」）。`RGL_PROCEDURAL_PRESET_DATA` 这个宏
**只定义在 `tests/CMakeLists.txt` 上，引擎侧没有**（形态照 `RGL_GATE_LINT_GOLDEN_DIR`）。
第一版把源码树**绝对路径**烘进 `rlbase PUBLIC` 是错的，见下面「第二轮返工」。

**判据从"常量是对的"改成"加载值是对的"（逐条）**

| 判据 | 改前读什么 | 改后读什么 |
|---|---|---|
| 四枚颜色两两不同（逐位 + 色度距离 ≥ 0.10） | `inline constexpr glm::vec4 k*BaseColor` | `loadProceduralPresetData()` 的 `appearance.baseColor`（用例「预设颜色两两不同」）|
| 地面明显暗于其余每枚（线性比 ≤ 1/2） | 同上那四个常量 | 同上（用例「地面明显暗于其余每枚」）|
| 墙是薄板（三轴互不相等 + 半厚 ×10 < 另两轴 + 宽 > 高 > 厚） | `procPreset::kWallHalf*` | 加载值（用例「墙是薄板」）|
| 产物材质字段 | 只钉"不是钝金属缺省" | **新增**逐位 == 加载值（判"上外观那一步生效"，与"档里的颜色能不能分开"分工不混）|
| 拓扑（盒/墙恒 12、球 2976） | 手算字面值 | **没改**——生成器的结构性质，与参数值无关（brief 明令别动）|
| 启动期校验 | 不存在 | **新增** `checkProceduralPresetsUsable`：装载成功后跑同一组判据，违反即抛 → `main_impl.cppm:808` 的 `错误: …` |

🔴 **本刀最贵的一条教训（M-A1 第一版"红了但红得没道理"）**：那三条颜色判据最初吃的是
`procPresets()`，而它**先抛**（启动校验）⟹ 用例"因异常而红"，本文件那条两两比较**根本没跑到**。
这是 brief 命门的**镜像形态**——不是"只有启动响、测试不响"，而是"测试被启动带着响"，
两种都证明不了判据搬到了加载值上。⟹ 判据改吃 `loadProceduralPresetData()`（装载值、**不跑**
可用性判据），两侧各自独立出声；改完 M-A1 才出现下面那 12 行**断言级**读数。

**变异（brief 点名的四条 + 一条判据自证，全抓；每条还原后基线复绿 rc=0 红行数=0）**

| 变异 | 测试侧（红在**哪条断言**；带行号的原文 = `/tmp/opencode/mut4b0_readings.txt`）| 启动侧（引擎冒烟，proc_scene） |
|---|---|---|
| ① 地面外观 = 盒外观 | 12 行红：「预设颜色两两不同」的 `anyComponentDiffers(盒,地面)` + `chromaDistance(盒,地面) ≥ 0.10` + `procColorsAreSeparable(loaded())` ·「地面明显暗于其余每枚」的三条 `ground × 2 ≤ box/wall/sphere` + `procGroundIsDarkened(loaded())` ·「内置档过启动期判据」的 `why.empty()` · preset_data 的内置档逐位对账 4 条 | `smoke rc=1`：`错误: procedural preset data 可用性判据失败…两两不可辨…地面没有明显暗于其余每枚…` |
| ② 墙 `halfHeight` 写成 = `halfWidth` | 5 行红：「墙是薄板」的 `w != h` + `h < w` + `procWallIsThin(wantRole("wall"))` ·「内置档过启动期判据」· preset_data 的 `halfHeight == 2.5f` | `smoke rc=1`：`错误: … 墙 'proc_wall' 不是薄板…实得 (4, 4, 0.05)` |
| ③ 删掉档里地面一枚 | 14 行红：preset_data 五条"装载必须成功"的 REQUIRE/CHECK 全失败 + 预设文件「清单自洽」的查表 REQUIRE ×9 | `smoke rc=1`：`错误: [ConfigLoadFailed] … 必须**恰好一枚** role = "ground"…实得 0 枚` |
| ④ 把档路径改错（改名数据档）| 15 行红：preset_data 的"文件在场"探针 + 同上五条装载红 + 查表 ×9 | `smoke rc=1`：`错误: … 数据档打不开（缺失 / 路径错 / 无读权限）` ⟹ **不是**静默用默认值 |
| ⑤（自加）可用性判据恒放行 | 7 行红 = preset_data 六条**反半**（同色 / 厚砖 / 地面调亮 / 空表 / 单元素表 ×2）+ 预设文件那条 broken 副本反半；正半"内置档零违例"**不红**（恒假放行下当然通过 ⟹ 正半不红正是"判据不是空壳"的证据）| — |

⚠ **本刀的文档故意不抄行号**：上一批在这里抄了 `test_*.cppm:NNN`，本刀改了文件头注释 ⟹ 那些号
**当场全漂**（实测漂过一次）。断言文本 + 用例名同样能定位"红在哪一条"，而它不随编辑失效。

⚠ ③ 抓它的那条判据**不是**"必须 4 枚"那种枚数绊线：只数枚数既拦不住"删掉盒留 3 枚"（3 枚照样过两两判据），
又会误伤"加第五枚"。改成**按角色要求**（恰好一枚 `ground` / 至少一枚 `wall`）⟹ 少地面少墙当场炸，
多一枚无角色的新预设照常工作（这条正半常驻在 `test_procedural_preset_data` 的"第五枚装得上"里）。

**工具侧独立解析的读数**（`python3 tools/proc_preset_data.py`，与引擎日志逐字节相同）

```
$ python3 tools/proc_preset_data.py | tail -4 | sed 's/^/proc_preset: /' | diff - <(引擎日志的 4 行)
（无输出 = 逐字节相同）
$ python3 tools/proc_preset_data.py --compare-engine < 引擎日志
对照通过：4 枚预设的每个数值字段，工具侧独立解析 == 引擎加载行
$ # 反向对照：把引擎侧某行改成 halfThickness=0.06
[2] proc_wall.halfThickness 数值不符：工具 0.05 vs 引擎 0.06 → 对照失败 1 处（RC=1）
```

**验收读数**（出处：`/tmp/opencode/gates_4b0_2.log` · `anchor{1,2,3}_4b0.log` · `test_gpu_4b0.log` ·
`smoke_*_4b0.log` · `mut4b0_readings.txt`）

- `just gates` 四步全绿（build / test / tools-check / checks --strict）；`just test-gpu` 58 用例 / 27319 断言全绿。
- 三枚截图锚**各连跑两次**逐位复现：门关三脚 `7ab9c6b6a2a9` ×2 / 出厂默认 `6a3f48b008ad` ×2 /
  湿面消融 `2fee04a3e0cc` ×2，三枚均"最大差异 = 0 像素差异"。
- 门关冒烟 `errors=0 warnings=0`；门开（`--set rtgi.enabled=true`）`errors=0 warnings=0`，
  探针 `90000 rays / hits=90000 / distinct=9`、TLAS 对账 9 槽残差 5.96e-08（与刀 4 结案账同形态）。
- proc_scene 截图 p50 = **136.4** / p95 = **166.4**，与 `qa/configs/proc_scene/scene.lua` 登记的
  交付读数**逐字相同** ⟹ 装载值与出厂画面一致。
- `source_checks` 0 警告 / 0 Doxygen 警告（新增 4 个 `.cppm` 全部登记进 `RGL_BASE_MODULE_SOURCES`，
  configure 期归属闸门通过）。

**与 §1.9.2 brief 的两处偏离（都是"照抄 brief 会更坏"）**

1. **拆成三个模块而不是"预设模块 + 一个装载器"**：装载器 552 代码行超了 500 行的文件上限，
   但**拆的判据不是行数**——是三种失效形态各要一套判据：「判据是空壳」（types）/
   「该炸没炸」（data）/「网格少一个三角形」（presets）。混在一处会互相掩护。
2. **判据吃 `loadProceduralPresetData()` 而不是 `procPresets()`**（见上面那条教训）：
   brief 说"对实际加载进来的值跑同一条检查"，而 `procPresets()` 会先抛——照字面用它，
   M-A1 只会得到"测试因异常而红"，判据有没有搬过来**读不出来**。

**本刀没做（如实登记）**：闭式追交器（刀 4b-1）；`--set` 运行期改档（刻意不做，见数据档头
「这不是运行期配置」）。

🟢 **第一轮登记的那条"数据档没有构建期 SHA1 护栏"已定论，不再挂着**：走 `rgl_copy_files` 之后
数据档**成了构建输入**（`add_custom_command(... DEPENDS ${src})` ⟹ 改源触发重拷，实测读数见下），
而**不需要**再加 SHA1 护栏——反射那套护栏防的是"**生成物**与输入失配"，本档**没有生成物**，
它的唯一消费者就是读它的那段代码。

**第二轮返工（owner 审后，2026-10-28）：寻址违反本仓惯例 + 装载不该无条件**

owner 实测出现象（不是推断）：把 `rgl/data/procedural_presets.lua` mv 走 → `just smoke`
（**出厂 bistro，零个 proc 实体**）`RC=1`，报 `数据档打不开`。两个独立问题叠在一起：

1. 🔴 **烘进二进制的是源码树绝对路径**（第一版 `target_compile_definitions(rlbase PUBLIC
   "RGL_PROCEDURAL_PRESET_DATA=${CMAKE_CURRENT_SOURCE_DIR}/data/…")`）。而本仓对**运行期资源**
   的惯例写在 `cmake/RglRuntimeAssets.cmake` 头部两行：「程序按 **CWD 相对路径**读取，构建期
   **copy_if_different** 增量拷贝」——configs / models / skybox / env 全走那条，
   引擎运行期读源码树绝对路径的**只有第一版这一处**。后果：build 目录整个拷走 / 源码树挪位置
   ⟹ 引擎直接起不来。
2. 🔴 **装载是无条件的**：`main_assets` 对每个实体都调 `proceduralPresetOf(ent.type)`，
   bistro 的 `type = "model"` 也走到 ⟹ 出厂路径为一个它根本不用的调试资产参数多一条启动失败路径。

**改法（两条都做了）**：① `rgl_copy_files(... data ...)` + 引擎读 CWD 相对
`kProcPresetDataRelativePath`，宏只留 `rgl_tests`；② `proceduralPresetOf` 在查表前先做
`proc_` 前缀判断，不匹配直接返回空、**不碰文件**。惰性**安全的前提**是"每枚预设的 type 都以
`proc_` 开头"，常驻判据 = 「清单自洽」里的键/type 前缀断言。
惰性之后启动期可用性校验也跟着变成"用到 proc 才校验"——**这是对的**（不用内置程序化资产的人
不该被它的参数合法性拦住），但**测试侧无条件装载并校验**（`just test` 继续拦坏档）。

**三条新判据的实测读数**（工装 `/tmp/opencode/mutate_4b1.py` + `/tmp/opencode/mutate_4b1_n1.py`，
读数落盘 `/tmp/opencode/mut4b1_readings.txt`）

| 判据 | 基线（改动正确时） | 证据 |
|---|---|---|
| ① 出厂场景在数据档缺失时**照跑** | `rm build/rgl/data/procedural_presets.lua` → `just smoke` **RC=0**，`errors=0 warnings=0`，且引擎日志里 `proc_preset` 行数 = **0**（一行都没打 = 真没装载） | 惰性生效 |
| ② proc 场景在数据档缺失时**必须炸** | 同一状态下 `smoke --config-base qa/configs/proc_scene` **RC=1**：`错误: [ConfigLoadFailed] procedural preset data (data/procedural_presets.lua): 数据档打不开（缺失 / 路径错 / 无读权限）` | 惰性不是"把校验删了"；消息里是**相对路径** = 引擎确实按 CWD 找 |
| ③ 改源档 → `just build` → 引擎加载行跟着变 | 源档盒 `roughness 0.55 → 0.575` → `just build` 打出 `Copying procedural_presets.lua to data/`（1 次）→ `cmp` 源与副本逐字节相同 → 引擎日志 `proc_preset: type=proc_box … roughness=0.575`；还原 0.55 后重建，加载行回到 `roughness=0.55` | `copy_if_different` + `DEPENDS ${src}` 生效 |

🔴 ① 与 ② 是**成对的两半**：只测 ①，"永远不装载"的假实现全绿；只测 ②，"无条件装载"的旧实现也全绿。

**第二轮变异（四条，全抓；每条还原后基线复绿）**

| 变异 | 读数 |
|---|---|
| N1 删掉惰性前缀判断（恢复无条件装载） | 判据 ① 红：出厂 bistro + 无数据档 → `RC=1`，`错误: … 数据档打不开`（还原后 `RC=0`） |
| N2 把惰性做成"永远不装载" | 判据 ② 红：proc 冒烟 `RC=1`；`just test` 也红——`test_procedural_preset_data.cppm` 的 `proceduralPresetOf("proc_box").has_value()` 与 `proceduralPresetLoaded()`、`test_procedural_presets.cppm`「清单自洽」的查表 REQUIRE（该次 `just test` 还连带 SIGSEGV `rc=-11` 中途崩，见下面第 3 条坑） |
| N3 删掉 `rgl_copy_files` 那条 | 判据 ③ 红：重建后 build 副本**不在场**，proc 冒烟 `RC=1`（数据档打不开） |
| N4 去掉测试侧的路径覆盖 | `just test` 13 条红（内置档装载全打不开）⟹ "测试无条件装载并校验"不是空话 |

🔴 **工装自己也算错一次（值得记，别把它读成"判据有效"）**：N1 第一版**在变异跑之前没删 build 树
那份数据档** ⟹ 文件在场，出厂冒烟当然 `RC=0`，被读成"判据 ① 漏网"。真相是**变异没被放到能失败
的位置上**。⟹ 行为型判据（"缺文件时如何"）的变异，工装必须**先把那个文件拿掉再跑变异**；
重放（`/tmp/opencode/mutate_4b1_n1.py`）后 N1 抓到。同一条纪律的第三种形态：前两种是"变异等价"与"变异编不过"，
这第三种是"**变异的前置状态没铺**"。

**本刀踩到的四条（写在这里免得下一刀重踩）**

1. 🔴 **删掉头注释的收尾 `*/`，CMake 报的是"does not provide a module interface unit or partition"，
   不是"注释未闭合"。** 症状：`just test` 的构建步在 `cmake_ninja_dyndep` 就停，指向那个 `.cppm`，
   而文件里 `export module X;` 明明在场。根因是那条声明**落在没闭合的 `/** … ` 块里**
   （本刀替换测试文件里那节"变异…声明"注释时把收尾一起换掉了）。排查用了"改名重建 → 截断到 63 行 → 逐段二分"
   三步，其实**一条命令就够**：`grep -n "^ \*/" <文件>` 看头注释有没有收尾。
   `just build` 抓不到它（那个文件只在 `rgl_tests` 里），所以红的是 `just test`——
   别把它读成"测试判据红"。
2. 🔴 **"测试红了"有两种红，只有一种算判据搬过来了。** M-A1 第一版：三条颜色判据吃 `procPresets()`，
   而它先抛 ⟹ 用例"因异常而红"，两两比较**根本没跑到**。brief 防的是"只有启动响、测试不响"，
   这是它的镜像形态"测试被启动带着响"，同样证明不了判据在加载值上。
   ⟹ 判据吃 `loadProceduralPresetData()`（装载值、不跑可用性判据），与启动校验各自独立出声。
   沉淀地址：**TEST:** `tests/test_procedural_presets.cppm`「预设颜色两两不同」「地面明显暗于其余每枚」
   「内置数据档过启动期可用性判据」三条（M-A1 下红在断言本身，不是异常）。
3. 🔴 **把 `proceduralPresetOf` 改成"永远返回空"（变异 N2）会让测试二进制 SIGSEGV（`rc=-11`），
   而不是干净地报完所有红。** 根因**不在变异**，在测试自己：多处写的是
   `proceduralPresetOf(x)->model` —— `optional` 为空时 `operator->` 是**未定义行为**，
   不检查就解引用。它同时暴露了一个**产品侧的脆弱点**：`proceduralPresetOf` 返回空有两条路径
   （惰性早退 / 表里真没有这一枚），调用方若也 `->` 直接解引用，将来加一条早退分支就是崩溃。
   `main_assets.cppm` 两处调用都是 `if (const auto preset = …)` 形态（**安全**），
   所以出厂路径没有这个洞；测试里的 `->` 只出现在"表里应当有这一枚"的断言路径上。
   本轮**没有**逐处改成 `REQUIRE(has_value())`（改动面 20+ 处，且变异 N2 已被判据抓到），
   登记为待办：`just test` 遇到"查表返回空"这类变异应当**红**、不应当**崩**。
4. 🔴 **工装自己的"还原"一步能把基线读成假红**（拆文件后重放变异时实测）：还原源档用的是
   `cp 备份 → 文件`（cp 保留备份的 mtime，那是**早于二进制**的时刻），随后 `touch` 又把 mtime 推到
   **晚于二进制**，而内容已经与二进制同源 ⟹ `cmake --build` 判"没变化"不重编 ⟹
   `tools/smoke.py` 的**陈旧产物闸门**（"二进制早于源"）FAIL 且**不出图、不写引擎日志**。
   症状是"判据③ 还原后引擎加载行 = `<无>`、rc=1"，看起来像**产品坏了**，实际是工装把
   自己的时间戳抹到了被测二进制前面。⟹ 还原用 `write(原文)`（mtime = 现在）**然后重建**，
   重建后二进制必然更新 ⟹ 别再 `touch`。这条也是"读数没跑成"而不是"跑出来是红的"——
   工装报的 rc 要先问"引擎到底跑没跑"，日志文件在不在，再进归因表。

**终态收账（护栏撞红后的拆法，2026-10-28）**：`just gates` 第四步（`checks --strict`）抓到两条，
**都不是靠登记额度或改阈值压掉的**：

1. 🔴 **`procedural_preset_data_impl.cppm` 被 §9 R-EC4 点名"namespace 作用域可变变量 1 条"。**
   第一版为了观测"惰性到底有没有装载"，写了 `g_presetTable` / `g_presetDataOverride` 两个 namespace
   作用域全局。基线里只有 `rgl/profiler.cppm` 一处存量、**只准降不准升**，⟹ 处置是搬走，不是登记。
   形态取"函数内 `static`"（`presetState()`，C++11 起线程安全初始化）：这两样确实要跨调用活着
   （一个是进程级路径覆盖、一个是首装旗），但**没有 VkDevice、也不属于场景状态**，
   既进不了 registry context（装载发生在 ECS 之前）也不该挂到某个类上（本模块无类）。
   ⟹ 判据仍然可机器验证（`proceduralPresetLoaded()` 读同一面旗），全局变量归零。
2. **头注释里写 `` `rgl/*.cppm` `` 会触发 `-Wcomment`（`/*` within block comment）并 `-Werror` 炸构建。**
   Doxygen 块里引用带通配的项目路径时去掉反引号即可（本仓其它模块的同类写法也是这么处理的）。

**终态验收读数（拆文件前）**（出处：`/tmp/opencode/gates_4b1_final2.log` ·
`test_gpu_4b1_final.log` · `f_c1_bistro.log` / `f_c2_proc.log` / `f_c3_build.log` ·
`f_a{1,2,3}.log` · `f_smoke_{off,on,proc_on}.log` · `mut4b1_final_readings.txt`）

- `just gates` 四步全绿（`RC=0`，非管道判绿）；`just test-gpu` **58 用例 / 27319 断言全绿**；
  全量 `just test` 子集 **941 用例 / 231085 断言全绿**。
- 三条新判据在**终态代码**上重放，读数与返工当轮一致（① 出厂 `errors=0 warnings=0` 且日志里
  `proc_preset` 行数 = 0；② proc `RC=1` 且消息点名 `data/procedural_presets.lua`；
  ③ 改源 0.55→0.575 → `Copying procedural_presets.lua to data/` → 加载行跟着变 → 还原后回到 0.55）。
- 三枚截图锚**各连跑两次**逐位复现：`7ab9c6b6a2a9` / `6a3f48b008ad` / `2fee04a3e0cc`，
  三枚均"最大差异 = 0 像素差异"（`regress floor --runs 2 --expect …`，不 stash 工作树）。
- 门关 `errors=0 warnings=0`；门开（`--set rtgi.enabled=true`）bistro 与 proc 两案都 `errors=0 warnings=0`，
  探针与 TLAS 对账两行都在（proc 案 `90000 rays / hits=90000 / distinct=9`、对账 9 槽残差 5.96e-08；
  bistro 案 `hits=30849 / distinct=232`、对账 1591 槽残差 1.192e-07）。
- proc 场景截图（`--config-base qa/configs/proc_scene --size 1600x900`）与返工前那张**逐字节相同**
  （sha256 `42afbdb3…`）⟹ 装载改造没动到像素。⚠ 默认尺寸是 1280x720，与登记锚的尺寸不同，
  比对前先 `--size 1600x900`，否则"不同"是尺寸差不是内容差（本刀踩过一次）。
- **四条变异全抓**（N1 删惰性前缀 / N2 永远不装载 / N3 删 `rgl_copy_files` / N4 去掉测试侧路径覆盖），
  每条还原后重跑基线复绿。🔴 这一版工装相对第一版修了两处方法学：① **变异跑之前先把 build 树那份
  数据档删掉**（第一版没删 ⟹ 把 N1 误读成"判据①漏网"）；② 判据② 的"仍响"必须**看错误消息点名数据档**
  ——N2 下 proc 冒烟也 `RC=1`，但报的是 `VMASuccessFailed`（预设查不到 ⟹ 场景空 ⟹ 分配炸），
  只看退出码会把它读成"判据②仍成立"。

**再拆一刀：`procedural_preset_parse`（同一天，护栏数字驱动，不是审美）**

`procedural_preset_data_impl.cppm` 实测 **475 代码行 / 上限 500**（95%），而刀 4b-1 要往"校验"
那一侧加闭式判据 ⟹ 按"贴着上限就主动拆到有余量"拆。缝 = **输入形态与失效形态**：

| 模块 | 输入 | 失效形态 | 拆后代码行 |
|---|---|---|---|
| `procedural_preset_types` | 内存里的表 | 判据是空壳 | 50 + 193 |
| **`procedural_preset_parse`（新）** | **磁盘上的一个路径** | **该炸的时候没炸** | 8 + **404** |
| `procedural_preset_data` | 一次查表请求 | 该装载的时候没装载 / 该出声的时候没出声 | 15 + **92** |

⚠ 为什么**不是**拆成 `:parse` 分区：§1.1 禁 partition 实现单元内出现 `export` 实体，而跨分区共享的
20 个 helper 只有"接口里声明 + 分区里定义（不带 export）"一种合法形态 ⟹ 会把内部解析器形态
（`sol::table` / `sol::state`）写进公开接口 BMI。拆成**独立模块**反而让那条缝有类型：
`parseProceduralPresetFile(path) → expected<Table, Error>`，装载侧一个 `if` 就够。

**拆完的读数**（出处：`/tmp/opencode/gates_4b1_split.log` · `test_gpu_4b1_split.log` ·
`s_c{1,2,3}*.log` · `s_a{1,2,3}.log` · `s_sm_{off,on,proc_on}.log` · `mut4b1_split_readings.txt`）

- **无损性核对**：拆前 475 代码行，拆后 92 + 404 = 496；非注释行**多重集差 = 0 行被删改**，
  新增 21 行全部是新文件的 GMF / `module` 声明 / `namespace` 括号 / 新导出函数 `parseProceduralPresetFile`
  的包装那几行（原函数体逐字搬过去，没有第二份实现）。
- `just gates` 四步全绿；`just test-gpu` 58 / 27319 全绿；全量 941 / 231085 全绿。
- 三条判据重放同前（① `errors=0 warnings=0` + `proc_preset` 行数 0；② `RC=1` 点名相对路径；
  ③ 0.575 跟着 `Copying` 行走、还原回 0.55）。🟢 顺带一条**归属自证**：装载行现在打在
  `procedural_preset_data_impl.cppm:72`（日志归生命周期那一侧），解析侧一行日志都不打。
- 三枚截图锚各两次逐位复现（`7ab9c6b6a2a9` / `6a3f48b008ad` / `2fee04a3e0cc`，最大差异 0 像素）；
  proc 截图与第一轮**逐字节相同**（`42afbdb3…`）。
- 门开 / 门关冒烟、工具侧独立解析对照（`对照通过：4 枚预设的每个数值字段…` + 与引擎加载行逐字节相同）
  全部复跑通过。
- **四条变异在拆文件后重放，仍全抓**（`/tmp/opencode/mut4b1_split_readings.txt`，工装
  `/tmp/opencode/mutate_4b1_split.py`）：N1 判据① 红（出厂 + 无档 → `RC=1` 点名数据档）；
  N2 判据② 红（proc 不再报数据档错，改报 `VMASuccessFailed`）+ `just test` 崩（`rc=-11`，见坑 3）；
  N3 判据③ 红（重建后副本不在场）；N4 `just test` 13 条红。每条还原后基线复绿。
  ⚠ 这一轮**第一次跑时基线自己假红过一次**，根因在工装不在产品，见上面坑 4。

### 1.10 刀 4b-1 的开工 brief：逐像素闭式对拍（判据落在 `.bin`，图只当粗核对）

#### 1.10.1 要交付什么

一个新的 imgqa 子命令（暂名 `rtgi-hits`）：**自己把引擎开着 RT 起跑** → 读
`rtgi_probe_rays.bin` + `rtgi_probe_hits.bin` → 用**独立第二实现**算出每条射线的期望命中 →
逐像素对拍 → 出 `Verdict` + 台账一行。

选 imgqa 而不是 python 脚本的理由：它自带引擎驱动（`Engine`）、判据（`Verdict`）与台账（`logCall`），
本仓量化仪器的形态就是"一台仪器一个 TU + 冻结配置目录 + 落台账"（样板 = `probe.cpp`）。
🔴 闭式侧**不得 import 引擎**（`tools/imgqa/CMakeLists.txt` 明写），它要的场景事实全部来自
**两份数据**：`rgl/data/procedural_presets.lua`（刀 4b-0 刚做的）+ `qa/configs/proc_scene/scene.lua`。

#### 1.10.2 三条设计决定（主 agent 拍死）

**决定 A：闭式侧吃**引擎 dump 出来的射线**，不自己算相机。**
期望命中 = f(那条射线, 场景几何)。⟹ 判据判的是"**给定这条射线，命中算得对不对**"，
把"射线生成对不对"（已有 `tests/test_rtgi_probe.cppm` 的四角闭式判据负责）与
"追交对不对"**彻底解耦**。
⚠ 若闭式侧自己算相机，两条独立实现会在"视口翻转 / fov 口径 / 宽高比"上各错一半而对拍抵消——
那正是本项目最贵的"两个错误互相掩盖"。射线由被测方给出，是唯一能避免这种耦合的做法。

**决定 B：比 `(hitKind, instanceIndex, distanceT)` 三项，**不比 `primitiveIndex`**。**
- `instanceIndex` 是决定 A（= objectSlot）的兑现点，必须逐像素相等。
- `distanceT`：盒/地面/墙的命中距离 = **射线进入那个 OBB 的距离**，与面怎么三角化**无关**
  ⟹ 可以**逐位级**严格对拍（容差只吃 float32 舍入）。
- `primitiveIndex` 要匹配就得复刻 `makeBox` 的三角形顺序 = **把生成器的内部结构抄进闭式解**，
  第二个真相源，且它一改动判据就假红。⟹ 只作为**信息位**统计（例如"命中三角形是否只落在
  该实例的合法区间 `[0, triangleCount)`"这种与顺序无关的性质）。

**决定 C：🔴 球的容差必须**由网格参数推出来**，不许手调一个数。**
GPU 打的是 32×48 的**网格球**，闭式解析的是**理想球** ⟹ 必然有差，差的上界是**可算的**：
内接网格的弦高（sagitta）⟹ `Δmax = r · (1 − cos(半角))`，半角取经度步距的一半
（`π/slices/2`）与纬度步距的一半（`π/(2·stacks)`… 以生成器实际参数化为准，
**推导要写进注释并给一条独立小判据**）。
按 `r=0.5 / slices=48 / stacks=32` 算出来是**毫米量级**，与工人已实测的
"中心像素 Δ=0.33 mm"同量级、且**大于**它 ⟹ 判据成立且不是事后调出来的。
  🔴 **但纯几何上界不闭合**：沿射线的距离误差 = 弦高 ÷ `|dot(dir, N)|`，掠射时发散。
 ⟹ 界要**逐像素算**，不是取一个全局最大：`bound_px = sagitta_max / |dot(dir, N)|`，
 其中 `N` 取**闭式解自己的命中法向**（理想球 ⟹ `N = normalize(闭式命中点 − 球心)`，现成）。
 这样正对处界 ≈ 1.07 mm（本机 `r=0.5 / slices=48 / stacks=32` 实测算出，
 经度项主导；纬度项 0.602 mm），掠射处自动放宽，**全程没有一个手调的数**。
 判据读数要打出"最大 实测/界 比值"，它应当 ≤ 1；**> 1 才是红**。
⚠ 反过来，盒/地面/墙**不给这种容差**（除 float32 舍入），因为那里没有"网格 vs 解析"的缝隙。
把两类容差混成一个全局 `tol` 是本判据最容易做坏的地方——**那等于把盒的那一半也放宽了**。

#### 1.10.3 必须覆盖的失效形态（判据的分辨力在这）

| 失效 | 哪一条抓到 |
|---|---|
| 追交完全没跑 / TLAS 空 | 全 miss，而闭式说有命中 ⟹ 逐像素大面积红（不是靠"命中数=0"这种聚合量） |
| 剔除标志接错（该剔背面没剔 / 反向） | 闭式按"只打前向面"算，命中面与距离都会错 |
| 实例排布错（决定 A 破） | `instanceIndex` 逐像素错，且**距离可能对**——这正是只比距离抓不到、必须比 index 的理由 |
| 相对/绝对空间搞混（§1.6） | 整体偏移一个原点量 ⟹ 距离大面积超容差（债-164 起射线与 TLAS 同在 RT 原点空间，**这条应当天然绿**；若红说明有消费者还在绝对空间、或原点被减了两次） |
| 球网格 vs 解析的容差被写死成一个大数 | 反半判据：把容差放大到明显超过推导上界时，**人造的"球贴边"用例必须仍绿**（说明放宽过头了）——见 §1.10.4 |

#### 1.10.4 判据要成对（本批第三次，别再只钉一半）

- **正半**：真实跑出来的 9 万条射线，逐像素对拍全过。
- 🔴 **反半**：造一份**人为改过的 hits.bin**（把某个像素的 `instanceIndex` 改成另一个合法值、
  把某个 `distanceT` 挪出容差、把一条命中改成 miss），断言判据**必须红且红在那一格**。
  只测正半的判据，能被"恒过"的假实现骗过——本批已在刀 3（残差）、刀 4（writeIfChanged）
  各栽过一次，这是同一个形态。
- 反半的注入**不许走引擎**（那是改被测方），直接在 `.bin` 的字节上做，
  并常驻一条"注入器本身能改变判据结果"的自检（否则注入器坏了会一路绿灯）。

#### 1.10.5 明确不做

- 不做每帧化、不动渲染图、不动 `kOffGraphWorkCount`（那是 4b-2）。
- 不接 GI、不去噪。
- 不改探针的射线生成（它的判据已经独立存在）。
- 不把闭式解做成"import 引擎取常量"——**刀 4b-0 存在的唯一理由就是把这条路堵死**。

#### 1.10.6 验收

沿用 §2（gates 四步 + 三枚锚各两次 + 门开/门关冒烟 + `just test-gpu`）。
🔴 本刀**只加工具与判据，不动引擎运行期**——所以三枚锚**必须逐位不变**，
若红说明你动了引擎侧，那已经越界（本刀的合法改动面：`tools/imgqa/**`、`qa/**`、`Justfile` 加一条配方）。
另外必须给：真实对拍的**逐类统计**（盒/墙/地面各多少像素、最大偏差；球多少像素、最大偏差 vs 推导上界）、
miss 像素数（proc 场景应当是 **0**，bistro 不是——两个场景都跑，只跑一个等于没测到 miss 那一半）。

#### 1.10.7 决定 C 的三处实现偏差（主 agent 裁决：**全部采纳**，其中一处是本 brief 写错）

工人交付时报了三处偏离 §1.10.2 决定 C。逐条核过，**都采纳**：

1. 🔴 **`G = 1.672 mm` 而非 brief 写的 `1.071 mm`——这条是 brief 错了，不是实现偏了。**
   我算的 `r(1−cos(半角))` 是**弦**的矢高，而生成器把 quad 沿对角线剖成三角形
   ⟹ 面上离球心最远的点**在面内**（三角形外接圆半角大于我取的半角）。
   闭式侧改成**逐三角形枚举面平面距离**精确算 `G`，我那个弦矢高**降为 selftest 的下界夹逼**
   （`bound(c=1) = G + float容差` 且 `bound ≤ 2·G_chord/c`）。
   ⟹ 教训同刀 4d：**推一个"上界"之前先确认被推的是哪个几何量**——我把"面的内切意义"
   当成了"面的外接意义"，方向是**低估**，而低估一个容差上界会直接造成假红。
2. **界用闭合根式 `rc − √(R²c² − 2RG + G²)` 而非线性 `G/c`**：`G/c` 在 `c≈0.5` 处比精确上界
   **小 0.6%** ⟹ 会假红。闭合根式是同一量的严格闭合形式，掠射同样自动放宽，**仍然零手调数**。
3. **几何界上再加一项盒同款的 float 舍入容差**：实跑最大比值 0.9999。
   这条我原本会怀疑是"给界找补"，核过成立——**几何界是确界**，不给 float 噪声余量
   等于把"界是确界"误读成"实测必须明显小于界"。该项比几何界小一个数量级，
   且 selftest 钉住了 `bound(c=1) = G + ftol` 这个形式，不是一条自由参数。

## 🔴 决定 C 的命门变异：主 agent 亲自重放，两道闸都响

把球的逐像素界改成固定大数 `0.05`（保留 `d2` 使用以避开 `-Werror` 假读数——
我第一版变异就踩了这个，拿到的是 BUILD FAILED 不是判据红）：

| 判据 | 结果 |
|---|---|
| 正半 `rtgi-hits-sphere` | **PASS**（最大比值 0.9785 → 0.4234 仍过）⟹ **证实"只钉一半"确实会被放过** |
| 反半 `rtgi-hits-inject-sphere` | 🔴 **FAIL**：注入 6.4 mm 错值后"判据红格数 = 0"——被放宽的界吞掉了；仪器 RC=1 |
| selftest 界锚 | 🔴 **FAIL**：`0.050000 vs G=0.001669` |

⟹ 本批第三次把"判据必须成对"落到实测上（刀 3 残差、刀 4 `writeIfChanged`、本刀球界），
**而且这是三次里唯一一次正半明确地"该红不红"**——它给出的不是"判据有效"，
是"如果只写正半，这条判据是零"。

## 已知缺口（照实留档，别当已收口）

  （GPU miss = 0，本条要量的东西在这个场景里根本不存在），
  靠反半 HitToMiss + selftest 合成场景兑现。契约文本已写明。
  ⟹ 与 §1.7.4 那条「proc 场景证明不了『射线会打空』」是同一件事的两面。
- **缝隙带 27 像素的 `hitKind` 无人判**（网格球可让射线从缝里漏过去，设计如此），
  只被距离窗口 `[t, t+2Rc]` 卡住。判据覆盖面的已知缺口，读数单独计数。
- **bistro 只跑弱判据**（格式自洽 + 非平凡），闭式侧没有 glb 模型 ⟹
  任何"该打中什么"的断言都是无中生有。**这条边界写进了 observed 与 `-h`**，
  防止下游读成"两个场景都全量过了"。
- 弱模式的实例上界取自引擎日志回显，严格说不是独立第二来源（它只用于格式自洽，不承载语义）。
- lua 解析器是子集（长注释 `--[==[` 出现即抛）——**出声失败是设计**，但换数据档写法要记得扩它。

### 1.11 刀 5 的开工 brief：探针网格烘焙（形式 1 的缓存本体）+ 闭式对拍

#### 1.11.1 这一刀交付什么、不交付什么

**交付**：一张世界空间 SH9 辐照度探针网格，由**启动期一次性** compute 烘焙，落盘供工具读，
并与闭式解对拍。**消费者一个都没有**——不接光照、不改任何 frag、不动渲染图。

🔴 **本刀天然不是"图外第 5 个逐帧客户"**：它是启动期一次性（与刀 4 探针同档），
所以它**不触发**债-16 ②（那条账记的是**逐帧**图外 compute）。owner 2026-10-28 已裁
「compute 不进渲染图」是伪结论（→ `docs/compute_调研.md` §2），但**真正纳图要等逐帧实时
（`docs/rtgi_plan.md` §8 形式 2）或后台异步（形式 3）开工时再裁**。本刀不碰这件事，
也不许顺手"为了统一"去改 `RgPassKind` 或 `offgraph_*` 的逐帧机制。

**不交付**（做了就是越界，且会动出厂锚）：
- 光照接入（`shadeAmbient` / `pbr.slang` / 任何 frag）——§4.2 明确禁止 RTGI 改 `shadeAmbient`
  的常数与形态，而**接消费者本来就不是本刀**。
- 每帧化、增量重烘、太阳参数桶（形式 2/3）。
- 渲染图 / `RgPassKind` / `kOffGraphWorkCount`。
- 去噪、重要性采样、方差优化。

#### 1.11.2 六条设计决定（主 agent 拍死；要改先在本文写明理由）

**决定 A：形态 = 三维 SH9 探针网格，基函数与归一化**复用引擎现成约定**，不另造一套。**
`rgl/shaders/scene.slang::irradianceSH` 是现行 IBL 的求值端，约定为
`E(N) = π · Σ_l Y_l(N) · c_l`，`Y` = 标准实数 SH（`0.282095` / `0.48860251·{y,z,x}` /
`1.09254843·{xy,yz,xz}` / `0.31539157(3z²−1)` / `0.54627422(x²−y²)`）。
⟹ 每个系数就是一个**余弦加权球面积分**：

    c_l(p) = (1/π) ∫_Ω L(ω)·(N·ω)·Y_l(ω) dω        （N = 探针法向 = 上）

**为什么必须 SH9 而不是"一个标量辐照度"**：标量给不出方向性，而方向性正是 GI 相对 IBL 的
全部增量（墙的反照率往地面拉的那一笔）。基函数若另造一套 = 引擎里同时存在两份"什么是 SH"，
正是本项目哲学点名的第二个真相源。

**决定 B：🔴 烘焙的每条射线由 CPU 生成并 dump，闭式侧**重放同一批射线**。**
现成先例 = 刀 4 探针（`rgl/shaders/rtgi_probe.comp.slang:54` 的 `rd.Direction` 就来自
CPU 侧已归一化的射线缓冲）。这条把"射线生成对不对"与"追交/加权/归约对不对"解耦，
与刀 4b-1 的决定 A 同构。⚠ 若闭式侧自己生成射线，两条独立实现会在采样格子上各错一半而对拍抵消。

**决定 C：命中辐照度 = 被命中预设的 `baseColor`（每枚预设是常数发射面）。**
这是**故意挑的最简模型**，理由只有一条：**它有精确闭式解**（多边形视角因子）。
两侧都从 `rgl/data/procedural_presets.lua` 取颜色（刀 4b-0 铺的路，闭式侧不许 import 引擎）。
🔴 **本刀判的是"追交 + 加权 + 归约 + 存储"这套机器，不是"物理对不对"**——把这句话写进判据契约文本，
防止下游把"闭式对拍过了"读成"GI 物理对了"。

**决定 D：🔴 闭式解的精度分层，不许含糊成"都是解析解"。**

| 阶 | 判据形态 | 为什么 |
|---|---|---|
| **l=0（DC）** | **精确闭式**：`c_0 = E/π`，`E = Σ_多边形 ρ·F`，`F` = 两多边形间视角因子的标准解析式 | 与基函数无关，纯几何，写得出断言 |
| **l=1（三个）** | **精确闭式**：`Y_1` 是方向的**线性函数**，而余弦加权面积分下 `∫ ω (N·ω)dω` 对多边形有闭式（投影面积矩 = 矢量面积） | 线性 ⟹ 可提出积分号，仍是纯几何 |
| **l=2（五个）** | **收敛态判据 + 参考实现**，参考实现**自身**由 l=0 的精确值校准 | 二次基要投影二次矩，解析式含反三角、易错且难归因 |

⚠ **l=2 用参考实现不是"降级成统计判据"**：参考实现（稠密确定性球面积分）**自己**必须通过
l=0 的精确闭式校验，**它错了会当场红**，所以它不会与 GPU 侧"一起错"。这条"参考实现也要被独立
判据钉住"的形态 = 刀 4b-1 里 selftest 界锚的同族。
🔴 **误差单调性**（`docs/rtgi_plan.md` §8 确定性三条点名要测的）：同一探针、射线数 ×4，
与 l=0 精确值的偏差**必须下降**（实测按 `1/√N`，判据只要求"严格下降且降幅 ≥ 1.5×"，
不要求恰好 2.0——写死 2.0 会把 GPU 侧的 float 噪声读成失败）。

**决定 E：存储 = 3D 纹理，但**采样路径按设备能力选，且能力读数必须打日志**。**
`docs/rtgi_plan.md` §8 明确"不做裸 buffer"（债-119：heap 上 buffer 访问 syncval 全盲）。
⚠ **本机 `vulkaninfo` 不列 per-format 属性**（主 agent 2026-10-28 实测：`grep -c VK_FORMAT_` = 0），
所以**RGBA32SF 能否硬件线性过滤这件事是未知数，不许猜、也不许写死成"能"**。
⟹ 启动期查 `VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT`，**按能力选硬件三线性或手工
8 角点插值，并把选了哪条打进日志**。本刀没有消费者，所以这条只是**把事实测出来记进日志**，
真正的采样路径留给接消费者那一刀——但**读数必须这一刀就有**，否则下一刀又要空想一次。
（形态先例 = 刀 3 首次读出三条设备上限。）

**决定 F：网格参数进配置（挂在 `configs/runtime.lua` 现成的 `rtgi` 段下，如 `rtgi.grid = {…}`），
不进数据档。**
`rgl/data/procedural_presets.lua` 装的是**内置资产的几何 = 源码事实**；探针网格是**某个场景的
运行期产物**，参数（AABB / 分辨率 / 每探针射线数）属于场景配置。
🔴 默认值必须让**出厂态门关 = 零命令**（三枚截图锚逐位不变的构造性保证）。
⚠ 默认值的唯一真相源 = `RuntimeConfig` 的成员初始化（`configs/runtime.lua` 的 `rtgi` 段注释
自己写着"默认值唯一真相源 = `RuntimeConfig::rtgiEnabled` 成员初始化"），**别在 lua 里再抄一份默认**。
⚠ 网格 AABB 要**显式写在 `qa/configs/proc_scene/` 那份配置里**，闭式侧解析同一份——
**不许闭式侧"自动算包围盒"**（那是第二个来源，且场景一改就漂）。

#### 1.11.3 判据（成对，本批第四次；前三次的教训照收）

- **正半**：真实烘焙的网格，逐探针逐系数与闭式对拍（l=0/l=1 精确、l=2 参考 + 单调性）。
- 🔴 **反半**：在落盘 `.bin` 的**字节上**注入错值（改一个探针的一个系数、改 DC 的符号、
  把一个探针整体置零），断言判据**必须红且红在"哪一格"**（哪个探针、哪个系数）。
  刀 4b-1 实测过：只钉正半时，把容差放宽成固定大数 ⟹ **正半该红不红（PASS）**。
- 🔴 **注入器常驻一条"我能改变判据结果"的自检**（同刀 4b-1，注入器坏了会一路绿灯）。
- **输入敏感性判据**（本刀特有，防"两侧一起错"）：改 `procedural_presets.lua` 里一枚预设的颜色
  ⟹ 烘焙结果必须**朝预测的方向、按预测的幅度**变（用 l=0 的视角因子算出该变多少）。
  这条抓的是"颜色根本没进着色器"这类两侧同时失效的形态。
- **门关零命令**：门关态跑，网格烘焙不得产生任何命令（逐位不变的构造性保证，同刀 4 探针）。

#### 1.11.4 已知缺口（开工前就知道，别等交付才发现）

- **proc 场景证明不了"射线会打空"**（§1.7.4 旧结论，本刀同样受困）：全命中场景里
  "miss 回落到什么"这条没有真实读数，只能靠注入与合成场景。
- **bistro 只能跑弱判据**（闭式侧没有 glb 模型，刀 4b-1 已把这条边界写进 `-h`）：
  本刀对 bistro 只验"**能烘出来 + 引擎侧格式自检**"，**不验数值**。
  🔴 交付后按实测改口径：**「非平凡」这一项没有任何判据**（`imgqa rtgi-grid` 在 bistro 上
  设计性 rc=3 拒跑），只有日志读数 `hits 485/262144`。已登记 **债-167**（触发条件 = RT 线
  需要 bistro 数值判据，或接消费者那一刀要拿 bistro 当读数来源时）。
- **RTGI 家族整体缺席 `docs/技术概念.md §核心运行时模块表`**（`rt_assembly` / `rtgi_probe` /
  `rtgi_bake` 一条都没有）。这是**家族级缺口**，不是某一刀的缺口；单补一行会让"为什么只有它在表里"
  变成新的误导。**触发条件 = 接消费者那一刀（刀 6）一次性补整个家族。**
- **l=2 的精确闭式没做**——是决定 D 的显式取舍，不是遗漏。若后续发现 l=2 才是问题源，
  回来补二次矩的解析式，届时本文要记"为什么当初先不做"。

#### 1.11.5 合法改动面

`rgl/shaders/rtgi_probe_grid.*`（新契约 + schema）· `rgl/rtgi_bake*`（新模块）· `rgl/CMakeLists.txt`
· `rgl/data/`（**只准读，本刀不该改预设参数**）· `configs/runtime.lua`（在现成 `rtgi` 段下加子表，默认门关）·
`qa/configs/proc_scene/` · `tools/imgqa/**` · `Justfile`。
🔴 **不许碰**：`pbr.slang` / `scene.slang`（§4.2）/ `render_graph*` / `offgraph_*` / `main_impl` 之外
的启动路径改动要逐条在报告里点名。
⚠ 改了 shader 契约/schema ⟹ **必须 `just reflect` 并随改动提交生成物**（skill `rgl-shader-contract`）。

#### 1.11.6 验收

沿用 §2（`just gates` 四步 + 三枚截图锚各两次 + 门开/门关冒烟 + `just test-gpu`）。
🔴 本刀**动了启动路径**（多一次烘焙 dispatch），所以三枚锚一条都不能省；
但**不动渲染**，所以三枚锚**必须逐位不变**——红了说明你动了不该动的东西，
**不许重立锚、不许调容差糊过去**，停下来在报告里说。
另外必须给：逐阶统计（l=0/l=1 最大偏差 vs 精确值、l=2 最大偏差 vs 参考、单调性两次读数）、
格式能力读数（选了哪条采样路径）、探针数与显存账、门关零命令的证据。

#### 1.11.7 刀 5 交付读数（主 agent 亲跑复核 + 子 agent 实跑；2026-10-28）

**主 agent 亲跑**：`just gates` 四步全绿（`RC=0`）· `imgqa rtgi-grid --config qa/configs/proc_scene`
**14 PASS / 0 FAIL，RC=0** · 8 条 guard 指针逐条打开核对（全部落在真实断言上）·
5 处悬空指针改指本节的核对 · `git status` 无 staged、无 `MUTATION-` 残留、stash 空。

**子 agent 实跑**：三枚锚在当前二进制上各 ×2 逐位复现（`7ab9c6b6` / `6a3f48b0` / `2fee04a3`，
0 像素差异）· 门开冒烟 `errors=0 warnings=0` · 门关冒烟 `errors=0` 且日志里烘焙行 **0**·
`just test-gpu` 58 用例 / 27319 断言 · `just test` 945 用例 / 231792 断言 ·
`imgqa selftest` 793 断言 0 失败 · 五条变异全部实跑、还原后基线复绿。

##### 逐阶读数（proc 场景，256 探针 × 256→1024 射线）

```
hits 125352/262144   ambiguous 256   filterLinear=是   实例 9   maxL=0.72
l=0/l=1 精确对拍（聚合 RMS）  RMS 0.004836 ≤ 上限 0.041721
l=2 对参考实现（聚合 RMS）    RMS 0.004244 ≤ 上限 0.050079   10/960 格单独越界
误差单调性（×4 射线）          0.013853 → 0.005135，降幅 2.697613×（判据 ≥1.5×）
逐格统计界                    红 0/4032；每阶最大 偏差/界 = l0 0.1498 … l8 0.0832
参考实现自检                  红 0/64；最坏 err/上限 0.841640
零松弛累加（GPU cell vs 同命中重放）红 0/512；最大 偏差/容差 0.008663
```

##### 🔴 我给的逐格界公式错了，子 agent 纠正了我（本批第二次）

我裁决时写的是 `σ̂ = s/√N`、`bound = k·σ̂`，`s` 取 `w_i = Y_l·L` 的样本 σ。
**漏了归一化**：仪器存的是逐样本贡献 `f_i = (4π/N)·w_i`、`cell = Σf_i`，所以

```
Var(cell) = N·Var(f) = N·(4π/N)²·Var(w) = 16π²·Var(w)/N
⟹ σ_cell = 4π·s_w/√N = √N·σ_f        （不是 s_w/√N）
```

第一版照我字面实现后，实测比值掉到 1e-3 量级 = **形同不判**，它自己发现并改对了。
⟹ 教训同 §1.10.7：**推一个容差之前先确认被推的是哪个量、按的是哪套归一化**。
这是我在本批第二次给错界（第一次 = 球面容差 1.071 mm 低估）。

##### 逐格界的松紧度（照实写，别让后来者以为它很紧）

界 = `6·σ̂_cell + 缝隙带偏置 + 不可判区间宽度 + 1e-4·|exact| + 1e-5`，后三项与聚合层同源。
实测最大 `偏差/界` 只有 **0.07~0.15**，即**界比实际误差松约 7 倍**——因为 σ̂ 按独立同分布估，
而采样是**确定性点列**，真实误差远小于 iid 估计。
⟹ **它抓的是「整格灾难」（某探针整个错掉、系统性因子写错），不是「细粒度偏差」**；
细粒度由聚合 RMS 承担。两者成对，不是一紧一松的重复。

##### 覆盖边界（子 agent 主动披露，复核确认）

- `rtgi-grid-accum` 是**实机侧唯一零松弛**的逐格判据（比 GPU cell vs 吃 GPU 自己命中
  的重放累加，容差是推导的 float32 累加界）。**着色器的加权/基函数/索引错了，它必红。**
- `exact-l01` 与 `cellbound` 的 **l≤3 半边读的是「工具侧重放 vs 工具侧精确」，不含 GPU 的数**
  ⟹ 变异 ①②③ 打不到它们（实测比值与基线逐位相同）。它们的牙在 selftest 的几何闭式锚上
  （八分球立体角 / 球冠 M1 / 原点对称 / 精确 vs 参考），**不在实机上**。
  ⚠ 别把它们的「绿」读成「每格都准」——实机承重的是 `accum` + 反半四条。
- `ref-l2` 的**上限由参考自身的误差估计算出来**，所以参考变差时上限会跟着放大。
  变异 ④（参考细档采样改成 1×1）下 `ref-l2` **仍 PASS**（RMS 1.42 ≤ 上限 4.28），
  只有 `ref-self` 红（64/64，最坏 err/上限 5555.07）。⟹ **`ref-self` 不是冗余判据**，
  没有它，参考坏掉这件事会被它自己放大的上限吸收掉。

##### 八条 guard 指针曾经是假的（本轮最值得记的一条）

子 agent 第一版契约表里 **8 条 guard 指针指向根本不存在的锚点**，它自己发现并逐条核销
（8 条各给出「原指针为什么是假的 → 现指向 file:line → 那里是什么符号」）。
主 agent 逐条打开复核：`testRtgiGridRayClass` / `testRtgiGridMonoLine` /
`testRtgiGridOperatorTeeth` 的锚点全部落在真实 `c.chk(...)` 上。

⚠ 我复核时**自己也误判了一次**：报告表格里行号没带文件名，我按上一行推成
`selftest_rtgi_grid.cpp`，四个行号落空；实际指针写的是 `selftest_rtgi_grid_replay.cpp`
（拆分后搬过去），按真实文件名重核全部命中。**核证据的人也会看错行——所以要按文件+符号核，
不要按"报告里的第几行"核。**

⟹ 这条给本仓的教训：**"假凭据"是本项目点名的"看起来已完工的半吊子"最容易长出来的地方，
而且它写在注释与契约表里，`doc_pointer_checks` 扫不到**（那条只扫 docs 的反引号路径）。
候选护栏 = 让 `tools/imgqa` 的契约表在 selftest 里**自解引用**：guard 文本里写的
`file::symbol` 必须能在该文件里找到同名符号，找不到即测试红。**尚未实现，记在这里。**

##### bistro：烘了，但没判（边界写死）

- **烘了**：门开冒烟就是 bistro（`models/bistro_exterior.glb`），
  `256 探针 (8x4x8) / hits 485 → 1959 / filterLinear=true / 显存 rays 6.00MB cells 27.0KB planes 36.0KB`
  `/ 耗时 A 4.50 ms B 7.37 ms`。
- **没判**：`imgqa rtgi-grid` 在 bistro 上 **rc=3 设计性拒跑**（闭式侧只吃 proc 预设，
  glb 几何它没有模型）。所以 §1.11.4 那句「bistro 只验能烘出来、非平凡、格式自洽」
  **只兑现了前两项的一半**：
  - 能烘出来 ✅ 有读数；引擎侧格式自检 ✅（`writeIfChanged` 坏形态 0 警告 + 五件产物落盘）；
  - **「非平凡」没有任何判据**，只有日志读数（hits 485/262144 = 0.19%，miss > 0）。
  ⟹ 本节据此改口径为「bistro 只验**能烘出来 + 引擎侧格式自检**」，并把「非平凡」登记成债。

##### 变异（五条全跑，还原后基线复绿）

| 变异 | 红在哪 | 关键读数 |
|---|---|---|
| ① l=1 分量换序 | accum + 注入四条 + 敏感性 | accum **512/512 红**，最大 偏差/容差 1615.8 **@p192 c1**（点名被换的那个分量） |
| ② π 漏乘 | accum + mono + ref-l2 + **cellbound** + 注入四条 + 敏感性 | accum 2944.2；**cellbound 27/4032 红**，l6=1.095 l8=1.145 越界 |
| ③ 颜色恒取第一枚预设 | accum + mono + ref-l2 + 注入四条 + **敏感性** | 敏感性首红 `p0 c0 预测0.597165 实测0.000000` = 「颜色进了 shader 但没吃命中实例」的指纹 |
| ④ 参考细档 96×192→1×1 | **只有 ref-self 红 64/64** | 其余 13 条全绿（含 ref-l2）⟹ 见上「ref-self 不是冗余」 |
| ⑤ 注入器停用 | **只有注入四条红** | 四条都点名「字节改动=否（注入器停用）」；selftest 另 10 条红 |

##### 输入敏感性：预测 vs 实测（本刀防「两侧一起错」的那条）

预测式不含 MC 噪声：`Δc_l = Δρ·(4π/N)·Σ_{命中被改色实例的槽} Y_l(d_i)`，
两次烘焙吃**同一批射线 + 同一份命中**（先逐字节验 `hits` 相同，不成立就抛）。

| 探针·系数 | 预测 Δ | 实测 Δ | 差 |
|---|---|---|---|
| p0 c0 | 0.597165 | 0.597158 | 7e-6 |
| p8 c0 | 0.560815 | 0.560812 | 3e-6 |
| p32 c0 | 0.538314 | 0.538312 | 2e-6 |

整体 `红 0/6912 格`、最大 `偏差/容差 0.002404`、**g/b 通道漂移 0 格**。
⚠ 选 **wall** 不选 ground：数据档自己有「地面线性亮度 ≤ 其余每枚的 1/2」的可用性判据，
抬地面 = 改被测方的契约，实机第一跑引擎直接拒启动（exit=255）。这条写进了仪器头注释。

##### 子 agent 顺手修的两处既有判据（都不属于本刀职责，已核销）

1. `compareUnchangedCells` 的 `return`→`continue`（`tools/imgqa/rtgi_grid_arms.cpp`）：
   g 通道相等（正常情况）时直接返回，**b 通道一次都没被判**。分母实测 **4608 → 6912**
   （多判 2304 格）。**这是收紧，不是放宽。**
2. `o.tie` 补 `<= instanceCount` 上界（`rtgi_grid_replay.cpp`）：
   越界 index 同时污染「并列信息位」读数（合成场景 2 → 1）。只改读数口径，不改判决。
3. `main.cpp` 的 `--config` 绝对路径拼接（`projectRoot() + "/" + config` 把 `/tmp/...`
   拼成 `/home/.../RGL//tmp/...`）——三台同族仪器统一成 `configDirOrRoot()`，
   相对路径行为逐字不变。**这是放宽输入，不动判据口径。**

### 1.12 刀 5b 的开工 brief：bistro 浅臂（堵出厂场景的静默失败）

**这一刀交付什么**：**一条判据**，不交付任何渲染能力。给 `imgqa rtgi-grid` 加一条不跑闭式对拍的臂，
让「烘焙在出厂场景上变成恒零」这件事有机器会红。债-167 的修法本体。

#### 1.12.1 先记诊断：0.19% 命中率**不是 bug**（主 agent 2026-10-28 实测，本刀的设计前提）

刀 5 交付时 bistro 门开冒烟报 `hits 485 → 1959 / 262144` = **0.19%**。低得像是烘焙坏了。
实测成因，三处对齐：

- `configs/runtime.lua:308` 出厂态是 `grid = {}`（**空表**）；
- `runtime_config_impl.cppm` 的口径是「缺块/缺键 = **保持成员默认**」⟹ 出厂烘焙吃的 AABB =
  `RtgiGridParams` 的默认值 `[-4,0.5,-4]..[4,4.5,4]`（`rgl/rtgi_bake.cppm:75-76`，8×4×8 m）；
- bistro 实测包围球 = `center=(14.37,8.56,2.98) r=116.26`（`assets/bistro_exterior.rgl.lua:33`，
  含 glb 根子节点变换）⟹ **默认盒体积只占场景包围球的 0.35%**。

⟹ 0.19% = 「一个 8 米见方的盒子里发出的射线，大部分打到天空」。**烘焙没坏，是盒子小。**

**这条诊断直接决定本刀的判据形态**（两条推论，都要写进判据正文）：

1. **判据必须与 AABB 无关**（结构性），不能是「命中率落在某区间」——在默认 AABB 下
   命中率**没有**合理区间可写，硬写就是把当前状态当标准发合格证。
2. **浅臂不许被读成「bistro 的 GI 验过了」**——AABB 从没按 bistro 调过（已开 **债-168**）。

#### 1.12.2 判据（四条，全部结构性）

| # | 判据 | 抓什么失效 |
|---|---|---|
| 1 | **产物互推守卫全过**：五件 `.bin` 尺寸与配置互推一致（探针数 = `resX·resY·resZ`、rays = 探针 × 4R × 24B、hits = 探针 × 4R × 4B、cells 两档 = 探针 × 108B） | 落盘布局漂、写一半、格式与声明处不一致 |
| 2 | **九系数非全零**：至少一枚探针的 27 个 float 的逐系数绝对值最大 > 0 **严格** | 烘焙恒零（债-167 的案发态本体） |
| 3 | **命中率 > 0** 且**存在命中探针**：`hits ≥ 1` 且至少一枚探针自身命中数 > 0 | TLAS 没装 / 射线一条没中而系数仍非零（= 系数来源不是命中） |
| 4 | **方向性**：`‖l=1‖ / ‖l=0‖ > 1e-3`（**相对判据，不许定绝对阈值**） | 高阶被丢 / 全向同性化（例如误把 l=0 广播到九格） |

🔴 **判据 5「通道区分度」已撤下（2026-10-28 刀 5b 交付时实测，主 agent 的设计错误）**：
原写「rgb 三通道不全同 ⟹ 颜色吃了命中实例」。**它在浅臂的场景类型上结构性不可满足**：
bistro 的 132 枚材质**没有一枚写了 `baseColorFactor`**（解析 `assets/bistro_exterior.glb` 的 JSON
chunk 实测：`baseColorFactor` 出现 0 次，全部走 glTF 规范的隐式默认 `[1,1,1,1]`），
而 **132 枚全部带 `baseColorTexture`** ⟹ 决定 C 的发射色恒白 ⟹ 九系数三通道**逐位相同**。
判据本体有牙（proc 上 256/256 绿、变异「rgb 强制灰」恰红），所以问题不在实现。

**我混的两件事**：proc 预设**有** factor 色 ⟹「rgb 全灰」是失效信号；bistro **没有** factor 色
⟹「rgb 全灰」是**正常态**。所以那条判据实际判的是「**场景有没有 factor 色**」，不是「烘焙有没有坏」。
而浅臂的定义就是「无 proc 预设的场景」⟹ **判据 5 在浅臂上永不为真**。
且它在强臂侧也**冗余**：那个失效形态由刀 5 的 `rtgi-grid-sensitivity` 覆盖（变异 ③ 实测红在敏感性）。
⟹ 浅臂判据 = **四条**。

🔴 **真正被这条暴露出来的缺口**（不是本刀范围，已开 **债-169**）：**glb 资产的 GI 发射色恒白
= 出厂场景的间接光是无色的**。决定 C 只定义了 proc 预设的发射色，**没定义 glb 的**。
直接光有色（纹理正常采样），只有间接光无色——这是一个**常见且可接受的画质折衷**，
但它当前**既没被声明、也没有判据**，正是"看起来已完工的半吊子"。

🔴 **不许判什么（比上面四条更重要，逐条写进判据正文）**：

- **不许判命中率上界或区间**。当前 AABB 下它没有合理区间（§1.12.1）。
  判据正文必须写：「**本条红有两种可能**：烘焙/装配坏了，**或** AABB 落到了几何之外。
  后者不是烘焙 bug（债-168），排查顺序 = 先核 AABB 再怀疑烘焙。」
- **不许把浅臂读数写成「bistro GI 已验证」**。浅臂只判「烘焙跑了 + 产物不是垃圾」，
  **不判数值正确性**（闭式对拍在 glb 上设计性不可用），**也不判 AABB 合理性**。

#### 1.12.3 设计决定（主 agent 拍死；要改先在本文写明理由）

- **决定 G**：入口 = `imgqa rtgi-grid --weak`，**显式开关，不做自动降级**。
  理由：自动降级 = 配置一漂就从强判据**静默**变成弱判据，正是本项目最怕的假绿形态。
  分流点在 `rtgi_grid.cpp:152` 那道 `fullyModeled` 守卫处：weak 臂跳过闭式对拍、
  敏感性双臂、反半注入，只跑 §1.12.2 四条。
- **决定 H**：浅臂**不改 `configs/runtime.lua`**（`grid = {}` 保持空）。
  理由：填 AABB 是**债-168** 的活，且那个值要 owner 定（决定 F 不许自动算包围盒）。
  浅臂在默认 AABB 下跑，判据与 AABB 无关（§1.12.1 推论 1）。
- **决定 I**：浅臂产物**跑完即删**，不落基线、不进 `regress` 对拍。
  理由：浅臂不产生可对比的历史读数（AABB 未定，换 AABB 数就变），留基线 = 留一条会漂的副本。
- **决定 J**：浅臂**不新增 just 配方**，`rtgi-grid` 透传参数即可。

#### 1.12.4 合法改动面

`tools/imgqa/rtgi_grid*.cpp`、`tools/imgqa/rtgi_grid.h`、`tools/imgqa/cli*rtgi_grid*`、
`tools/imgqa/data/judgments.lua`、`tools/imgqa/selftest_rtgi_grid*`、
`tools/imgqa/main.cpp`（仅参数解析）、`Justfile`（仅透传）。
🔴 **不许碰**：`configs/**`、`qa/configs/**`、`rgl/**`（引擎侧零改动）、`docs/**`（主 agent 收账）。

#### 1.12.5 验收

- `imgqa rtgi-grid --weak --config configs`（bistro）**全绿，RC=0**；四条判据各有读数。
- `imgqa rtgi-grid --config qa/configs/proc_scene` **仍 14 PASS / 0 FAIL**（强臂回归不许动）。
- `just gates` 四步全绿。
- 🔴 **三枚截图锚各 ×2**（动了 imgqa 主路径与 Justfile，按本仓规矩必须验锚）。
- **变异三条**：① 烘焙产物全写零 → 判据 2/3 红；② SH 截到只剩 l=0 → 判据 4 红；
  ③ ~~rgb 强制灰 → 判据 5 红~~ **随判据 5 撤下**（该形态的牙在强臂敏感性判据上，变异 ③ 已在刀 5 验过）。
  补一条替代：**③′ 命中计数器与落盘 hits 不一致 → 判据 3 红**（浅臂唯一能抓「落盘与声明不一致」的牙）。**每条要给出「哪几条红、红在哪枚探针」的原文**。
- 判据成对自查：浅臂四条里**至少一条**在「强臂能跑」的 proc 场景上也应绿（否则浅臂与强臂口径不一致）。
#### 1.12.6 刀 5b 交付读数（主 agent 亲自实现收口 + 亲跑；2026-10-28）

**先记一件事**：这一刀子 agent 交回后，**主 agent 自己接手做完了收口**（撤判据 5 是我裁决的，
验证自己的裁决不外包）。所以下面全部是主 agent 亲跑，无子 agent 转述。

##### 验收读数

```
just gates                     四步全绿 RC=0（build / test / tools-check / checks --strict）
imgqa selftest                 自检通过 0 条失败；断言 813、判据总数 136
浅臂 bistro  --weak            4 PASS / 0 FAIL RC=0
浅臂 proc    --weak            4 PASS / 0 FAIL
强臂 proc                      14 PASS / 0 FAIL（回归未动）
锚①门关三脚  7ab9c6b6a2a98a8c ×2 命中，0 像素差异
锚②出厂默认  6a3f48b008ada0c7 ×2 命中，0 像素差异
锚③湿面消融  2fee04a3e0cc0815 ×2 命中，0 像素差异
```

浅臂 bistro 四条判据的实测读数（**两次独立跑逐位一致**）：

```
weak-artifact    五件互推全过（探针 256 × {12, 4R×24, 4R×4, 108, 108} == 文件尺寸 == 日志回显）
weak-nonzero     max|系数| 低档 0.844118 高档 0.843057（判据 = 严格 > 0）
weak-hits        hits 1959/262144（有命中探针 254 枚、单探针最多 204 条）
weak-direction   ‖l=1‖/‖l=0‖ = 1.410110（阈值 1e-3；l=0 能量 3.380322）
```

🔴 **`hits 1959` 与 §1.12.1 的诊断互证**：烘焙跑了、TLAS 装配没坏、命中真实存在。
所以"0.19% 命中率"确实是盒子小，不是烘焙坏。**判据与诊断不是两套说法。**

##### 变异 ③′（浅臂唯一抓「落盘 ≠ 声明」的牙）

注入点 = `rgl/rtgi_bake_impl.cppm:608` 的日志回显 `hitsB + 1u`（落盘 `hits.bin` 不动）：

```
FAIL [rtgi-grid-weak-hits] hits 1959/262144 …；日志回显 1960
     文件计数 ≠ 日志回显 = 落盘与声明不一致（写一半 / 命中了颜色表越界的实例）
```

**恰红判据 3，另三条照绿**（1 只校验尺寸、2/4 与 hits 无关）。还原后 sha256 逐字节一致、
`rgl/` 工作树干净、基线复绿。

##### 🔴 本轮抓到并修掉一个缺陷：浅臂在**上屏**跑

`stageGridProfile` 复制配置后只改了 `rpc` 与 `llm_debug`，**漏改 `headless`** ⟹ 每次跑判据
都弹一个没用的窗（用户叫停）。三处对齐才看清根因：

- 源 `qa/configs/proc_scene` 的 `headless = false` 是**故意的**——它给 `just run-procedural`
  开窗口亲眼看用；而那条配方**直接读源目录、不读 staging 副本**；
- ⟹ staging 目录 `build/rgl/imgqa_rtgi_grid_profile` **只有 imgqa 用**，没有任何理由留窗口；
- `Engine` 类**不兜底**：全仓只有 `engine_profile.cpp:396` 那条 `makeProfile` 路改 headless，
  本仪器没走那条。
- ⚠ profile 头部注释还写着"staging 会把 headless 改成 true"——**那是从源配置继承来的假话**，
  staging 从来没做过。

修后硬证据 = profile 落盘 `runtime.lua:7: headless = true`，且判据读数逐位不变。

⟹ **教训（写这里，不写进 AGENTS）**：新建仪器时**先看隔壁同族工具怎么做同一件事**。
我写了 profile staging，却没去看 `engine_profile.cpp` 里已有的 headless 改写，于是把"上屏"
这个已经被人解决过的问题重新引入。**同族机制没复用、又没有护栏 = 静默回归。**

##### 🔴 主 agent 本轮第二次写未实测的断言

我在 `tools/imgqa/CMakeLists.txt` 注释里写"judge.cpp 已在 500 上限附近，所以 weak 不能合回去"——
**没实测就写**。实测 judge.cpp 只有 **384 行**。结论碰巧对（384 + 220 = 604 > 500），
但**理由是编的**。已改成实测数并点名阈值出处（`tools/checks/config.py` 的 `TOOL_FILE_THRESHOLD`）。

⟹ 与 §1.11.7 那条（我给错逐格界的归一化）同族：**我在本刀两轮之内两次写出不带读数的断言**，
而我同时要求子 agent"核证据按文件+符号"。**注释是下一个会话的权威来源，编理由比编代码更贵。**

##### 覆盖边界（撤下判据 5 之后，浅臂到底管什么）

- 浅臂四条**全部与 AABB 无关**（§1.12.1 推论 1），所以它在默认盒下也成立。
- 🔴 **浅臂不管颜色**：原判据 5 撤下后，「颜色没吃命中实例」在浅臂的场景类型（glb）上
  **没有任何判据覆盖** → **债-169**。别把浅臂四条读成"浅臂管颜色"。
- 🔴 **浅臂在 glb 上不校验「配置 ↔ 产物」**：出厂 `grid = {}` 时配置侧对 res/AABB 零约束，
  互推基准只剩"产物 ↔ 日志回显"。⟹ **若配置写了 AABB 而产物是旧 AABB 烘的，浅臂在 glb 上抓不到**
  （proc 上由 `guardLattice` 逐格点阵对账，能抓）。这是浅臂的设计性质，已写进判据正文。
- 判据 1 的"格点阵无从对账"不是漏项，是 `grid = {}` 的语义（决定 H）。

##### 与 brief 的偏差（照实记）

- 判据从五条变**四条**（判据 5 撤下，理由 §1.12.2）。
- 变异从「③ rgb 强制灰」换成「③′ 落盘 ≠ 声明」（原判据 5 的形态在浅臂永不为真）。
- 子 agent 报告称断言 815，**实测 813**；文档与注释一律用实测数。
- 子 agent 交付的 profile staging 有上屏缺陷，**主 agent 接手修掉**（见上）。

#### 1.12.7 债-168 结案：bistro 出厂网格从"双重错位"改成实测包围盒（2026-10-28）

**问题**：出厂 `grid = {}` 回落代码默认盒 `[-4,0.5,-4]..[4,4.5,4]`，bistro 命中率只有 0.19%。

**结论先说**：默认盒**双重错位**——① **y 下界 0.5 把整个地面层切掉**（地面反弹是室外 GI 最大的
一笔），② x/z ±4 对半径 1.16 的场景是 3.4 倍浪费，格子 1.143 ≈ 整个场景半径 ⟹ **全场景不到一枚
探针**。现值 = 实测场景包围盒 + res 抬到 16×8×16。

##### 🔴 栽了两次的同一个坑：尺度

| 错误推断 | 为什么错 | 实测真相 |
|---|---|---|
| 拿 sidecar `bounds.radius = 116.26` 当世界尺寸 | 该字段注释明写「**不含 entity scale**」，而 `unitScale = 0.01` 正是 entity 级 | 世界半径 = 116.26 × 0.01 = **1.1626** |
| 以为几何在 sidecar 的 `center = (14.37, 8.56, 2.98)` | 那是**未 rebase** 的坐标 | `rebase = true` ⟹ 几何以**原点**为中心（日志「渲染原点=(1.102, 0.750, 1.047)」= 交付机位本身） |

⟹ **AABB 绕原点、半径 1.16**，两个数都来自读数，不是推的。
教训形态与 §1.11.7 同族：**注释里的数带着口径，抄数不带口径 = 抄错**（这次是"不含 entity scale"
那半句被跳过）。

##### 另一个错法：拿命中率当优化目标

扫了六档 AABB，命中率一路从 0.19% 涨到 **73%**（盒子缩到 ±0.1 时）——**这是假象**：
0.2 见方的网格什么都照不到。且 `max|系数|` 从 x/z=1.16 起就**饱和在 3.545**（几何已全在盒内），
方向性反而一路变差（1.01 → 0.38，盒子越小越"四周都是墙"）。

⟹ **选 AABB 的依据是几何覆盖（罩住场景包围盒），命中率与方向性只当健康度佐证。**
主 agent 一度用命中率推荐 `y∈[0.0,4.5]`，方法错了（结论方向碰巧对）。

##### 交付值与实测账

```
grid = { aabb_min = {-1.1626, -0.1, -1.1626}, aabb_max = {1.1626, 1.1626, 1.1626},
         res = {16, 8, 16}, rays_per_probe = 256 }
探针 2048 / 格子 0.155 / hits 271345/2097152 = 12.9% / 2048 枚**全部有命中**（默认盒 254/256）
启动期 A 16.22 + B 62.07 = 78 ms / rays 48.00MB cells 216.0KB planes 288.0KB
浅臂 bistro 4/4 · 浅臂 proc 4/4 · 强臂 proc 14/14 · gates 四步全绿 · 三枚锚各 ×2 命中
```

🔴 **`rays_per_probe` 别再抬**：低档 256 射线 `max|系数|` = 3.544923，高档 1024 射线 = 3.544900，
差 **2.3e-5** ⟹ 本场景 256 条/探针**已收敛**，抬它纯付钱。这是"烘好点"这个直觉被读数否掉的一次：
真正决定质量的是**格子尺寸**（1.143 → 0.155，细 7.4 倍），不是射线数。

**低档（16 ms）保留**：它只为判据的 ×4 收敛对照存在、交付物是高档，但去掉要加一枚配置键 +
一条分支 + 改浅臂判据 1 的互推口径 ⟹ 省 20% 启动换两条新路径，owner 拍板不换。

##### 画面影响：当前**零**

`rtgi.enabled` 出厂默认 false ⟹ 本改动不碰任何像素（三枚锚逐位不变即证）。它兑现的是
**刀 6 接消费者时不再带一张错位的网格**，以及浅臂判据 1 现在能走"配置对账 + 格点阵相符"
这条强路径（`grid` 非空才有）。

##### 仍未解决：出厂机位与 GI 取景不是一回事

`camera.lua` 里 owner 2026-10-10 写的 SSR 参考机位注释是本轮的关键线索：
「交付机位大半画面是环境贴图照片，湿石板路只占 1.48%；本机位湿材质占 22.4%」。
⟹ **交付机位（俯视全景）看到的与街道层面（GI 真正要照的地方）不是同一块空间。**

换 SSR 机位当出厂默认**卡在曝光带**：该重立规程（`tools/smoke.py:1226`）允许"交付机位被有意
改动"时重立，但要求**灵敏度臂仍在带外**；实测 SSR 机位 p50 72.0 / **p95 155.3**，而现带
p95 ∈ [180, 250] —— 旧带的下界是按"大半画面是亮天空"定的，街道机位天然到不了 180。
**这不是判据失效，是判据的作用域随交付机位一起变了**，重立要连 p95 下界一起重测。

##### 🟢 已定（owner 2026-10-28）：SSR 参考机位 = **GI 验收专用机位**，出厂机位不改

理由：换出厂机位要重立曝光带（该臂 p95 天然低于现带下界 180，而旧带下界是按"大半画面是亮天空"
定的），代价与收益不成比例。故**出厂 `configs/camera.lua` 一字节不动**，GI 的截图验收一律用
`camera.lua` 里 owner 2026-10-10 留下的 SSR 参考机位（注释态）。

**可重放命令**（本条已实跑：`PASS errors=0 warnings=0`、p50 83.3 / p95 185.2、纯白 0.000%）：

```bash
python3 tools/smoke.py shot --name gi_rig \
  --set 'camera:mode="trackball"' \
  --set "camera:position={ -0.075051, 0.060435, -0.021944 }" \
  --set "camera:target={ -0.078430, -0.013424, 0.192736 }"
```

🔴 **`mode` 必须一起给，漏了就是静默无效**。`camera.lua` 原注释写得很清楚：`target` 仅 trackball
消费，fps 模式朝向走 yaw/pitch 状态 ⟹ 只 `--set position/target` 会**正常出图但视角完全不是这个**
——不报错、不警告，是一张看着也挺像的错图。这是本批反复点名的"静默到不了"形态，
**用它做验收前先确认画面里有街道**（鹅卵石路面 + 路灯 + 栏杆，湿材质占画面 22.4%）。

为什么非它不可：交付机位**大半画面是环境贴图照片**，湿石板路只占 1.48%（同一份注释）——
拿它验 GI，等于拿一张没有地面的图去验地面反弹。

#### 1.12.8 债-169 成本复核：裁决 ② 的代价依据已失效（2026-11-02）

**结论**：原债文给裁决 ②（命中处采纹理）标的价——「BLAS 加 UV/tangent 属性 + 命中处纹理采样 +
判据要能闭式对拍一个采出来的颜色，**那是另一条线**」——在 2026-11-01 之后**已经不成立**。
那三样前置是 M1a / M1b 自己建起来的（当初为 MASK alpha-test 建，顺手把「采反照率」的通路也修通了；
原文写这条价时它们还不存在，所以那条判断在当时是对的，**失效的原因是它被后来的刀干掉了**）。

| 原债文列为成本的东西 | 现在的状态 | 出处 |
|---|---|---|
| BLAS 要加 UV/tangent 属性 | **不需要**——UV 从顶点池取（硬件重心坐标插值） | `rgl/shaders/rtgi_probe_grid.comp.slang:218-224` |
| 命中处要接纹理采样 | **已有**——bindless 纹理数组按纹理段 id 取，`NonUniformResourceIndex` 已标 | 同文件 `:82`、`:248-255`；绑定 = 纹理段首槽 → `rgl/rtgi_bake_impl.cppm:357-359` |
| 需要「材质 → baseColorTexture」映射 | **不需要第二张表**——`g_masks[*].textureId` 对**所有**材质（不只 MASK）填的就是 baseColorTexture id | `rgl/main_rtgi.cppm:103-105`、`:128-136` |
| sRGB 解码 | **不用手写**——Vulkan 的 `Load` 走 Texel Decode，sRGB 视图读出即线性 | `Vulkan-Docs/chapters/images.adoc` §Texel Decode；上传格式策略 = `rgl/texture_upload_impl.cppm:127-140`（sRGB 优先 / 不支持采样回落 UNORM / DIAG 强制 UNORM） |

⟹ **烘焙侧的成本 = 命中分支里几行**：`factor × g_textures[NonUniformResourceIndex(m.textureId)].Load(pix)`，
wrap/clamp 直接抄 MASK 那段。⚠ 例外 = 采样不支持时的 UNORM 回落档与 DIAG `texture_force_unorm` 对照档（那两种形态读出的是未解码值）。

**真正的成本在别处，而且原债文一个字没写**（四条，按代价排序）：

1. **GT 侧要整条移植**，这是主要成本。`rt_gt_bounce.trace.slang` 只绑了 `g_colors`
   （`:47`、`:122`），没有实例几何表、顶点池 BDA、纹理数组——M1a/M1b 只做了烘焙 shader 那一侧。
   而两处命中着色**必须同一契约**：GT 的全部价值来自「同一批射线、两条派发路径逐字节一致」，
   只改一侧 ⟹ 那条判据必红，而它正是 RT 线唯一能发现「原语本身有 bug」的东西。
2. **出厂默认锚要重立**。`rtgi.enabled` 已是出厂 on，反照率从「全白」变成「有颜色」⟹ 交付图全图变，
   出厂默认锚（`224096bd…` 代）与 `rtgi-gate-on` 冒烟里的比对哈希都要重取。门关锚不受影响
   （门关 = 零命令，构造性旁路）。
3. **启动期成本要复测**。现在只有 MASK 材质（bistro 10 张）的命中会 `Load`；改后**每条命中射线**都 `Load`
   （按出厂命中率 12.9% 算 ≈27 万次，全量射线 2.1M）⟹ 现值 78 ms 要重读，别默认「纹理采样不要钱」。
4. **白捡一条回归网**：债-167 撤下的判据 5（「九系数 rgb 三通道不全同」）在 glb 上从
   **结构性不可满足**变成**可满足**——bistro 的 132 枚材质一采纹理就该出现通道差。同时
   SH9 三通道不再逐位相同 ⟹ 任何拿「三通道相同」当断言的读数都要重看。

**所以 169 现在该怎么读**：交付态不变（裁决 ① 的显式声明仍然算交付，`configs/runtime.lua` 那三处
不要回退）；但「不做 ②」的性质从**代价问题**变成**排序问题**——烘焙侧近乎免费，付出集中在 GT 侧，
而 GT 的 bistro 二期本来就要它（§1.13）。触发条件照旧：GT 二期开工，或真有画质需求。

⚠ **复核边界**：本节是读码复核（M1a/M1b 通路逐行核、sRGB 依 Vulkan spec 原文、GT 侧缺绑定逐条核），
**改法未落地、未实跑**。真要动时记住一条：**两处命中着色放同一个提交**，只改一侧等于把
「两条派发路径逐字节一致」这条判据变成告警。

### 1.13 刀 6 的前置多了一项：GT 离线参考（2026-10-29 owner 定向）

刀 6 是 GI **第一次出现在画面上**。那之后的验收会撞上「这个暗角到底对不对」，
而当前判据体系答不了这个问题——闭式解只在 proc 上存在（bistro 一个都没有），
自洽性判据只答"实现有没有跑错"、不答"物理对不对"。目检已两次误读，不能当判据。

⟹ owner 定向立项 **`docs/rtgi_gt_参考路径追踪.md`**（引擎内专门离线 path，充分利用 vk ray tracing
pipeline，兼作 PT 技术储备），**排在刀 6 之前**。三条已裁的口径：

- **GT 不输出 RGB 图，输出与实时 GI 同构的 SH9 系数**——MC 噪声被球面积分平均掉，
  判据形态直接复用 `imgqa rtgi-grid`（逐格统计界 + 零松弛累加 + 误差单调性）。
- **loss = SH 域对拍 + L0 能量自洽**（owner 拍板）。L0 先验 GT 自己没 bug，再拿它当对岸。
- **一期在 proc 上做**（无纹理、无 MASK、有闭式解可交叉自证），bistro 是二期——
  与 §9.5 的资产前置排序一致。

🔴 **对刀 6 的直接影响**：债-169（RT 命中采纹理）从"以后可能要做的画质优化"变成 **GT 的硬前置**
——bistro 的 132 枚材质 `baseColorFactor` 全是隐式默认白，不采纹理的 GT 是一张无色参考图，
它连自己都不对。

⚠ **2026-11-02 复核：这个前置只在 GT 侧成立**（全文 → §1.12.8）。烘焙侧的通路已由 M1a/M1b 建好
（顶点池 UV + bindless 纹理数组 + 命中采样，原债文那笔「BLAS 加 UV + 另一条线」的价已失效）；
GT 侧确实要从零移植实例几何表 / 顶点池 / 纹理数组，而且**两处必须同一个提交**——只改一侧，
「同一批射线两条派发路径逐字节一致」那条判据就会红，而它是 RT 线唯一防「原语本身有 bug」的东西。

## 2. 验收口径（每刀都跑，不许省）

- `just gates` 四步全绿（读法：`>日志 2>&1; echo RC=$?`，**别用管道判绿**）。
  ✅ 债-162：旧 build 2 的 `just test` 构建步会偶发 clang 前端崩溃（`exit 139`/`135`），
  本机已于 2026-11-12 安装 build 3 修复（读数 → `docs/还债实测数据.md` §6）。未打补丁的
  机器若撞到，仍按「那是工具崩了不是判据红」处置，重跑一次再判定。
- **三枚截图锚各连跑两次**（单次不算数）：门关三脚 `7ab9c6b6…` / 出厂默认 `6a3f48b0…` /
  湿面消融 `2fee04a3…`。配方 → `docs/还债总账.md` 的对应条目。
- 门开 / 门关两次冒烟各一次，`errors=0`。
- 变异：纯 CPU 判据那部分照 `skill rgl-test-discipline` 实跑并留"红在哪一行"。
