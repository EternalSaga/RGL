> **状态**：现行（2026-10-27 立）。RTGI 批 1 的任务文档 = 本文件的交付清单是收账口径。
> 立项定案在 `docs/rtgi_plan.md`（阶梯 1→3→2、三处动态钩子、拍板⑥），本文件只管**批 1 怎么走**。

# RTGI 批 1：加速结构装配 + ray query 命中图

## 0. 本批在阶梯里的位置，以及为什么第一刀不是引擎代码

`rtgi_plan.md` §8 的阶梯是 **形式 1（载入预烘）→ 3（异步重烘）→ 2（实时低精度）**，三形式共同的
地基只有一个：**能建出加速结构、能在 compute 里 ray query 打到正确的三角形**。本批就交付这个
地基，不碰着色链、不碰降噪、不碰渲染图。

🔴 **第一刀落在设备原语层（`TEST_SUITE("gpu")`），不是引擎模块**，三条理由：

1. **本批真正的风险不是"代码怎么写"，是"这台机器的驱动让不让跑"**。仓库里关于 ray query 的全部
   证据只有一条：slang 能把它编成 SPIR-V（`tools/rt_probe/`）。**没有任何一条**关于"RADV 上
   真能建出 AS 并打到三角形"的读数——而 `docs/mdi_plan.md` P7 那句"设备能力实测全 true"，本轮
   查过，出处是 `vulkaninfo --json` 落盘的快照，**引擎代码里零处查过这两个 bool**。
2. 探针路线**交付路径零风险**（同债-145 那次「判据写在哪个文件」的裁决：先例 `tests/test_mip_gen_chain.cppm` 跑引擎
   真产物 SPV ⟹ 引擎侧零新增代码）。装配事实一旦在探针里量清，搬进引擎模块是机械活。
3. 探针天然带**独立第二实现**：CPU 侧 Möller–Trumbore 求交是闭式的，命中距离/实例号/重心坐标
   全部可解析预测 ⟹ 判据不需要基线图像，也不需要先有 GI 画面。

**刀口划分**（每刀独立可验收）：

| 刀 | 交付 | 回答什么 |
|---|---|---|
| 1 | `tests/test_rt_assembly.cppm` + `tests/shaders/rt_hit.comp.slang` | §2 那七个"必须实测才知道"的问题 |
| 2 | 同一测试文件加 heap/shader-object 通路 | 装配接成引擎真正要用的形态（不走经典 descriptor set） |
| 3 | 新增一个 rlgfx 层模块（名字到刀 3 才定得下来，届时登记进 `rgl/CMakeLists.txt` 的 rlgfx 清单）+ 配置门 + 反射登记 | 进引擎、门关态三锚逐位不变 |

## 1. 已定死的事实（别再重查、别再推断）

- **slang 侧可编**：`tools/rt_probe/README.md`（现有 `SLANG_FLAGS` 原样 → `OpCapability RayQueryKHR`，
  `RaytracingAccelerationStructure` 落成 `UniformConstant` + 常规 `Binding/DescriptorSet`）。
- **AS 描述符怎么进 descriptor heap —— 规范和驱动源码两侧都对上了**（本轮查，此前只是推断）：
  - 规范 `VUID-VkResourceDescriptorInfoEXT-type-11454`：`type` 是
    `VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR` 时，**`data->pAddressRange->address` 必须是 256
    的倍数** ⟹ 编码形态就是"把 AS 的**设备地址**塞进 `pAddressRange`"（`VkResourceDescriptorDataEXT`
    这个 union 里根本没有 AS 成员，只有 `pImage`/`pTexelBuffer`/`pAddressRange`/`pTensorARM`）。
    出处：`Vulkan-Docs/chapters/descriptorheaps.adoc:468-482`。
  - 驱动侧：`ab/mesa-2625/src/src/amd/vulkan/radv_descriptors.c` 的
    `radv_WriteResourceDescriptorsEXT` 有 `case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR`，
    读的正是 `resource->data.pAddressRange` → `radv_write_accel_struct_descriptor(..., address)`。
  - ⚠ 探针 README 当年写的"不需要新绑定模型"**结论对、理由薄**，现在换成上面两条硬证据。
- **`VK_KHR_buffer_device_address` 不需要单独启用**：项目已启 Vulkan 1.2 core feature 位
  （`features_config.json` → `features_generated.cppm` 的 `bufferDeviceAddress = VK_TRUE`）。
  但 `VK_KHR_acceleration_structure` **依赖** `VK_KHR_deferred_host_operations`（`vk.xml` 的 depends
  是合取），两个都得显式加。
- **BLAS 可以直吃现有顶点 buffer**：`ModelVertex` 交错 48B（硬事实 =
  `rgl/generated/model_types_generated.cppm` 的 `sizeof`/逐字段 `offsetof`），glTF 加载期已去索引
  展开 ⟹ `pIndexData = nullptr` + `stride = 48`。⚠ `rgl/gltf_loader.cppm:18` 与
  `rgl/shaders/model.mesh.slang:14` 的注释仍写"packed 32B"，**已过期**，别照它写。
- **对象矩阵表不能直接喂 TLAS**：`scene_data.cppm` 那张表是 4×vec4 **列主序 64B**，而
  `VkTransformMatrixKHR` 是 `float matrix[3][4]`（**3×4 行主序 48B**）⟹ 必须逐实例压缩转置，
  不能 memcpy。世界矩阵本身可以从 `render_list_impl` 的 `state.matrices[slot]` 取（稠密域）。
- **heap 步长公式不含 AS**（潜在坑，本机不发作）：`Resources::createDescriptorHeap` 的步长取
  `max(bufferDescriptorSize, imageDescriptorSize)`。而 AS 描述符在 heap 里多宽，**不在 heap 的
  属性结构里**——`VkPhysicalDeviceDescriptorHeapPropertiesEXT` 没有 AS 字段
  （`accelerationStructureDescriptorSize` 是 descriptor **buffer** 那个结构的字段；本文件第一版
  把这个字段名归给了 heap，2026-10-27 刀 2 实测时订正）。权威查询 =
  **`vkGetPhysicalDeviceDescriptorSizeEXT(phys, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)`**
  （instance 级，且不经 `libvulkan.so` 直接导出，要 `vkGetInstanceProcAddr`）。
  本机实测：步长 32B、AS 16B ⟹ 装得下。判据已钉（`test_rt_assembly` TC6）；换一台 AS 比 image 宽
  的机器它会红，那时才需要动公式——**现在改公式是凭猜的修法**。

## 2. 刀 1 的实测答案（2026-10-27，本机 AMD Radeon 8060S / RADV STRIX_HALO / Mesa 26.2.4）

判据 = `tests/test_rt_assembly.cppm`（3 条用例 419 断言全绿）。**结论：路线成立**，且没有一条
需要改设计。逐问：

| # | 问题 | 实测答案 |
|---|---|---|
| Q1 | AS 构建跑不跑通 | ✅ 通。2 三角形的 BLAS：`as=576B`、**`scratch=65848B`**；TLAS 2 实例 `as=704B`、1 实例 `448B`。scratch 是**每次构建**要的，不是每 AS——装配批要按"构建次数 × 64KB"记这块账，别只记 AS 本体 |
| Q2 | ray query 在带 RT 能力的 device 上能不能真打到三角形 | ✅ 能。11 条射线（刀 3b-0 起，原 10 条）逐条与 CPU Möller–Trumbore 对拍，`instanceIndex` / `primitiveIndex` / `distance` / 重心坐标重建点全部一致 |
| Q3 | `CommittedInstanceIndex()` 返回什么 | ✅ **TLAS 数组下标**（不是 `instanceCustomIndex`）。分辨器：把 customIndex 写成 0xAA/0xAB，读数落在 {0,1} ⟹ 下标。⟹ `instanceIndex → objectSlot` 的映射**可以直接用实例数组下标**，不需要另建一张反查表 |
| Q4 | `VkTransformMatrixKHR` 的 3×4 行主序怎么摆 | ✅ `matrix[r][c] = m[c][r]`（glm 列主序 → 行主序转置）。担保方式不是"看着像对的"：实例 1 带 **45° 旋转**，于是有两条方向相反的判据——射线 (2.7,0) 在菱形内、外接方框外（摆错→漏命中），射线 (1.8,1.8) 在菱形外、外接方框内（摆错→多命中） |
| Q5 | 背面剔除与绕序的约定 | ✅ `CULL_BACK` 剔掉的正是 CPU 模型 `dot(cross(e1,e2),dir) > 0` 判出的那一面（从 −z 侧朝 +z 打面向 +z 的 quad）。不剔时正/背面**都**命中，剔背面后正面仍命中、背面掉。绕序约定与"从 +z 看逆时针 = 面向 +z"一致 |
| Q6 | BLAS 直吃 48B 交错 stride | ✅ 通。`pIndexData = nullptr` + `vertexStride = 48` + `vertexFormat = R32G32B32_SFLOAT` ⟹ 取每顶点前 12B 当 position，normal/uv/tangent 躺在 buffer 里不被读。**不需要为 RT 另建 position-only 池**（那是债-108 的形态，与 RT 无关） |
| Q7 | 退化三角形 | ✅ **TC8 已测**：0/4 条射线命中（两条精确打在退化三角形的线段/点上），构建 VVL 零 error。**且这不是本机行为**——规范 `acceleration-structure-degenerate-prims` 原文 "Degenerate triangles do not generate any intersections."，其对"退化"的定义按**分量重合**给（TC8 的两枚各命中定义一种）⟹ **5b 装配不需要过滤退化三角形**。🔴 但规范只豁免**精确**退化：**近退化薄片照常求交**（TC8 的锚点 = 面积 4e-4 的三角形被命中，是它的存在性证明）⟹ 别把这条读成"简化产物无害"，病态法向要由 GI 侧兜 |
| Q8 | 索引化几何（引擎内建 cube 那种带索引的）能不能进 BLAS、命中事实变不变 | ✅ 能，且与去索引版**逐字段相同**（含 `primitiveIndex` 与重心坐标的语义都没变）。`as` / `scratch` 与去索引版**逐字节相同** ⟹ RT 不构成"继续为 RT 保留去索引展开的那份顶点"的理由。三件引擎侧事实与三条变异实测 → §2d |

### 2b. 三条"不查就会重踩"的环境事实

1. 🔴 **`VK_RAY_FLAG_CULL_BACK_FACING_TRIANGLES = 0x10`，而 `0x1` 是 `FORCE_OPAQUE`。**
   第一版按"枚举从 1 开始数"写 0x1，症状是**剔除完全没发生**——几何本来就是 OPAQUE，强制它不改变
   任何行为，于是**不报错、不出声，只是该被剔掉的那条背面射线照样命中**。位图常量的值必须从权威
   处取，不许按序号推。
   ⚠ 而且本环境的 Vulkan 头文件（vcpkg 357 / 系统 363）**根本不声明 `VkRayFlagsKHR`**——
   `grep RAY_FLAG` 在 `vulkan_core.h` 里零命中。权威值是从 slang 侧实测出来的：写一个把四个
   `RAY_FLAG_*` 常量存进 buffer 的 shader，`spirv-dis` 读操作数 ⟹ `NONE=0 / FORCE_OPAQUE=1 /
   CULL_FRONT=0x20 / CULL_BACK=0x10`。**别再去头文件里找第二遍。**
2. **KHR 设备级入口不经本仓库链接的 `libvulkan.so` 导出**：`vkCreateAccelerationStructureKHR` /
   `vkGetAccelerationStructureBuildSizesKHR` / `vkCmdBuildAccelerationStructuresKHR` /
   `vkGetAccelerationStructureDeviceAddressKHR` 全部 `undefined reference`，必须
   `vkGetDeviceProcAddr` 取（core 1.2 的 `vkGetBufferDeviceAddress` 倒是导出的，所以引擎里那处
   直调没问题）。取到空指针要当场出声，不许留进去段错误。
3. **ray query 路线拿不到 `RAY_TRACING_SHADER` 这个同步阶段**：
   `VUID-VkMemoryBarrier2-dstStageMask-07946` 要求 `rayTracingPipeline` 特性，而拍板⑤ 只开
   ray **query**。ray query 是在**调用它的那个 shader** 里执行的 ⟹ AS 构建结果的可见性 barrier
   要写 `COMPUTE_SHADER` 阶段。这条会咬每一个照抄 pipeline 版示例的人。

顺带量到、刀 2 直接依赖的一条：`vkGetAccelerationStructureDeviceAddressKHR` 返回的地址
**256 对齐**（VUID-11454 对 heap 写路径的要求）⟹ §1 那条"`pAddressRange` 装 AS 设备地址"的
编码形态在本机可用。

### 2c. 刀 2 的实测答案（heap + shader object 通路，2026-10-27）

| 问题 | 实测答案 |
|---|---|
| AS 描述符能不能进 descriptor heap 的槽 | ✅ **能**。`writeResourceDescriptorsEXT` 以 `type = eAccelerationStructureKHR` + `data.pAddressRange = {AS 设备地址, AS 大小}` 写入，shader 经引擎 `makeMappedComputeByBinding` 的映射读到 ⟹ 命中事实与经典 descriptor set 通路**逐字段相同**（TC4 逐条对拍 11 条射线，刀 3b-0 起） |
| 规范那条编码形态对不对 | ✅ 对。`VkResourceDescriptorDataEXT` 这个 union 里确实没有 AS 成员，AS 就吃 `pAddressRange`；`size` 按规范可为 0，本文件给真实大小（规范建议的自我校验形态）。AS 设备地址本机 256 对齐 ⟹ VUID-11454 满足 |
| heap 统一步长装得下吗 | ✅ 本机步长 32B = max(buffer 16, image 32)，AS 描述符 **16B**（per-type 查询实测）。TC6 钉成断言 |
| 槽里的描述符是不是**派发时**读的 | ✅ 是。TC5：同一个 shader object、同一批槽、同一组射线，只把 AS 描述符指向的 TLAS 换成缩减版 ⟹ 读数跟着变，且没有任何一条再报告实例 1 |
| push constant 怎么办 | 必须走 `vkCmdPushDataEXT`（与 descriptor heap 互斥），offset = 0，照 `evssm_shadow` 的先例 |
| device 形态 | 扩展吃 `getDeviceExtensions()`、required 特性吃 `buildRequestedFeatures()`，链尾追加 RT 两条特性 + 三个扩展 ⟹ **12 项扩展下 RT 与 descriptor heap / shader object 共存无冲突**，VVL 零 error |

三条变异（B1 交换槽号 / B2 descriptorSize 翻倍 / B3 抽走 TC5 的因果激励）**全红**，归因干净：
B1/B2 同时红 TC4+TC5，B3 只红 TC5。B4（null AS 描述符）**未做**——可能挂设备，未做隔离。

🔴🔴 **刀 2 顺带抓到一条盖了整刀的漏**：`makeBuffer` 给 buffer 加了 `eShaderDeviceAddress` 用途，
却没给内存分配挂 `VkMemoryAllocateFlagsInfo(VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT)`。VVL 每次绑定
都在喊 `VUID-vkBindBufferMemory-shaderDeviceAddress-03323`，**刀 1 的日志里就有 28 条**，而 doctest
全绿——因为我只看退出码。RADV 照样给了能用的地址，所以这是"能跑但错"：换驱动或换分配器就是空地址。
⟹ **gpu 套件的"绿"= doctest 退出码 0 且日志 `[error]` 行数为 0**，两个都要看。这条已经写进
`test_rt_assembly.cppm` 文件头，且变异工装从本轮起每轮同时数 VVL error 行数。

### 2d. 刀 3b-0 的实测答案（索引化几何，2026-10-27，本机同型号）

**为什么这一刀要做**：引擎的内建几何（cube）是**带索引**的（`AssetTable::addIndexedMesh`），而刀 1
的 BLAS 走的是"无索引 + 48B 交错步长"（glTF 加载期已把索引展开掉）。加速结构真要进引擎，索引化那条
路是必经的，不是可选。这一刀只在测试里量，引擎侧零改动。

先量清三件引擎侧的事实（探针照它们建，不照"通常是 uint16"猜）：

| 事实 | 读数 | 出处（三处互证） |
|---|---|---|
| 索引元素类型 | **`uint32_t`** | 数据源 `rgl/cube.cppm:43` 的 `std::vector<uint32_t> cubeIndices`（36 个索引）；上传按 `sizeof(uint32_t)` 算字节 `rgl/builtin_geometry_impl.cppm:107-108`；消费侧从 `ByteAddressBuffer` 按 `*4` 的**字节**步长 Load `rgl/shaders/cube.mesh.slang:28` |
| 索引 buffer 的 usage | `eShaderDeviceAddress \| eStorageBuffer` —— 索引**不是**光栅管线的顶点输入，而是 mesh shader 自己读、自己 gather 顶点的普通 storage buffer（全仓 `rgl/*.cppm` grep 不到 `eIndexBuffer`） | `rgl/builtin_geometry_impl.cppm:44-45`（顶点与索引共用同一个 `makeGeometryBuffer`）；绑定面 `rgl/shaders/types.slang:19-20`（binding 1 = `indexBuffer`）+ `rgl/shader.cppm:553`（`slotIndex` = binding 1）+ `rgl/shader_registry_impl.cppm:454`（cube 条目回填索引槽） |
| indexed mesh 的 `triangleCount` 口径 | **索引数 / 3**（cube：36 → 12 三角形）。`indexBuffer` / `indexHeapSlot` 是 `std::optional`，模型那两条恒 `nullopt`；`vertexOffset` 对 cube 恒 0、`groupCount` 恒 1 | `rgl/builtin_geometry_impl.cppm:126`、`rgl/asset_table.cppm:206-211`（`addIndexedMesh` 的字段顺序）、`rgl/gltf_loader.cppm:20`（模型侧 `triangleCount = vertices.size() / 3`，同一个"除以 3"口径） |
| 内建几何一共几枚 | **1 枚**（cube）：8 顶点 / 36 索引 / 12 三角形。每个场景至多上传一次（`out.cubeAsset` 已存在就跳过） | `rgl/cube.cppm:18-50`、`rgl/main_assets.cppm:275-282` |

探针侧的读数（`tests/test_rt_assembly.cppm` TC7；4 个不同顶点 + 6 个 `uint32` 索引摆出的两个三角形，
与去索引版的 6 顶点**逐点相同**——索引版的顶点就是去索引版数组的成员，TC7 里当场回读自证）：

| 问题 | 实测答案 |
|---|---|
| 索引化 BLAS 建不建得出来 | ✅ 建得出来，VVL 零 error。索引 buffer 的 usage 必须自己加 `..._ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY`（BLAS 输入的要求，与引擎给它那份 storage buffer 用途无关，是两块 buffer） |
| 命中事实变不变 | ✅ **11 条射线（7 命中 / 4 打空）七个字段逐位相同**：`hitKind` / `instanceIndex` / `geometryIndex` / `primitiveIndex` / `distanceT` / `baryU` / `baryV`（例：#0 两版都是 t=1 prim=0 u=0 v=0.5）。⟹ 索引化**没有**改变 `primitiveIndex` 的语义（仍是"第几个三角形"），也**没有**改变重心坐标的参照顶点（仍按索引顺序 (i0,i1,i2) 展开）⟹ 两版共用同一份 CPU 闭式对拍，不需要各写一套 |
| `geometryIndex` | ✅ 命中态恒 0（一枚 BLAS 一个 geometry），两版都是，已钉成断言 |
| AS 尺寸账 | ✅ 索引化 `as=576B` / `scratch=65848B`，与去索引版**逐字节相同** ⟹ 同三角形数下顶点从 6 减到 4 **不改变** AS 尺寸。⚠ 但别读成"尺寸与几何无关"：C3 变异把三角形数从 2 压到 1，尺寸就掉到 `as=384B` / `scratch=65780B` ⟹ 尺寸跟着**三角形数**走，没被量出来的是顶点数与索引宽度在大网格上的影响 |
| 引擎该不该为 RT 保留去索引展开 | ✅ 这条读数给出的答案是**不该**：索引化不比去索引贵（AS 侧），而去索引展开的代价在顶点 buffer 体积上。真正的取舍是"引擎现在只有内建几何带索引、模型本来就展开了"，与 RT 无关 |

三条变异实测（每条还原后重跑基线全绿，且每轮同时核对 VVL `[error]` 行数为 0）：

| 变异 | 结果 |
|---|---|
| C1 索引数据是 `uint32`、声明成 `VK_INDEX_TYPE_UINT16` | 🔴 红（只红 TC7，16 断言）。第一条红的是"命中数 = 0/11"那条激励断言：按 UINT16 读 6 个索引拿到 `{0,0,1, 0,2,0}`，两个三角形都退化成零面积 ⟹ 全部打空。🔴 **而这枚坏 BLAS 的 `as` / `scratch` 与正确构建逐字节相同、VVL 零 error** ⟹ "建得出来 + 尺寸正常 + 验证层不喊"三条加起来一个都抓不住它，只有命中事实抓得住 |
| C2 索引换成另一个置换 `{0,1,3, 0,3,2}` | 🔴 红（只红 TC7，20 断言）。合并后的 quad 没变、只是两半的分法变了 ⟹ 先红在夹具自证，**判据本体同样红**（7 条逐字段比对 + 闭式侧的实例号 / 三角形号 / 距离 / 重心重建点）。夹具自证故意写成 `CHECK` 不是 `REQUIRE`，就是为了让判据本体有机会一起红 |
| C3 `primitiveCount` 2 → 1 | 🔴 红（只红 TC7，5 断言）。**读数**：打第二个三角形的两条射线（#1 命中实例 0 的三角形 1、#10 命中实例 1 的三角形 1）从命中变**打空**，而不是改命中同一枚 BLAS 的三角形 0；闭式侧的命中与否判据跟着红 2 条、`prim1 > 0` 红 1 条。解释（不是读数）：那两条的 x 落在实例 0 的 quad 之外，而实例 1 的三角形 0 是菱形另一半 |

顺带修掉一条**一直没人看见的诊断缺陷**：doctest 的 `filldata<T*>` 把任何指针按地址打印（只有
`const char[N]` 才按字符串打），所以 `RayCase::what` 这类 `const char*` 成员在 `MESSAGE` / `INFO` 里
输出的是 `0x55…`。本文件的 `INFO` 只在失败时才输出、而它一直是绿的，于是这条藏到了刀 3b-0 第一次给
成功路径加 `MESSAGE` 才露出来。已改 `std::string_view` / `std::string`。

**刀 3b-0 剩下的覆盖缺口**（写出来防"索引化整条路都验过了"这种读法）：`VK_INDEX_TYPE_UINT16` 本身
（引擎不用它）、一枚 BLAS 里多枚 geometry（所以 `geometryIndex` 恒 0 分不开"恒 0"与"驱动没写这个
字段"）、`transformData` 非零、索引与顶点合并在同一块 buffer。逐条见测试文件头「已知不覆盖」。

### 2e. 顺手修掉一条**盖在绿色套件里**的验证层报错（2026-10-27，刀 3b-0 期间发现）

给 gpu 套件数 `[error]` 行数（刀 2 定的那条口径，见 §2c 末）时，rt_asm 是 0，但**跑整个 gpu 套件
有 2 条**，归属 `izb_1c`：

```
vkCreateGraphicsPipelines(): shader [VK_SHADER_STAGE_MESH_BIT_EXT] uses descriptor
[Set 0, Binding 7, variable "params2"] but the VkDescriptorSetLayoutBinding::stageFlags was
VERTEX|TESSELLATION_CONTROL|TESSELLATION_EVALUATION|GEOMETRY|FRAGMENT|COMPUTE
VUID-VkGraphicsPipelineCreateInfo-layout-07988
```

**根因是一行测试代码里的枚举选错**：`tests/test_izb_mask.cppm` 的 set layout 写
`eCompute | eAllGraphics`，而 **`eAllGraphics` 不含 mesh 阶段**（Vulkan 里 `ALL_GRAPHICS` =
vertex / tess 三段 / geometry / fragment，mesh 与 task 是后来加的、被刻意排除在外）。本用例的管线
是 **mesh pipeline**，那个 binding 正是 mesh shader 在读 ⟹ stage 不匹配。

⚠ **一个容易读错的相邻事实**：`PipelineStageFlagBits2::eAllGraphics`（同步用的 stage2）**含**
mesh——`meshlet_cull_service_impl.cppm` 的注释就写着"`eAllGraphics` 含 MeshShaderStage"，那句
**对 stage2 成立、对描述符用的 `ShaderStageFlagBits` 不成立**。两个同名枚举、相反的成员集合，
这条就是踩在这个差别上。

**它为什么能藏这么久**：RADV 对此宽容、照常出图，doctest 全绿 ⟹ 每跑一次日志喊两声没人看。
修法 = 加 `| vk::ShaderStageFlagBits::eMeshEXT`（一个词）。修完 **gpu 套件 57 用例 27230 断言、
VVL error 行数 = 0**。

🔴 **这条修的是"口径能不能用"，不只是那一行**：刀 2 把"绿 = 退出码 0 **且** `[error]` 行数为 0"
写成纪律时，如果套件本身已经有 2 条，那条纪律**当场就是不可执行的**——要么没人再数，要么每个
人都会遇到"这两条是不是我的"这种消耗。所以先把它清到 0，纪律才有牙齿。
**以后往 gpu 套件加用例的人，顺手把这条守住：`--test-suite=gpu` 跑完 `[error]` 必须是 0。**

## 3. 刀 1 的判据设计

**场景**（合成、确定性、零 RNG）：一枚 BLAS = 2 个三角形拼的单位 quad，落在 z = −1 平面，
顶点用**引擎真实的 48B 交错 `ModelVertex`** 布局（Q6 的测试输入）。一枚 TLAS = 该 BLAS 的两个实例：
实例 0 恒等，实例 1 = 平移 (3,0,0) + 缩放 2（Q4 的测试输入）。两个实例的 `instanceCustomIndex` 故意
写成一个与数组下标不同的值（Q3 的分辨器）。

**激励**：一组写死的射线——穿过 quad 内部、穿过两个三角形分界附近（让重心坐标有区分度）、
打空（miss）、只可能命中第二个实例的位置（验 transform）、贴着边打。

**期望值**：CPU 侧独立写一份 Möller–Trumbore（先乘实例变换再求交），与 shader 的命中事实逐条
对拍。两侧**不共享任何常数**（不共享 TMin 之外的量，TMin 写进两侧同一个具名常量并注明是契约）。

**阳性锚点**（改坏必须红；实测结果 → §5 交付清单第 3 行）：

- A1 把实例 1 的变换矩阵按**列主序**摆（= 转置错）→ 必须红。
- A2 把 BLAS 的 `vertex.stride` 从 48 改成 12 → 必须红（证明 Q6 真的吃的是 stride，不是巧合）。
- A3 从 TLAS 里拿掉实例 1 → 命中第二个实例的那几条射线必须变 miss（**因果泄漏恒等式的 RT 版**：
  `rtgi_plan.md` §5 判据 1 的形态在这里先走一遍便宜的）。
- A4 把剔除标志去掉 → 背面那几条必须从 miss 变 hit（证明 Q5 两侧都真的在生效，不是恒命中）。

**门关与纪律**：本刀**不碰引擎**，出厂图逐位不变是**结构性的**（没有新代码进构建路径），所以
不跑截图锚；无设备机器上本用例必须 **FAIL 不 SKIP**（gpu 套件纪律）。

### 3b. 刀 1 自己踩掉的两个坑（不写出来，后来人会把判据改回坏的样子）

两条都是**测试自己的错**，不是后端的错。它们的共同点是：症状像"后端坏了"，真因在判据里。

1. **`memcmp` 把回显字段也比进去了**。第一版 TC2/TC3 用 `memcmp(&a, &b, sizeof(GpuHit)) == 0`
   判"其余射线逐位不变"，而 `GpuHit` 里带着 `echoFlags`（本条用了哪档剔除标志）。两档 dispatch
   之间该字段**本就不同** ⟹ 每条射线都"变了"，"只该影响背面那一条"这半边判据整个失效。而且它是
   以**全红**的方式失效的，很容易被读成"装配彻底坏了"去查后端。⟹ 改成 `sameHitFacts()`，只比
   七个命中事实字段。
2. **TC3 第一版断言写过头**：「拿掉实例 1 之后，原本命中它的射线必须变 miss」。实测第 9 条
   （从 −z 侧朝 +z 打）照样命中——因为它改命中实例 0 了，而那**正是"取次近"的正确行为**。
   ⟹ 判据换成两条各自成立、都不靠我猜的：**(a)** 缩减后场景的命中事实必须等于**那份场景的闭式解**；
   **(b)** 任何射线都不许还报告 `instanceIndex == 1`。（a）管数值正确，（b）管"被删的几何仍在
   贡献命中"这一类泄漏。

教训口径：**"我以为应该怎样"不是判据，"独立第二实现算出什么"才是**。TC3 的 (a) 半边就是把猜测
换成对拍之后，才既没漏掉泄漏、又没把正确行为误判成 bug。

## 4. 刀 2 / 刀 3 的硬性约束（先写下来，免得刀 1 顺手做坏）

- **门关态不启用 RT 扩展**（`rtgi_plan.md` §8）：设备扩展清单现在是 `features.cppm` 里的
  `static const` 单例，required 与 optional 都吃它。要做成"按门追加"是**新机制**——现成先例只有
  实例层的 `headless`（`vkinstance.cppm` 按配置追加 surface 扩展）与编译期的 `RGL_AFTERMATH`。
  🔴 门必须在**创建期**（不建 shader object、不领 heap 槽、不 dispatch），不能是运行时旁路——
  理由同 `ssrEnabled` 的注释：运行时分支挡不住 slang 对源码差异的浮点重排。
- ✅ **`reflection_tool` 认 AS 参数（2026-10-27 刀 3 第一件事，已量，结论是好的）**：拿
  `tests/shaders/rt_hit.comp.slang` 直跑 `reflection_tool compute-access`，产物里
  `{"binding": 0, "param": "g_tlas", "access": "read"}` ⟹ 方向被认成**读**，hazard 判据对这条边
  **不是**盲的。方向来自 Slang 的 `getResourceAccess()`，而它认得 `RaytracingAccelerationStructure`。
  顺带一条既有形态（不是 RT 引入的）：push constant 也会进这张表且 `binding` 与真资源**重号**
  （`g_rayCount` 与 `g_tlas` 都是 0）、`access = "none"`；`cull.comp.slang` 早就这样，
  `none` 既非 readable 也非 writable ⟹ 不参与 hazard 相交，无害。
- **R7 护栏**：新增 `ByteAddressBuffer` 声明即 ERROR，而 RT 的 instance 数组正是"固定 Vulkan 侧
  布局 + 按字节访问"的头号温床 ⟹ 刀 3 想绕开它只有一个办法：**走反射生成物**（样板 =
  `cull_tables.slang` + `cull_tables_schema.lua`），不是加豁免名单。
- **§3.1 那笔 barrier 账本批不付**：刀 1/2 全在测试里自建命令缓冲，刀 3 也只做**启动期一次性**
  dispatch（先例 = `env_prefilter`：自己的 CB + `submitCmdBufferAndWait`）。图外编舞
  （`OffGraphWorkTable` + `offgraph_sync` 边名）是**形式 3** 的账，触发条件写进 `rtgi_plan.md`。

## 4b. 排期改道（2026-10-27，用户裁：先开程序化验证）

跑了一遍资产工具的自检，发现 bistro 现在**进不了 RT**，三条障碍的完整读数在
`docs/rtgi_plan.md` §9，这里只记对本批施工面的直接影响：

| 发现 | 对本批的影响 |
|---|---|
| L0 用的是**每簇 8bit 局部索引 + remap 表**，而 BLAS 要**全局索引** | 刀 3b-i 原本打算"从引擎现有 buffer 直接建 BLAS"——**不成立**，得先有一份 RT 专属的全局索引（≈34MB）。而引擎不需要那份东西，光栅要的就是 8bit + remap |
| 简化是**位置-only**（packer 全默认、没喂 `attribute_protect_mask`，而上游对 `permissive=true` 明确要求它） | 定案：**BLAS 只装 L0**。装简化层等于把糊掉的 UV/法向缝当真值 |
| **82% 三角形 UV 是镜像的**（靠烘好的切线手性在光栅侧兜住） | 命中着色必须与 `model.mesh.slang` **共用同一份**切线空间构造，不能另写一份再对拍 |
| **10 个 MASK 材质**，bistro 全是植物卡片 | RT 打中三角形 ≠ 打中可见表面，镂空照样算遮挡 ⟹ GI 系统性偏暗 |

⟹ **刀 3b 的验证场景从 bistro 换成程序化场景**（引擎内建几何 + 自建的盒与球）。这不是降级：那四条在
程序化场景里全部天然规避（索引按 BLAS 要的形式直接生成、UV 手性自己定自己验、不做 masked 几何），
所以**第一批 GI 判据只在程序化场景上写得出来**。另外两条好消息顺带钉住了方向：资产工具每次
`--verify` 都在守"**L0 三角多重集 = 输入三角多重集，逐位一致**"与"簇不跨 primitive"，前者是
"只装 L0"的语义前提，后者保证一次命中能唯一归到一个材质——**都不是我为 RT 新造的判据**。

⚠ 顺带记一条方法论：刀 3b-0 量的是"索引化 BLAS 技术上跑得通"，答不了"引擎现有的索引能不能直接
喂"。**前者是后者的必要条件，不是充分条件**，而我只量了前者就准备开工。是拿真实资产表跑一遍
`--verify --stats` 才看见"不能"——**以后凡是"从引擎现有 buffer 直接建 X"这类计划，先跑一遍资产
侧的自检，别拿技术可行性冒充数据可用性。**

## 4c. 刀 5：程序化几何生成器（§9.5 排期的第一步，2026-10-27）

`rgl/procedural_geometry.cppm` + `_impl.cppm`（rlbase，纯 CPU 零设备）+ `tests/test_procedural_geometry.cppm`。
它存在的唯一理由是把"程序化"三个字相对于扫描资产的**全部优势**变成可判定的三条性质，每条闭式、
每条对应 §9 的一条资产侧障碍：

| 判据 | 闭式做法 | 对应哪条资产障碍 |
|---|---|---|
| ① 绕序朝外 | 逐三角形 `dot(cross(B−A, C−A), 重心 − 中心) > 0` | 光追开背面剔除后物体不会消失 |
| ② 全局索引 | 索引上界 `< 顶点数` **且** 值域要铺到接近顶点数 | bistro L0 的每簇 8bit 局部索引（§9.1） |
| ③ UV 手性一致 | 逐三角形 UV 有向面积同号 | bistro 82% 镜像（§9.3） |

🔴 **判据 ③ 当场抓到了生成器自己的 bug**：第一版用 `slices` 个顶点 + `j % slices` 回绕，实测
10×16 的球 288 个三角形里 **18 个 UV 手性相反**（接缝列 + 两极带各一）。修法 = 每圈重复一份顶点
（`slices + 1`）让 u 单调，顶点数闭式随之变成 `2 + (stacks−1)×(slices+1)`。**这条不是"测试写了
正好过"，是测试拦下了一个已经写错的实现**——正是本项目要判据的理由。

同时记清判据 ③ 的边界：它钉的是**手性不翻号**，不是"没有接缝"。球面参数化到 UV 方块必然有接缝
（UV 不连续是固有代价），会坏命中着色的是两种手性混在一份网格里。把"没有接缝"写成判据会是错的。

🔴 **阳性锚点用的是本仓自己的已知坏样本**：同一个绕序检查喂给 `rgl/cube.cppm` 的真实索引必须判为
**朝内**（其文件头自述实测 `dot(cross(B−A,C−A),重心) ≡ −0.5`，`test_cube_geometry.cppm` 钉住了）。
一个连已知坏样本都不红的检查就是恒真的。顺带把"若哪天有人翻转 cube 索引"这条也钉住——那会动
光栅结果与截图基线，本条会先喊。

⚠ **cube 的朝内绕序对光追是障碍，不是"当前无害"**：它现在靠 opaque 段 `cullMode = eNone` 豁免，
而光追没有这个豁免（开剔除则从外面看全是背面 ⟹ 物体消失；不开则几何法向朝内 ⟹ GI 用错半球）。
`cube.cppm` 文件头写明翻转索引会动光栅基线、属独立决策 ⟹ **本批不动它**，程序化几何另写一份朝外的。

**六条变异 D1…D6 全红**（每条还原后重跑基线全绿）。⚠ D5 第一版直接把第二支三角形删掉 ⟹ `v3`
未使用 ⟹ 拿到的是 `-Werror=unused-variable` 的 BUILD FAILED 而不是判据红——**本仓第三次踩这个坑**，
已写进测试文件头。另两条工装缺陷也如实记：变异工装的"还原后校验"和"进场校验"都必须**先重建**，
否则跑的是上一轮变异体的旧产物（本轮两个都踩了，症状是"每条变异还原后基线都不绿"的假象）。

## 4d. 解析球判据：一次**停手是对的**的完整记录（刀 6 结案，2026-10-27）

给程序化球加第四条判据（"内接多面体 ⟹ 射线**晚**打中网格，误差随细分收缩"）时，实测与几何定理
**两处相反**，于是撤掉判据、把现象留下，**没有为了让它绿而放宽断言**。本轮定性完毕：
**几何从头到尾都是对的**，两条根因全在判据自己这边。

当时的读数（r=1，从 (b,0,3) 沿 −Z 打，误差 = `t_analytic − t_mesh` 取若干 b 的最大值）：
4×6 → 0.0858，8×12 → 0.1384，16×24 → 0.1541，32×48 → **0.1577**（单调**增大**并收敛到非零值）。

### 两条根因

1. **解析式漏了 `b` 的平方**：写成 `√(r² − b)` 而非 `√(r² − b²)`。它比正确值偏大，于是
   - 读数变成"网格比球面**更早**被打中"——与"内接 ⟹ 更晚"的定理直接冲突；
   - 误差随细分**增大**并收敛到 `max_b[√(r²−b²) − √(r²−b)] ≈ 0.159`（在 b=0.5 取到）。
     **那个常数与细分无关**，所以曲线看起来像"一个系统性偏移"，非常像真现象——这正是它能骗过我的原因。
   用 Python 独立复现错式，4×6 给出 **0.085786**，与当时 C++ 报的 0.0858 对上 ⟹ 铁证。
2. **改对之后没有重建就运行**，跑的还是错式的旧产物 ⟹ 源码看起来是对的，读数与源码对不上。
   （同一类错在本仓已是第二次：变异工装早就因此强制"进场先重建"。判据源码改完**先确认产物比源码新**
   再看读数——这条写不出机器判据，只能靠纪律，故在此留名。）

### 结案读数（正确解析式 + 一般位置取样，C++ float32 与 Python float64 两套实现互验到 6 位有效数字）

| stacks × slices | 最差误差 `t_mesh − t_analytic` | 误差 × stacks² |
|---|---|---|
| 4 × 6 | 0.465637 | 7.45 |
| 8 × 12 | 0.0694746 | 4.45 |
| 16 × 24 | 0.0216017 | 5.53 |
| 32 × 48 | 0.00402662 | 4.12 |
| 64 × 96 | 0.00092175 | 3.78 |

`t_mesh ≥ t_analytic` 在**每条射线、每级细分**成立（违反内接 0 次），误差 4 次折半共降 **505 倍**
（二阶收敛；一阶只会降 16 倍 ⟹ 判据阈值取 50 倍，一阶红、二阶绿且留余量）。

### 判据 ④ 最终立了四条（`tests/test_procedural_geometry.cppm`）

| 条 | 内容 | 期望值出处 |
|---|---|---|
| ④a | **解析式自检锚点**：b=0.6 → t=2.2、b=0.8 → t=2.4（3-4-5 直角三角形，精确值） | 闭式 |
| ④b | **内接的定义**：逐顶点 `\|p\| = r` **且**逐三角形重心 `\|c\| < r` | 凸集性质 |
| ④c | `t_mesh ≥ t_analytic` + 误差严格下降 + 折半 4 次降 >50 倍；护栏：必命中 / 前侧 / 命中点在闭球内 / **交点数成偶数** | 解析球 |
| ④d | 接缝两侧顶点**逐位相同**（UV 仍不同） | 位比较 |

🔴 **④b 是本轮补上的关键一环**：它是 ④c 那条定理的**前提**，而第一版只钉了"顶点在球面上"、
**没钉重心**。"内接"这件事在没被量过之前，和"我以为它是内接的"没有区别——定理的前提没验证过，
定理的结论与实测冲突时就无法归因（这正是当时卡住的结构性原因，不只是公式写错）。

🔴 **④c 的"交点数成偶数"是全部判据里最硬的一条**：闭曲面被射线穿过，进一次必出一次 ⟹ 偶数。
"近侧命中被丢掉、只剩远侧"会让它变**奇**，而误差读数对此毫无反应——实测 16×24 打 b=0.2 报过
误差 +1.959，那正是远侧深度 `3 + √(r²−b²)` 减去解析近侧值，一个看起来很正常的数。它同时也是
GI 侧最硬的前提：**有洞的网格直接漏光**，画质上表现为几条亮线，很容易被当成噪声放掉。

### 顺带修掉一个**真的**缺陷：接缝 1e-7 裂缝

复制接缝顶点是为了让 UV 单调（判据 ③），但位置若按 φ = 2π **重算**，float 的
`sin(2π) ≈ −8.7e-8 ≠ 0` ⟹ 接缝两侧顶点差 1e-7。光栅看不出来，光追里射线打在缝上两侧都不命中
⟹ **一条裂缝，GI 沿接缝漏光**。修法 = **位置取模、UV 不取模**（两者故意不同源）。
量出来的旁证：`边只属 1 个三角形 = 2×stacks 条`（接缝列 + 两极带各 2 条），这是索引意义上的
不封闭；位置逐位相同之后几何上封闭，④c 的奇偶判据在全部 25 条射线 × 5 级上成立。

### 变异 E1…E6（含**两条如实的负结果**）

E1 解析式漏平方（**复现本轮真错**）→ 🔴 红（④a 锚点先红）｜E2 顶点外推 0.2% → 🔴 红｜
E3 接缝不取模 → 🔴 红（④d）｜E5 纬度除数写死 → 🔴 红（严格下降）｜E6′ 顶盖开洞 → 🔴 红（`paired`）

- 🟡 **E4（取样退回 y=0 对称面）第一版是绿的** ⟹ "命中必须前侧"与"命中点必须在闭球内"两条护栏
  **未被证明有牙**（float32 下没真的丢命中）。加上交点奇偶后重跑 E4′ → 🔴 红。
  ⟹ 对退化取样的真实防线是"取样选在一般位置"（设计选择，不是被检查的性质）＋奇偶判据。
  两条护栏保留但**别当防线读**。
- 🟡 **E6（按下标 `tri == 3` 跳过一枚三角形）是绿的** ⟹ 不是没牙，是**那枚三角形不在任何采样
  射线上**。换成按几何位置在顶盖开洞（E6′）立刻红。⟹ **"变异没被打到" ≠ "判据无效"，先查变异
  是否落在采样集合上**——与 D5 的"BUILD FAILED 不是判据红"是同一类读数误读的两个方向。
- ⚠ E5 刻意**不动循环边界**：改边界会改变顶点数而索引仍按 `slices+1` 算 ⟹ 测试里越界读，拿到的
  是崩溃而不是判据红。变异要打在**想打的那个性**上。

### 为什么"停手"这一步是这笔账的全部价值

定理与实测冲突时，要么定理用错了，要么被测码或判据有 bug。**两种都值钱，但必须先分清**。
当时如果把 `≥` 改成 `≤`、或把"单调收缩"改成"收敛到某值"，两分钟就能交差，而换来的是：
一条方向反了的判据 + 一个 1e-7 裂缝没被发现 + "期望值需要锚点"这条教训永远学不到。
**"我以为应该怎样"不是判据；但"实测与定理冲突"也不是把定理改掉的许可。**


## 4f. 5b 的开工 brief（2026-10-27 夜做完的设计核查，逐条带出处）

5b（引擎模块 + 启动期真建 AS）是本批最后一格。今晚没开工它，但把它**卡住的三个设计问题**查清了；
下面每条都是本机头文件/规范/源码实测，不是推测——明天直接从"写代码"开始，不必再查一遍。

1. 🔴 **几何 buffer 必须补 usage 位，这条有 VUID**。`VUID-vkCmdBuildAccelerationStructuresKHR-geometry-03673`
   （出处 `Vulkan-Docs/chapters/commonvalidity/build_acceleration_structure_device_common.adoc:29-36`）：
   `triangles.vertexData` / `indexData` / `transformData` / `aabbs.data` / `instances.data`
   **的来源 buffer 必须带 `VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR`**。
   而 `builtin_geometry_impl.cppm:44` 的 `makeGeometryBuffer` 只给 `eShaderDeviceAddress | eStorageBuffer`
   ⟹ **不能直接把引擎几何 buffer 喂给 BLAS**。（夹具头注释早就记了这条，本轮补上了 VUID 号。）
   改法：`makeGeometryBuffer` 在门开时多挂这个位——它是 buffer usage，不是设备特性，门关时不出现。
2. ✅ **入口点不必手写 PFN 表**（与刀 1 的环境事实②不冲突，那条说的是"不经 loader 导出"，
   而 hpp dispatcher 正是解决办法）：vcpkg 头**声明了** AS——`vulkan_core.h` 有
   `vkCreateAccelerationStructureKHR`，`vulkan_raii.hpp` 有 `createAccelerationStructureKHR`（4 处）。
   ⟹ 走 `vk::raii::Device` 的方法即可，现例 = `texture_upload_impl.cppm` 的
   `dev.writeResourceDescriptorsEXT(...)`（其注释原话："loader 不导出该设备级扩展符号，只能走
   hpp dispatcher"）。⚠ **但 `VkRayFlagsKHR` 确实没声明**（本轮再 grep `vulkan_core.h` 零命中）
   ⟹ ray flags 仍只能用 slang 侧实测的数值（`CULL_BACK = 0x10`，见 §2b 环境事实①）。
3. ⚠ **枚举名是 `eBottomLevel`，不是 `eBottomLevelKHR`**（`vulkan_enums.hpp:7460`）。照 C 名加后缀
   会编不过——而这是那种会浪费一轮 4 分钟构建编译周期的错。
4. **分层归属**：`builtin_geometry` 在 `RGL_SCENE_MODULE_SOURCES`；新的 AS 装配模块要 VkDevice
   ⟹ 属 **rlgfx**（`RGL_GFX_MODULE_SOURCES`），rlscene 的 builtin_geometry 向下 import 它。
   归属完整性闸门会在 configure 期点名漏登记。
5. **`rtgiOn` 目前是 `DeviceContext` 私有成员、无公开读法**。§6b 写过"别为测试加 getter（那是
   预留接口，加了就是死代码）"——**现在前提变了**：5b 有两个真消费者（几何 buffer 要不要挂 usage
   位、启动期要不要建 AS），所以 `rtgiEnabled()` 是被判据要求加的，不是预留。
6. **启动期一次性提交**有现成件：命令缓冲从 `device.getGraphicsCommandPool()` 分配，提交走
   `vulkan_utils::submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), ...)`
   （现例 `texture_upload_impl.cppm:229`，其上一行注释指向机制文档）。
7. **barrier 的 dst 阶段不能写 `RAY_TRACING_SHADER_BIT_KHR`**（`VUID-VkMemoryBarrier2-dstStageMask-07946`
   要 `rayTracingPipeline` 特性，本路线只开 ray **query**）⟹ 写 `COMPUTE_SHADER`。
8. **显存账按构建次数记，不按 AS 个数**：本机 2 三角形的 BLAS `as=576B` 而 **`scratch=65848B`**，
   且 scratch 每次构建都要（§2 读数）。
9. **可以省掉的一步**：TC8 已证退化三角形不产生交叠（规范保证）⟹ **装配路径不需要过滤退化三角形**。
   但近退化薄片不在豁免内，那条留给 GI 侧法向求交口径。
10. **验收口径不变**：第一条必须是"门开态真建出一枚 AS，建不出来就红"（焊死 §6b 的 M3），
    门关态三枚截图锚逐位不变。

## 5. 交付清单（本批收账口径）

| # | 交付 | 写在哪 | 状态 |
|---|---|---|---|
| 1 | 刀 1 探针（BLAS/TLAS 装配 + ray query 命中事实 vs CPU 闭式） | `tests/test_rt_assembly.cppm` + `tests/shaders/rt_hit.comp.slang` | ✅ 3 用例 419 断言全绿 |
| 2 | Q1…Q7 的实测答案（含"错了也可能看着对"那三条的实际约定） | 本文件 §2 / §2b + 测试文件头 | ✅ **Q1…Q7 全部有答案**（Q7 由 TC8 收，8 用例 27319 断言、VVL 零 error；变异 F1/F2/F3 全红） |
| 3 | 五条阳性锚点变异实测（A1 转置 / A2 步长 / A3 忽略 flags / A4 该删的没删 / A5 参考实现不乘变换） | 测试文件头的变异声明块 | ✅ **五条全红** |
| 4 | 刀 2：heap + shader object 通路（引擎真正形态） | 同测试文件 TC4/TC5/TC6 | ✅ 6 用例 823 断言、VVL 零 error、三条变异（B1/B2/B3）全红 |
| 5a | **创建期门**（配置 → 设备形态，门关不启用任何 RT 扩展） | `features.cppm` `rtgiSupported` + `vkdevice.cppm` `rtgiOn` + `runtime.lua rtgi.enabled` | ✅ 门关三锚逐位不变；门开 20 扩展（含 3 条 RT）errors=0 |
| 5b | 引擎模块 + 启动期真建 BLAS（**M3 由此焊死**）。反射登记本刀**不需要**：不新增 shader，而 `reflection_tool` 认 AS 参数这件事早在刀 3 第一件事就量过（→ §4）。🔴 验证场景 = 程序化场景，不是 bistro（→ §4b） | `rgl/rt_assembly.cppm` + `_impl.cppm`（rlgfx，pImpl 薄接口）+ `main_impl.cppm::buildSceneBlas` | ✅ **门开态 1591 条 BLAS 真建出来、VVL errors=0**；门关态零 BLAS 零分配、三枚截图锚各连跑两次逐位命中。**M3 变异亲验**：把 AS 特性位改成 FALSE ⟹ 冒烟 `FAIL errors=60`（40 条 `accelerationStructure feature was not enabled`），还原后复绿——这条缺口从「单测绿 + 冒烟绿」变成会红。⚠ **实测代价（重要，影响批 2 的取舍）**：AS backing **471 MiB**（≈ 顶点数据 448 MB 的 105%，`PREFER_FAST_TRACE`）/ scratch 峰值 9.98 MiB / 整段 **315 ms** ⟹ **开 RT 约等于把几何显存翻倍** |
| 6 | 顺带修 heap 步长 → **改为「有判据、暂不改」**：本机 AS 16B ≤ 步长 32B，公式现在没错；字段名归错的订正见 §1 | 判据 = `tests/test_rt_assembly.cppm` TC6 | ✅ 订正完毕，不动公式 |
| 7 | 顺带修：`gltf_loader.cppm:18` / `model.mesh.slang:14` 的"packed 32B"过期注释 | 两处就地改 | ✅ 权威值 = **48B**（`model_schema.lua` vertexLayouts：position@0/normal@12/uv@24/tangent@32，生成物 `static_assert(sizeof(ModelVertex) == 48)` 守着）。⚠ 改 `.slang` 注释会触发反射 SHA1 护栏 FATAL ⟹ 必须 `just reflect`（只有清单变，产物不变） |
| 8 | 刀 3b-0：索引化几何那条路（引擎内建 cube 同型：`uint32` 索引 + 48B 交错顶点） | 同测试文件 TC7 + 本文件 §2d | ✅ 出厂态 7 用例 1355 断言、VVL 零 error；三条变异（C1 索引宽度声明错 / C2 索引置换 / C3 少建一个三角形）全红且**只红 TC7**。射线集从 10 条增到 11 条（新增那条打"实例 1 的第二个三角形"，原来 6 个命中里 `primitiveIndex == 1` 只有 1 条、实例 1 的第二个三角形一次都没打到），故上面 1 / 4 两行的 419 与 823 是各自收账时的读数，不是当前值 |

## 4e. 一个**会反复咬门禁**的 clang 崩溃（已定性到 LLVM 中端，附复现与缓解读数）

`just gates` 第 2 步（`just test`）编译测试模块时 clang 22.1.8 **前端崩溃**（`exit code 139` =
SIGSEGV，另见 `135` = SIGABRT）。本机已撞 **3 次**：`test_camera_absolute_domain.cppm` 一次、
`test_render_origin.cppm` 两次。

### 定性（三次实验，逐条可复跑）

1. **不是这份源码上的确定性 bug**：clang 崩溃时会落盘复现材料（`/tmp/<文件>-<哈希>.cppm` 预处理源
   + `.sh` 重放脚本）。第 1、2 次撞后各拿那份**逐字节相同**的输入按原始 `-cc1` 命令单独重放
   ⟹ **各 3 次全部通过**。当时据此判"并发下的状态问题"。
2. 🔴 **第 3 次把这个结论推翻了**：同一手法重放第 3 次的输入，**单独跑就炸**——三次跑出
   `通过 / SIGABRT / SIGSEGV` 三种结果，而**没有任何并发**、输入逐字节相同。
   ⟹ 不是竞争。栈顶两次分别停在 `Running pass "rpo-function-attrs"`（优化器）与 `Code generation`，
   **同输入每次崩在别的 pass** ⟹ 编译器内部状态不确定（未初始化内存那一类），不是某个 pass 的
   确定性缺陷。
3. **缓解档实测**（同一输入各跑 3 次）：`-O2` 崩 1/3、`-O1` 崩 0/3、`-O0` 崩 0/3。
   ⚠ 样本极小，只能说"与优化器 bug 一致"，**不能说降档能治好**。

### 处置口径（已被本轮验证有效）

- 🔴 **门禁红了先分形态**：`139`/`135` 是**工具崩了**，不是"编不过"，更不是"判据红"——只有最后
  一种说明代码有问题（同族读数纪律：D5 的 BUILD FAILED、E6 的变异没落在采样集合上）。
- **重跑一次再判定**。本轮第 3 次撞后重跑 `just test` 单独 RC=0、204803 断言全过，三枚截图锚随后
  逐位命中 ⟹ 崩溃与改动无关。
- ⚠ 子 agent 曾自陈"可能是我并发跑了两个 ninja 才造出这个崩溃"——**该归因不成立**：第 3 次是在
  完全没有并发的情况下撞的，且单独重放也炸。别把工具链问题接成自己的操作问题（那会导向错误的
  规避动作，比如强制串行构建）。

### 尚未做（明确挂着，不在本批）

**没有**给该 TU 降优化档、**没有**拆文件。为一个编译器崩溃改动构建形态，日后会顺手盖掉真问题；
且"哪个 TU 会崩"本身在漂（已见两个文件）。要收口得先回答"换 clang 版本是否消失"——
登记为独立债（见 `docs/还债总账.md`），不在 RTGI 批内。

## 4f. 5b 的开工 brief（2026-10-27 夜做完的设计核查，逐条带出处）

5b（引擎模块 + 启动期真建 AS）是本批最后一格。今晚没开工它，但把它**卡住的三个设计问题**查清了；
下面每条都是本机头文件/规范/源码实测，不是推测——明天直接从"写代码"开始，不必再查一遍。

1. 🔴 **几何 buffer 必须补 usage 位，这条有 VUID**。`VUID-vkCmdBuildAccelerationStructuresKHR-geometry-03673`
   （出处 `Vulkan-Docs/chapters/commonvalidity/build_acceleration_structure_device_common.adoc:29-36`）：
   `triangles.vertexData` / `indexData` / `transformData` / `aabbs.data` / `instances.data`
   **的来源 buffer 必须带 `VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR`**。
   而 `builtin_geometry_impl.cppm:44` 的 `makeGeometryBuffer` 只给 `eShaderDeviceAddress | eStorageBuffer`
   ⟹ **不能直接把引擎几何 buffer 喂给 BLAS**。（夹具头注释早就记了这条，本轮补上了 VUID 号。）
   改法：`makeGeometryBuffer` 在门开时多挂这个位——它是 buffer usage，不是设备特性，门关时不出现。
2. ✅ **入口点不必手写 PFN 表**（与刀 1 的环境事实②不冲突，那条说的是"不经 loader 导出"，
   而 hpp dispatcher 正是解决办法）：vcpkg 头**声明了** AS——`vulkan_core.h` 有
   `vkCreateAccelerationStructureKHR`，`vulkan_raii.hpp` 有 `createAccelerationStructureKHR`（4 处）。
   ⟹ 走 `vk::raii::Device` 的方法即可，现例 = `texture_upload_impl.cppm` 的
   `dev.writeResourceDescriptorsEXT(...)`（其注释原话："loader 不导出该设备级扩展符号，只能走
   hpp dispatcher"）。⚠ **但 `VkRayFlagsKHR` 确实没声明**（本轮再 grep `vulkan_core.h` 零命中）
   ⟹ ray flags 仍只能用 slang 侧实测的数值（`CULL_BACK = 0x10`，见 §2b 环境事实①）。
3. ⚠ **枚举名是 `eBottomLevel`，不是 `eBottomLevelKHR`**（`vulkan_enums.hpp:7460`）。照 C 名加后缀
   会编不过——而这是那种会浪费一轮 4 分钟构建编译周期的错。
4. **分层归属**：`builtin_geometry` 在 `RGL_SCENE_MODULE_SOURCES`；新的 AS 装配模块要 VkDevice
   ⟹ 属 **rlgfx**（`RGL_GFX_MODULE_SOURCES`），rlscene 的 builtin_geometry 向下 import 它。
   归属完整性闸门会在 configure 期点名漏登记。
5. **`rtgiOn` 目前是 `DeviceContext` 私有成员、无公开读法**。§6b 写过"别为测试加 getter（那是
   预留接口，加了就是死代码）"——**现在前提变了**：5b 有两个真消费者（几何 buffer 要不要挂 usage
   位、启动期要不要建 AS），所以 `rtgiEnabled()` 是被判据要求加的，不是预留。
6. **启动期一次性提交**有现成件：命令缓冲从 `device.getGraphicsCommandPool()` 分配，提交走
   `vulkan_utils::submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), ...)`
   （现例 `texture_upload_impl.cppm:229`，其上一行注释指向机制文档）。
7. **barrier 的 dst 阶段不能写 `RAY_TRACING_SHADER_BIT_KHR`**（`VUID-VkMemoryBarrier2-dstStageMask-07946`
   要 `rayTracingPipeline` 特性，本路线只开 ray **query**）⟹ 写 `COMPUTE_SHADER`。
8. **显存账按构建次数记，不按 AS 个数**：本机 2 三角形的 BLAS `as=576B` 而 **`scratch=65848B`**，
   且 scratch 每次构建都要（§2 读数）。
9. **可以省掉的一步**：TC8 已证退化三角形不产生交叠（规范保证）⟹ **装配路径不需要过滤退化三角形**。
   但近退化薄片不在豁免内，那条留给 GI 侧法向求交口径。
10. **验收口径不变**：第一条必须是"门开态真建出一枚 AS，建不出来就红"（焊死 §6b 的 M3），
    门关态三枚截图锚逐位不变。

## 5. 交付清单（本批收账口径）

| # | 交付 | 写在哪 | 状态 |
|---|---|---|---|
| 1 | 刀 1 探针（BLAS/TLAS 装配 + ray query 命中事实 vs CPU 闭式） | `tests/test_rt_assembly.cppm` + `tests/shaders/rt_hit.comp.slang` | ✅ 3 用例 419 断言全绿 |
| 2 | Q1…Q7 的实测答案（含"错了也可能看着对"那三条的实际约定） | 本文件 §2 / §2b + 测试文件头 | ✅ **Q1…Q7 全部有答案**（Q7 由 TC8 收，8 用例 27319 断言、VVL 零 error；变异 F1/F2/F3 全红） |
| 3 | 五条阳性锚点变异实测（A1 转置 / A2 步长 / A3 忽略 flags / A4 该删的没删 / A5 参考实现不乘变换） | 测试文件头的变异声明块 | ✅ **五条全红** |
| 4 | 刀 2：heap + shader object 通路（引擎真正形态） | 同测试文件 TC4/TC5/TC6 | ✅ 6 用例 823 断言、VVL 零 error、三条变异（B1/B2/B3）全红 |
| 5a | **创建期门**（配置 → 设备形态，门关不启用任何 RT 扩展） | `features.cppm` `rtgiSupported` + `vkdevice.cppm` `rtgiOn` + `runtime.lua rtgi.enabled` | ✅ 门关三锚逐位不变；门开 20 扩展（含 3 条 RT）errors=0 |
| 5b | 引擎模块 + 反射登记（真正建 AS、跑启动期 dispatch）。🔴 **验证场景 = 程序化场景，不是 bistro**（→ §4b） | 新增 rlgfx 层模块（名字待定） | ⬜ |
| 6 | 顺带修 heap 步长 → **改为「有判据、暂不改」**：本机 AS 16B ≤ 步长 32B，公式现在没错；字段名归错的订正见 §1 | 判据 = `tests/test_rt_assembly.cppm` TC6 | ✅ 订正完毕，不动公式 |
| 7 | 顺带修：`gltf_loader.cppm:18` / `model.mesh.slang:14` 的"packed 32B"过期注释 | 两处就地改 | ✅ 权威值 = **48B**（`model_schema.lua` vertexLayouts：position@0/normal@12/uv@24/tangent@32，生成物 `static_assert(sizeof(ModelVertex) == 48)` 守着）。⚠ 改 `.slang` 注释会触发反射 SHA1 护栏 FATAL ⟹ 必须 `just reflect`（只有清单变，产物不变） |
| 8 | 刀 3b-0：索引化几何那条路（引擎内建 cube 同型：`uint32` 索引 + 48B 交错顶点） | 同测试文件 TC7 + 本文件 §2d | ✅ 出厂态 7 用例 1355 断言、VVL 零 error；三条变异（C1 索引宽度声明错 / C2 索引置换 / C3 少建一个三角形）全红且**只红 TC7**。射线集从 10 条增到 11 条（新增那条打"实例 1 的第二个三角形"，原来 6 个命中里 `primitiveIndex == 1` 只有 1 条、实例 1 的第二个三角形一次都没打到），故上面 1 / 4 两行的 419 与 823 是各自收账时的读数，不是当前值 |

## 4e. 一条**与代码无关**的门禁假红（记下来免得下次重新查）

`just gates` 第 2 步（`just test`）编译 `tests/test_camera_absolute_domain.cppm` 时
**clang 22.1.8 前端 SIGSEGV**（`clang frontend command failed with exit code 139`），
而同一条命令重跑**直接通过**（`cmake --build --target rgl_tests -j 8` RC=0，零 error）。

- 当时的情形：第 1 步 `just build` 已 ok，改动只有两处注释 + 反射清单（`just reflect` 重写过
  生成物 mtime ⟹ 测试目标全量重编）。内存 24G 可用，不是 OOM。
- **`139` 是崩溃，不是判据红，也不是编译错误**。本仓已有两条同族的读数纪律（D5 的
  "BUILD FAILED 不是判据红"、E6 的"变异没落在采样集合上"），这是第三条：**门禁红先分清
  "工具崩了 / 编不过 / 判据红"三种形态**，只有最后一种说明代码有问题。
- 处置：**重跑一次再判定**。重跑绿了就按环境抖动记，不去改与它无关的代码；重跑仍红才当真。
- 🔴 **第二次撞到了（2026-10-27 22:48，换文件：`test_render_origin.cppm`），并且当场做了定性实验**：
  clang 崩溃时会把复现材料落盘（`/tmp/<文件>-<哈希>.cppm` 预处理源 + `.sh` 重放脚本）。拿那份
  **逐字节相同的预处理源码**、按 `.sh` 里的原始 `-cc1` 命令（含全部 `-fmodule-file=` 与
  `-fmodules-reduced-bmi`）**单独重放三次 ⟹ 三次全部 RC=0、零崩溃**。
  ⟹ **收窄结论：这不是这份源码上的确定性 clang bug，是并发构建下的状态问题**（怀疑方向：并行
  写/读 BMI、或同条命令里 `just build` 紧接 `just test` 的文件 IO 竞态——2026-10-25 那条
  "锚复现要连跑两次"的异常读数也发生在同类场景，两次异常都出现在**一条命令里紧接的重建**附近）。
- ⚠ 仍**未定位到机制**。下一步（若再撞第三次）：把测试目标在 `-j 16` 下反复重建成千次量级去逼它，
  逼出来再对 `-j 1` 做对照——**能靠降并行消除就是竞争**，否则再查内存。现在没做是因为
  一次全量测试目标重建 4~8 分钟，性价比低于继续推进本批。
- ⟹ 处置口径不变且**已被验证有效**：重跑一次再判定（本轮重跑 `just test` 单独跑 RC=0、
  204803 断言全过，三枚截图锚随后逐位命中）。

## 6. 刀 3a（创建期门）的实测与一条**没堵上的口子**（2026-10-27）

门走的是"配置门 × 能力探测 → 单一决策函数 → 扩展启用与特性链接同源消费"这条既有路
（样板 = `presentTimingSupported` 的整组门 + `deriveDeviceFaultSupport` 的"门控决定只写一处"）。
判定条件唯一住在 `features.cppm::rtgiSupported(wanted, opt)`，`vkdevice.cppm` 的 `rtgiOn` 与
`getDeviceExtensions` 都吃它。

**实测**（本机 8060S / RADV STRIX_HALO）：

| 态 | 启动日志 | 扩展数 | RT 扩展条数 | 画面 |
|---|---|---|---|---|
| 门关（出厂默认） | `wanted=false … -> enabled=false` | 17 | **0** | 三枚截图锚各连跑两次**逐位命中**登记值 |
| 门开 | `wanted=true … -> enabled=true` | 20 | 3 | `errors=0 warnings=0`，p50/p95 与门关相同（本批门只到设备形态，图里没有 RT pass） |

三态可分（`wanted=false` / `wanted=true enabled=false` / `enabled=true`）恒打一行日志——少了它，
"日志里没有 RT 扩展"会被读成"启用了但没用到"。

### 6b. 一条**冒烟和单测都抓不到**的分叉（登记为缺口，刀 3b 顺手堵）

三条变异实测（每条还原后重跑基线全绿）：

| 变异 | 单测 | 冒烟 |
|---|---|---|
| M1 三条扩展不 push、特性结构照链 | 🔴 红（3 断言） | — |
| M2 `rtgiSupported` 删掉 `&& opt.rayQuery` | 🔴 红（4 断言，真值表） | — |
| **M3 三条扩展照 push、特性结构不链** | 🟢 **绿** | 🟢 **绿**（errors=0） |

M1/M2 由 `tests/test_features_gates.cppm` 新增的两条用例兜住（16 组合真值表 + 三扩展整组
正/反/缺一三查）。**M3 谁都抓不到**，原因是结构性的：链接动作在 `DeviceContext::createDevice`
这个私有静态函数体内，导出面上没有"这个 device 启用了哪些特性结构"的可查路径；而 VVL 在
`vkCreateDevice` 上**没有**"pNext 里缺某扩展的 feature 结构"这条检查（实测：启扩展不链结构，
零报错，RADV 直接把特性当 FALSE）。

⟹ **别把 M3 读成"反正没人用所以无害"**：它的案发形态是"设备声明了 RT 扩展、而
`accelerationStructure` 特性为 FALSE"，那时第一次真正调 AS 构建入口才炸
（`VUID-vkCmdBuildAccelerationStructuresKHR-accelerationStructure-08923`：该 feature must be
enabled —— 出处 `Vulkan-Docs/chapters/accelstructures.adoc:476`，本机规范克隆已核），
离改坏的那一行已经隔了一个模块。**堵法 = 刀 3b 的第一条验收**：门开态真建一枚 AS，建不出来就红。这样"扩展启用"与
"特性链接"被一次真实调用焊在一起，不需要给 `DeviceContext` 加一个只为测试存在的 getter
（那是要判据才加的预留接口，加了就是死代码）。

### 6c. 门关态"零新增 Vulkan 调用"这条验收**没做到字面为零**（如实记）

能力探测走的是 `features_config.json` 的单一声明点机制，门关时 `queryOptionalFeatures` 仍会多打
3 次 `vkEnumerateDeviceExtensionProperties` + 2 次 `vkGetPhysicalDeviceFeatures2`（物理设备查询，
发生在 `vkCreateDevice` **之前**，与 presentTiming 等每一条既有 optional 位同价）。
**设备本身**零 RT 扩展、零 RT 特性结构——这条验收的真正口径（设备形态与"RT 代码不存在"相同）
成立；要连探测也省掉，得把配置门穿进生成的 `queryOptionalFeatures`，那是设计改动，本批没做。
| 9 | 刀 5：程序化几何生成器（盒 / UV 球）+ 三条光追依赖性质的闭式判据 | `rgl/procedural_geometry.cppm` + `tests/test_procedural_geometry.cppm` | ✅ 9 用例 999 断言全绿；六条变异 D1…D6 全红；判据 ③ 抓到生成器自己的接缝翻号 bug（18/288） |
| 9b | 刀 6b：Q7 退化三角形（TC8，纯增量，未碰 TC1…TC7 夹具） | `tests/test_rt_assembly.cppm` TC8 | ✅ 0/4 命中 + 规范保证 + 近退化不豁免这条反向结论；变异 F1/F2/F3 全红，并记下一条方法学：**变异红了要读是哪一行红**（F1/F2 撞在前提自检上，主判据的活性靠 F3 单独证） |
| 10 | 刀 6：解析球判据（内接 + 封闭）+ 结案 §4d 悬案 + 修掉接缝 1e-7 裂缝 | `tests/test_procedural_geometry.cppm` 判据 ④a…④d + `rgl/procedural_geometry_impl.cppm` 接缝焊接 | ✅ 13 用例 1288 断言全绿；C++/Python 两套实现互验到 6 位有效数字；两条根因定性（解析式漏平方 + 改了没重建）；变异 E1…E6 含**两条如实负结果**（E4 首版绿 ⟹ 护栏未被证明有牙；E6 绿 ⟹ 变异不在采样射线上） |
