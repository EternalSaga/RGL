module;
/**
 * test_rt_assembly —— [gpu] RTGI 批 1：加速结构装配 + ray query 命中事实（Q1…Q8 的读数）
 *
 * 同一个文件按刀累加：刀 1 = BLAS/TLAS 装配与命中事实（TC1…TC3）、刀 2 = descriptor heap +
 * shader object 那条引擎真正要用的绑定通路（TC4…TC6）、刀 4 = **索引化几何**那条路（TC7）。
 * 引擎侧零改动，全部判据住在本文件与 `tests/shaders/rt_hit.comp.slang`。
 *
 * ## 为什么这条测试先于任何引擎 RT 代码存在
 *
 * `docs/rtgi_plan.md` §8 把 ray query 定为三形式统一原语，整个阶梯 1→3→2 全压在这条路上。而仓库
 * 里此前关于它的**全部**证据只有一条：slang 能把它编成 SPIR-V（`tools/rt_probe/`）。至于"这台机器
 * 的驱动 + 这个引擎的 device 形态，能不能真建出加速结构并打到正确的三角形"——**没有任何读数**。
 * `docs/mdi_plan.md` P7 那句"设备能力实测 accelerationStructure / rayQuery 全 true"，本轮查过：
 * 出处是 `vulkaninfo --json` 落盘的快照，**引擎代码里零处查过这两个 bool**。
 *
 * 🔴 能力位为 true 与"装配路径跑得通"是两件事。后者要的是：AS 构建的 scratch / usage 位 / 对齐、
 * 3×4 行主序变换、instanceIndex 语义、背面剔除与绕序的约定——**其中三条属于"错了也可能看着像
 * 对的"**（转置错、下标语义错、绕序反，都可能仍然命中某个三角形，只是不是该命中的那个）。所以
 * 判据不许只断言"命中了"，必须逐条比对 instanceIndex / primitiveIndex / distance / barycentrics。
 *
 * ## 为什么本文件自己建 device（不用夹具那个）
 *
 * 夹具 `testing::gpu::Fixture` 用的是**引擎真** `DeviceContext`，而引擎的特性链没开
 * `accelerationStructure` / `rayQuery`（`features.cppm` 的清单里没有）。按 `rtgi_plan.md` §8 的
 * 硬性要求「门关态不启用 RT 扩展」，引擎侧**也不该**无条件开。于是本测试从夹具的 physical device
 * 上**另建一个逻辑 device**：夹具只贡献"选哪张卡"。
 *
 * 🔴 但这个 device **不是**随便一个裸 device：扩展清单吃 `RGL::getDeviceExtensions()`、required
 * 特性链吃 `RGL::buildRequestedFeatures()`，本文件只在链尾追加 RT 的两条特性与三个扩展（与
 * `vkdevice.cppm` 的 optional 条件链接同一手法）。⟹ "引擎那堆扩展 + descriptor heap + shader
 * object 与 RT 共存"这件事**就是被测对象**（实测 12 项扩展；刀 4 出厂态 7 用例 1355 断言、
 * VVL 零 error）。
 * 刀 1 曾把这条列为不覆盖，刀 2 收回来。
 *
 * ## 场景（合成、确定性、零 RNG）
 *
 * 一枚 BLAS = 2 个三角形拼的单位 quad（z = −1 平面，x/y ∈ [−1,1]），顶点用**引擎真实的 48B 交错
 * `ModelVertex`** 布局（position@0，其余字段填而不读）⟹ 顺带量 Q6：BLAS 能不能直吃现有顶点 buffer
 * 而不必为 RT 另建一份 position-only。一枚 TLAS = 该 BLAS 的两个实例：实例 0 恒等，实例 1 =
 * 平移 (3,0,0) + 缩放 2（Q4 的靶）。两实例的 `instanceCustomIndex` 故意写成**与数组下标不同**的
 * 值（Q3 的靶：分不清"下标"与"customIndex"的测试，正好会在这两者上给出不同读数）。
 *
 * 🔴 **同一个 device 里有两枚 BLAS、两种几何形态**（刀 4 加的）：上面那枚是**去索引展开**（6 顶点，
 * glTF 加载期同形），另一枚是**索引化**（4 个不同顶点 + 6 个 `uint32` 索引，引擎内建 cube 同形）。
 * 两者的三角形在世界里**逐点相同**（索引版的顶点直接取去索引版数组的成员，TC7 里当场回读自证），
 * 所以"两版命中事实逐字段相同"是判据而不是巧合。两枚 TLAS 共用同一组实例、同一条射线集，
 * 且建在**同一个 device** 上 ⟹ 读数若有差异，不能拿"换了 device / 换了驱动状态"当解释。
 *
 * ## 期望值的出处（独立第二实现，不共享 shader 的任何东西）
 *
 * CPU 侧自己写一份 Möller–Trumbore（先乘实例变换再求交），与 GPU 命中事实逐条对拍。两侧唯一共享
 * 的量是 `kTMin`（写进 shader 与本文件的具名常数，注释互指）。重心坐标的约定不靠猜：断言的是
 * **「用 (t,u,v) 重建出的世界命中点 == 用射线方程算出的命中点」**——它把"哪个顶点对应哪一维"
 * 的排列错也照样抓出来，而单看 u/v 两个数看不出。
 *
 * ## 变异红线声明（A1…A6 / B1…B4 / C1…C3，全部**实测**于本机 AMD 8060S / RADV STRIX_HALO /
 * Mesa 26.2.4）
 *
 * 本文件的"被测对象"是**后端装配路径**，夹具（顶点数据 / 变换 / 实例数组 / 参考实现）本身就是被
 * 研究的东西，所以变异打在夹具上是合法的——它验的是"断言抓不抓得住这个量"，不是"引擎对不对"。
 * 每条还原后重跑基线并断言全绿。
 *
 *   A1 实例变换按**列主序**摆（`m[r][c]` 替 `m[c][r]`）  → 🔴 红（2 用例；第一条红的就是**距离**）
 *   A2 BLAS `vertexStride` 48 → 12                    → 🔴 红（**3 用例全红**，位置整体错）
 *   A3 shader 忽略传入的 rayFlags（恒 0）              → 🔴 红（TC2：背面射线仍命中）
 *   A4 TC3 其实没拿掉实例 1（抽走因果激励）            → 🔴 红（TC3：仍有射线报告命中实例 1）
 *   A5 CPU 参考实现不乘实例变换（退化成正面）          → 🔴 红（**辅助函数自己**也有判据）
 *
 * ⚠ A2 的第一版变异直接把步长换成常量，拿到的是 `BUILD FAILED`（`-Werror=unused-parameter`）
 *   而不是判据红。"编译失败"与"判据红"必须分开读——否则一条本该红的变异会被误记成"测试无效"。
 *   改成 `stride - 36u`（值错、参数仍在用）才拿到真读数。skill 里那条「谓词类变异要保留参数使用」
 *   说的就是这个，本轮又踩了一次。
 *
 * ### 刀 2 的三条（heap + shader object 通路；同样实测）
 *
 *   B1 交换 rays/hits 两个 binding 的槽号      → 🔴 红（TC4 + TC5）⟹ mapping 真按槽号路由
 *   B2 传给映射烘焙的 descriptorSize 翻倍      → 🔴 红（TC4 + TC5）⟹ 槽→字节的换算参与寻址
 *   B3 TC5 的因果激励抽走（"换 TLAS"没发生）   → 🔴 只红 TC5 ⟹ 那条 differ>0 不是白给的
 *
 * 三条还原后基线均复绿（且**同时**核对 VVL error 行数为 0，见下面那条教训）。
 *
 * ⚠ **B4 未做，登记为不覆盖**：把 heap 槽里的 AS 描述符**整个不写**（留全零 = 地址 0 的 null
 *   描述符）。它本该是"阳性锚点"最直接的形态，但 null AS 可能挂死设备或让驱动报错，一旦挂死
 *   会连带其后所有用例不跑（`test_descriptor_heap_ubo` 的同款反向对照因此**单独成用例**并要求
 *   用 `-tc=` 隔离运行）。本文件没做这个隔离，所以宁可写"没测"。
 *
 * **A6 预期不红（登记为已知不覆盖，不是漏跑）**：把 `instanceCustomIndex` 改成与数组下标相同。
 *   实测 Q3 的读数是 **TLAS 数组下标**，所以这条本来就分不开 ⟹ 本文件对 customIndex 的依赖只有
 *   "把它写成 ≠ 下标"这一个方向；反过来"customIndex 会不会影响 instanceIndex"**没被测过**。
 *
 * ### 刀 4 的三条（索引化几何那条路；同样实测于本机）
 *
 *   C1 索引数据是 `uint32`、声明成 `VK_INDEX_TYPE_UINT16` → 🔴 红（**只红 TC7**，16 断言）
 *      第一条红的是 `CHECK(mixed)`：「索引化版命中数 = 0/11」——按 UINT16 读 6 个索引拿到的是
 *      `{0,0,1, 0,2,0}`，两个三角形都退化成零面积 ⟹ **全部打空**。随后 7 条 `sameHitFacts` +
 *      7 条闭式命中判据 + 1 条 `prim1 > 0` 跟着红。
 *      🔴 关键读数：这枚**坏**BLAS 的 `as` / `scratch` 与正确构建**逐字节相同**（576B / 65848B），
 *      VVL 也零 error ⟹ "建得出来、尺寸正常、验证层不喊"三条加起来一个都抓不住它。
 *   C2 索引换成另一个置换 `{0,1,3, 0,3,2}` → 🔴 红（**只红 TC7**，20 断言）。两半的分法变了但
 *      合并后的 quad 不变 ⟹ 先红在夹具自证（"索引展开后与去索引版第 2 点不同"），**判据本体同样红**：
 *      7 条 `sameHitFacts` + 闭式侧的 instanceIndex / primitiveIndex / 距离 / 重心重建点各红若干。
 *      （夹具自证故意写成 `CHECK` 不是 `REQUIRE`，就是为了让后者有机会一起红——否则这条变异
 *      只证明"夹具断言在响"，不证明"命中事实的比对抓得住"。）
 *   C3 `primitiveCount` 2 → 1（只建第一个三角形）→ 🔴 红（**只红 TC7**，5 断言）：**读数**是打第二个
 *      三角形的两条射线（#1 命中实例 0 的三角形 1、#10 命中实例 1 的三角形 1）从命中变**打空**，
 *      而不是改命中同一枚 BLAS 的三角形 0（闭式侧的命中与否判据跟着红 2 条 + `prim1 > 0` 红 1 条）。
 *      解释（不是读数）：那两条的 x 落在实例 0 的 quad 之外，而实例 1 的三角形 0 是菱形另一半。
 *      顺带量到 1 三角形的 BLAS 是 `as=384B` / `scratch=65780B`，比 2 三角形的 576B / 65848B 小
 *      ⟹ 尺寸确实跟着 primitiveCount 走，于是"索引化与去索引同尺寸"不能拿"尺寸与几何无关"解释
 *      （顶点数 4 vs 6 才是没被量出来的那个）。
 *
 * 三条都**只红 TC7**（TC1…TC6 打的是去索引那枚 TLAS，索引化那枚只有 TC7 打）⟹ 归因干净。
 * 每条还原后重跑基线全绿，且每轮同时核对 VVL `[error]` 行数为 0（三条变异实测均为 0）。
 * 变异形态都保留了变量使用（C1 写 `static_cast<VkIndexType>(kEngineIndexType - 1)`、C3 写
 * `indexCount / 3u - 1u`），拿到的都是判据红而不是 `-Werror=unused-*` 的编译失败。
 *
 * ## 实测读数（本机；逐问的完整表 → `docs/rtgi批1_加速结构装配.md` §2）
 *
 * - **Q1** 2 三角形的 BLAS：`as=576B`、**`scratch=65848B`**；TLAS 2 实例 `704B` / 1 实例 `448B`。
 *   ⚠ scratch 是**每次构建**要的、不是每 AS 常驻 ⟹ 装配批的显存账要按"构建次数 × 64KB"记，
 *   只记 AS 本体会少一个量级。
 * - **Q2** ray query 在带 RT 能力的 device 上跑得通（11 条射线逐条与闭式一致；刀 4 起射线集从
 *   10 条增到 11 条，TC1…TC6 按 11 条重跑过，结论不变）。
 * - **Q3** `CommittedInstanceIndex()` = **TLAS 数组下标**（不是 `instanceCustomIndex`）
 *   ⟹ `instanceIndex → objectSlot` 的映射可以直接用实例数组下标，不需要反查表。
 * - **Q4** `VkTransformMatrixKHR` 的摆法 = `matrix[r][c] = m[c][r]`（列主序 → 3×4 行主序转置）。
 *   担保方式不是"看着像对的"：实例 1 带 45° 旋转，于是 (2.7,0) 与 (1.8,1.8) 两条射线**方向相反**
 *   地钉住它——前者摆错会漏命中，后者摆错会多命中。
 * - **Q5** `CULL_BACK` 剔掉的正是 CPU 模型 `dot(cross(e1,e2),dir) > 0` 判出的那一面。
 * - **Q6** BLAS 直吃 48B 交错 stride（`pIndexData = nullptr`）⟹ **不需要为 RT 另建 position-only 池**
 *   （那是债-108 的形态，与 RT 无关，别把它当 RT 的前置）。
 * - **Q-heap** `vkGetAccelerationStructureDeviceAddressKHR` 返回的地址 **256 对齐** ⟹ 刀 2 那条
 *   "AS 设备地址塞进 `pAddressRange` 写进 descriptor heap"的编码形态在本机可用（TC6 钉成断言）。
 *
 * ### 刀 2 的读数（heap + shader object 通路，TC4/TC5/TC6）
 *
 * - **通路成立**：AS 描述符写进引擎 `VmaDescriptorHeap` 的槽、经引擎 `makeMappedComputeByBinding`
 *   的 binding→heapOffset 映射读取、`bindResourceHeapEXT` + `bindShadersEXT` + `pushDataEXT`
 *   派发 ⟹ 命中事实与经典 descriptor set 通路**逐字段相同**（TC4 逐条对拍）。
 * - **heap 统一步长 = 32B**（= max(buffer 16, image 32)），**AS 描述符实测宽 = 16B** ⟹ 装得下。
 *   🔴 这个宽度的**权威来源是 `vkGetPhysicalDeviceDescriptorSizeEXT(phys, type)`**，不是 heap 的
 *   属性结构——`VkPhysicalDeviceDescriptorHeapPropertiesEXT` 里**没有** AS 描述符宽度字段
 *   （`accelerationStructureDescriptorSize` 是 descriptor **buffer** 那个结构的字段）。本文件
 *   第一版按"heap 属性里有个 AS 字段没被算进 max"来描述这个风险，**字段名归错结构了**；风险本身
 *   仍然真（引擎公式是 `max(buffer, image)`，不含 AS），只是要量它得用 per-type 查询。TC6 就是
 *   那条断言：换一台 AS 描述符比 image 还宽的机器，它会红，而那时 `createDescriptorHeap` 必须把
 *   AS 宽度也算进 max。
 * - `minResourceHeapReservedRange = 0` ⟹ 本机用户槽从 0 开始。
 * - push constant 在 shader object 下**必须**走 `vkCmdPushDataEXT`（与 descriptor heap 互斥），
 *   本文件按 `evssm_shadow` 的先例写，offset = 0。
 *
 * ### 刀 4 的读数（索引化几何那条路，TC7）
 *
 * - **Q8 索引元素类型 = `uint32_t`**（引擎内建 cube 的实测口径，不是"通常是 uint16"）：数据源
 *   `rgl/cube.cppm:43` 的 `std::vector<uint32_t> cubeIndices`、上传按 `sizeof(uint32_t)` 算字节
 *   `rgl/builtin_geometry_impl.cppm:107-108`、消费侧 `rgl/shaders/cube.mesh.slang:28` 按 `*4` 的
 *   **字节**步长从 `ByteAddressBuffer` 里 Load —— 三处互证。
 * - **引擎的索引 buffer 不是顶点输入，是 storage buffer**：usage = `eShaderDeviceAddress |
 *   eStorageBuffer`（`builtin_geometry_impl.cppm:44-45`，全仓 grep 不到 `eIndexBuffer`）⟹ 索引是
 *   mesh shader 自己读、自己 gather 顶点。BLAS 要的 `..._BUILD_INPUT_READ_ONLY` 是**另一块** buffer，
 *   两者不共用（本文件也照此各建各的）。
 * - **命中事实逐字段相同**：11 条射线（7 命中 / 4 打空）打索引化 TLAS 与打去索引 TLAS，
 *   `hitKind` / `instanceIndex` / `geometryIndex` / `primitiveIndex` / `distanceT` / `baryU` / `baryV`
 *   **七个字段全部逐位相同**（例：#0 两版都是 t=1 prim=0 u=0 v=0.5）。⟹ 索引化**没有**改变
 *   `primitiveIndex` 的语义（仍是"索引缓冲区里第几个三角形"），也**没有**改变重心坐标的参照顶点
 *   约定（仍按索引顺序 (i0,i1,i2) 的 (v0,v1,v2) 展开）⟹ 两版可以共用同一份 CPU 闭式对拍，
 *   不需要各写一套。
 * - **`geometryIndex` 命中态恒 0**（一枚 BLAS 一个 geometry），两版都是。
 * - **`as` / `scratch` 与去索引版逐字节相同**：索引化 2 三角形 = `as=576B` / `scratch=65848B`，
 *   去索引 2 三角形（顶点 6 枚 vs 索引版 4 枚 + 24B 索引）= `as=576B` / `scratch=65848B`。
 *   ⟹ 就这台机器、这个三角形数量而言，**索引化不比去索引贵**，RT 不构成"继续保留去索引展开的那份
 *   顶点池"的理由（那份展开的代价在顶点 buffer 体积上，不在 AS 上）。
 *   ⚠ 这条**只**说明"顶点数 4 vs 6 没改变 AS 尺寸"，**不**说明尺寸与几何无关：C3 变异把
 *   `primitiveCount` 从 2 压到 1，尺寸就掉到 `as=384B` / `scratch=65780B` ⟹ 尺寸跟着**三角形数**走。
 *   要量出顶点数/索引宽度在大网格上的影响，本刀没做（登记在下面）。
 * - **顺带修掉一条诊断缺陷**：doctest 的 `filldata<T*>` 把**任何**指针按地址打印（只有
 *   `const char[N]` 才按字符串打），所以 `RayCase::what` 这类 `const char*` 成员在 MESSAGE/INFO 里
 *   输出的是 `0x55…`。本文件的 `INFO` 只在失败时才输出、而它一直是绿的，于是这条一直没人看见
 *   （刀 4 第一次给 TC7 加成功 MESSAGE 时才露出来）。已改成 `std::string_view` / `std::string`。
 *
 * 🔴🔴 **本文件欠的一条纪律（刀 1 整刀都被它盖住了）**：第一版 `makeBuffer` 给 buffer 加了
 * `eShaderDeviceAddress` 用途，却**没给内存分配挂 `VkMemoryAllocateFlagsInfo`
 * (VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT)**。VVL 每次绑定都在喊
 * `VUID-vkBindBufferMemory-shaderDeviceAddress-03323`，**刀 1 的日志里就有 28 条**，而 doctest
 * 全绿 ⟹ 我跑完只看退出码，整整一刀没发现。RADV 照样给了能用的地址，所以这是"能跑但错"的形态：
 * 换驱动或换分配器就是空地址。⟹ **gpu 套件的"绿"= doctest 退出码 0 且日志 `[error]` 行数为 0**，
 * 两个都要看。查法：`./build/tests/rgl_tests --test-suite=gpu … | grep -c '\[error\]'`。
 *
 * 🔴 **两条环境事实，价值高于上面所有读数**：
 *
 * 1. `VK_RAY_FLAG_CULL_BACK_FACING_TRIANGLES = 0x10`，而 **`0x1` 是 `FORCE_OPAQUE`**。第一版按
 *    "枚举从 1 开始数"写 0x1，症状是**剔除完全没发生**——几何本来就是 OPAQUE，强制它不改变任何
 *    行为，于是**不报错、不出声，只是该被剔掉的那条背面射线照样命中**。位图常量的值必须从权威处取，
 *    不许按序号推。而本环境的 Vulkan 头文件（vcpkg 357 / 系统 363）**根本不声明 `VkRayFlagsKHR`**
 *    （`grep RAY_FLAG vulkan_core.h` 零命中）⟹ 抄不到也 `#include` 不到。权威值是从 slang 侧实测
 *    出来的：写一个把四个 `RAY_FLAG_*` 常量存进 buffer 的 shader，`spirv-dis` 读操作数 ⟹
 *    `NONE=0 / FORCE_OPAQUE=1 / CULL_FRONT=0x20 / CULL_BACK=0x10`。**别再去头文件里找第二遍。**
 * 2. **KHR 设备级入口不经本仓库链接的 `libvulkan.so` 导出**：`vkCreateAccelerationStructureKHR` /
 *    `vkGetAccelerationStructureBuildSizesKHR` / `vkCmdBuildAccelerationStructuresKHR` /
 *    `vkGetAccelerationStructureDeviceAddressKHR` 全部 `undefined reference`，必须
 *    `vkGetDeviceProcAddr` 取（core 1.2 的 `vkGetBufferDeviceAddress` 倒是导出的，所以引擎里那处
 *    直调没问题）。取到空指针要当场出声，不许留一个空指针进去段错误。
 *
 * 还有一条会咬每个照抄 pipeline 示例的人：AS 构建后的可见性 barrier，dst 阶段**不能**写
 * `RAY_TRACING_SHADER_BIT_KHR`——`VUID-VkMemoryBarrier2-dstStageMask-07946` 要求
 * `rayTracingPipeline` 特性，而本路线只开 ray **query**。ray query 是在**调用它的那个 shader** 里
 * 执行的 ⟹ 正确写法是 `COMPUTE_SHADER` 阶段。
 *
 * ## 已知不覆盖（写出来防"没测"被读成"测过"）
 *
 * - **null AS 描述符**（槽不写、留全零）：见上面 B4，可能挂设备，未做隔离，**没测**。
 * - **门关态**：本文件恒开 RT，所以"门关时引擎不启用 RT 扩展、画面逐位不变"这件事不在这里验
 *   （刀 3 的三枚截图锚负责）。
 * - **NV / ANV 驱动**：只在绑定的这台 RADV 上跑。三驱动能力门 clean no-op 是刀 3 的账。
 * - **索引化几何（刀 4 已测，剩下的缺口照实写）**：**测了**——`uint32` 索引 + 48B 交错顶点的 BLAS，
 *   与去索引版命中事实逐字段相同（TC7，含 `geometryIndex` 恒 0 与三条变异 C1/C2/C3）。
 *   **仍没测**的有四样，别把这句读成"索引化整条路都验过了"：
 *     · `VK_INDEX_TYPE_UINT16` 本身（引擎内建几何只用 `uint32`，测一个引擎不用的形态没有归属；
 *       C1 只验了"宽度声明错会被抓住"，没验"UINT16 能用"）；
 *     · 一个 BLAS 里**多枚 geometry**（本文件恒 `geometryCount = 1`，所以 `geometryIndex` 恒 0
 *       这条断言分不开"恒 0"与"驱动根本没写这个字段"）；
 *     · `transformData` 非零（BLAS 内的逐几何预变换——实例变换是 Q4，另一件事）；
 *     · 索引 buffer 与顶点 buffer **同一块**（引擎现在也是分开的两块，形态一致，但没实测过合并）。
 *   另外尺寸账只量到"2 三角形时索引化与去索引同尺寸"，没量顶点数 / 索引宽度在大网格上的影响。
 * - **退化三角形（Q7）：TC8 已测**（两种退化形态各一枚 + 微小非零锚点，0/4 条射线命中，
 *   VVL 零 error）。**但**它只覆盖"精确退化"（规范按**分量重合**定义的那种）——
 *   **近退化**（微小但非零的薄片）规范**不豁免**、会正常求交，TC8 的锚点正是打在这一条上
 *   （面积 4e-4 的三角形被命中）。真正会坏 GI 的是后者，见 TC8 头注释。
 * - **一个 BLAS 里多枚 geometry**：TC8 是"一枚 BLAS 装 4 个三角形"，仍是一个 geometry 条目
 *   （`geometryCount = 1`），所以 `geometryIndex` 恒 0 那条断言依旧分不开"恒 0"与"驱动不写"。
 */
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import 带进来
#include <string>
#include <string_view>
#include <vector>

export module test_rt_assembly;

import rlstd;
import rlvk;
import model_types_generated;   // RGL::ModelVertex = 48B 交错布局的单一真相源（自带 static_assert）
import test_device_primitives;  // gpu::Fixture（只借它选卡、拿 physical device）
import features;                // getDeviceExtensions（引擎必需扩展清单的唯一声明点）
import features_generated;      // buildRequestedFeatures / FeatureChain / FeatureChainTail
import VmaRaii;                 // VmaAllocatorRAII / VmaDescriptorHeap（引擎 heap 封装）
import shader;                  // makeMappedComputeByBinding（引擎 binding→heap 映射烘焙）

namespace RGL::testing::rtasm {

namespace {

using testing::gpu::Fixture;

// ── 契约常数（与 tests/shaders/rt_hit.comp.slang 头注释逐字对应）─────────────────
constexpr float kTMin = 0.001f;  ///< 🔴 两侧共享，改一端必须同步另一端
constexpr uint32_t kRayStride = 48;       ///< RayIn = 3×float4
constexpr uint32_t kHitStride = 32;       ///< HitOut = 8×4B 槽位
constexpr uint32_t kCustomIndexTag = 0xAAu;  ///< 与数组下标(0/1)刻意不同 → Q3 的分辨器
/**
 * `VK_RAY_FLAG_CULL_BACK_FACING_TRIANGLES_BIT` 的真值 = **0x10**。
 *
 * 🔴 记一笔踩坑：0x1 是 `FORCE_OPAQUE_BIT`。第一版按"枚举从 1 开始数"写成 0x1，症状是**剔除
 * 完全没发生**（几何本来就是 OPAQUE，所以强制它不改变任何行为）——不报错、不出声，只是那条
 * 该被剔掉的背面射线照样命中。位图常量的值**必须从头文件取，不许按序号推**。
 */
constexpr uint32_t kRayFlagCullBack = 0x00000010u;

/** 仿射变换到世界（glm 禁 vec4 → vec3 隐式收窄，这里显式取前三分量）。 */
inline glm::vec3 xform(const glm::mat4& m, const glm::vec3& p) {
    const glm::vec4 q = m * glm::vec4(p, 1.0f);
    return glm::vec3(q.x, q.y, q.z);
}

/// 单位 quad 在 z = −1 平面，两三角形共 6 顶点（去索引展开，与引擎 glTF 路同形）。
/// 绕序：a(−1,−1) → b(+1,−1) → c(+1,+1) 从 +z 侧看是**逆时针** ⟹ 面向 +z。
const std::array<glm::vec3, 6> kLocalPositions{{
    {-1.0f, -1.0f, -1.0f}, {1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, -1.0f},
    {-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, -1.0f}, {-1.0f, 1.0f, -1.0f},
}};

/**
 * 索引化那一路的顶点：**4 个互不相同**的 quad 角点（上面 6 顶点里 `[3]`/`[4]` 是 `[0]`/`[2]`
 * 的重复）。元素直接取 `kLocalPositions` 的成员、不另写一遍坐标 ⟹ "索引展开后与去索引版逐点
 * 相同"是**构造性事实**，TC7 才有资格拿"两版命中事实相同"当判据（否则只是两份手抄坐标碰巧相等）。
 */
const std::array<glm::vec3, 4> kQuadCorners{{
    kLocalPositions[0], kLocalPositions[1], kLocalPositions[2], kLocalPositions[5],
}};

/// 索引（2 三角形 × 3 = 6 个）。展开后必须逐点等于 `kLocalPositions`，TC7 里当场自证。
constexpr std::array<uint32_t, 6> kQuadIndices{{0u, 1u, 2u, 0u, 2u, 3u}};

/**
 * 引擎内建几何的索引元素类型 = **`uint32_t`**，不是"通常是 uint16"。三处互证：
 *   · 数据源 `rgl/cube.cppm:43` `export const std::vector<uint32_t> cubeIndices`（36 个索引）；
 *   · 上传 `rgl/builtin_geometry_impl.cppm:107-108` 按 `sizeof(uint32_t)` 算字节；
 *   · 消费 `rgl/shaders/cube.mesh.slang:28` 从 `ByteAddressBuffer` 里按 `*4` 的**字节**步长 Load。
 *
 * ⚠ 引擎给这块索引 buffer 的 usage 是 `eShaderDeviceAddress | eStorageBuffer`
 *   （`builtin_geometry_impl.cppm:44-45`，全仓 grep 不到 `eIndexBuffer`）—— 索引是 mesh shader
 *   自己读的普通 storage buffer，**不是**光栅管线的索引顶点输入。**本探针不复用那个 usage**：
 *   BLAS 输入要求 `..._ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR`，是另一块 buffer。
 */
constexpr VkIndexType kEngineIndexType = VK_INDEX_TYPE_UINT32;
constexpr uint32_t kEngineIndexSize = 4u;  ///< 与 `kEngineIndexType` 同一事实的字节写法
static_assert(sizeof(kQuadIndices[0]) == kEngineIndexSize,
    "索引元素的实际宽度与要声明的 VkIndexType 不符（C1 变异要抓的就是这一对）");

/// 实例变换（列主序 glm 表达，装配时转成 3×4 行主序）。
struct InstanceSpec {
    glm::mat4 transform;
    uint32_t customIndex;
};

/**
 * 实例 1 = 沿 z 平移 −1 · 缩放 2 · **绕 z 转 45°**。
 *
 * 为什么带旋转：不转的话实例 1 是轴对齐方块，"转置错/漏旋转"这类错**可能仍然命中**（只是命中
 * 另一个位置），Q4 就测不出来。转 45° 之后它变成一个菱形 |x|+|y| ≤ 2√2：
 *   · 射线 (2.7, 0) 在**菱形内**、在**外接方框外** → 摆对了才命中；
 *   · 射线 (1.8, 1.8) 在**菱形外**、在**外接方框内** → 摆错了才会命中。
 * 两条方向相反的判据同时钉住变换，这才是 Q4 该有的形状。
 */
std::vector<InstanceSpec> makeInstances() {
    const auto rot = glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    const auto scaled = glm::scale(rot, glm::vec3(2.0f));
    const auto moved = glm::translate(scaled, glm::vec3(0.0f, 0.0f, -1.0f));
    return {
        InstanceSpec{glm::mat4(1.0f), kCustomIndexTag + 0u},
        InstanceSpec{moved, kCustomIndexTag + 1u},
    };
}

// ── CPU 闭式参考（Möller–Trumbore，独立实现；不读 shader、不共享样本）────────────
struct CpuHit {
    bool hit = false;
    int instance = -1;
    int primitive = -1;
    float t = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

/**
 * 逐实例、逐三角形求交，取最近命中。
 *
 * 背面判定用 `dot(cross(e1,e2), dir) > 0 ⟹ 背面`（几何法向与射线同向 = 从背面打进来）。
 * ⚠ 这条**就是 Q5 要量的东西**，不是先验事实：TC2 用两侧对照把它钉成读数，实测约定回填此处。
 */
CpuHit cpuTrace(const glm::vec3& o, const glm::vec3& dRaw, float tMax,
    const std::vector<InstanceSpec>& insts, bool cullBack) {
    const glm::vec3 d = glm::normalize(dRaw);
    CpuHit best;
    best.t = tMax;
    for (size_t i = 0; i < insts.size(); ++i) {
        const glm::mat4& m = insts[i].transform;
        for (int p = 0; p < 2; ++p) {
            const glm::vec3 v0 = xform(m, kLocalPositions[static_cast<size_t>(p * 3 + 0)]);
            const glm::vec3 v1 = xform(m, kLocalPositions[static_cast<size_t>(p * 3 + 1)]);
            const glm::vec3 v2 = xform(m, kLocalPositions[static_cast<size_t>(p * 3 + 2)]);
            const glm::vec3 e1 = v1 - v0;
            const glm::vec3 e2 = v2 - v0;
            if (cullBack && glm::dot(glm::cross(e1, e2), d) > 0.0f)
                continue;  // 背面
            const glm::vec3 pv = glm::cross(d, e2);
            const float det = glm::dot(e1, pv);
            if (std::abs(det) < 1e-8f)
                continue;  // 平行
            const float invDet = 1.0f / det;
            const glm::vec3 tv = o - v0;
            const float u = glm::dot(tv, pv) * invDet;
            if (u < 0.0f || u > 1.0f)
                continue;
            const glm::vec3 qv = glm::cross(tv, e1);
            const float v = glm::dot(d, qv) * invDet;
            if (v < 0.0f || u + v > 1.0f)
                continue;
            const float t = glm::dot(e2, qv) * invDet;
            if (t < kTMin || t >= best.t)
                continue;
            best = CpuHit{true, static_cast<int>(i), p, t, u, v};
        }
    }
    if (!best.hit)
        best.t = 0.0f;
    return best;
}

// ── 射线集（写死、确定性；每条注明它考什么）─────────────────────────────────────
struct RayCase {
    glm::vec3 origin;
    glm::vec3 dir;
    float tMax;
    /// 🔴 `std::string_view` 而不是 `const char*`：doctest 的 `filldata<T*>` 把**任何**指针按
    /// 地址打印（只有 `const char[N]` 才按字符串打），所以 `const char*` 成员在 MESSAGE/INFO 里
    /// 输出的是 `0x55…`，失败信息里那句"这条射线考什么"根本读不出来。本文件第一版就是这样，
    /// 因为 INFO 只在失败时才输出、而它一直是绿的。
    std::string_view what;
};

const std::vector<RayCase>& rays() {
    static const std::vector<RayCase> r{
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "正面穿两实例，取最近（实例 0）"},
        {{-0.5f, 0.25f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "偏左上（重心坐标有区分度）"},
        {{0.9f, -0.9f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "近角（u+v 接近 1，考分界）"},
        {{2.7f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "菱形内、外接方框外（摆错→miss）"},
        {{1.8f, 1.8f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "菱形外、外接方框内（摆错→hit）"},
        {{0.0f, 2.7f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "实例 1 另一顶点附近"},
        {{-5.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "打空（两实例之外）"},
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 0.5f, "tMax 截在实例 0 之前"},
        {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 100.0f, "侧向打空"},
        {{0.0f, 0.0f, -5.0f}, {0.0f, 0.0f, 1.0f}, 100.0f, "从 −z 侧朝 +z 打（背面）"},
        // 🔴 追加在**末尾**：TC2 用下标 0 / 9 钉住"正面/背面"那一对，插中间会把它们挪位。
        // 为什么要有这条：本机实测原 10 条的 6 个命中里，`primitiveIndex == 1` 只出现 1 次
        //（第 1 条，实例 0 的第二个三角形），而"实例 1 的第二个三角形"这条组合**一次都没被
        // 打到**（第 5 条 (0,2.7) 落在两三角形共享的那条对角线上，驱动把它记给了 prim 0）。
        // 索引化那一路要验的正是"索引 → 顶点"的映射，第二个三角形打不到就等于没验。
        {{-1.5f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "实例 1 的第二个三角形内部（prim=1）"},
    };
    return r;
}

// ── GPU 侧读回形态（与 shader 头注释的布局契约对应）─────────────────────────────
struct GpuHit {
    float distanceT;
    uint32_t hitKind;
    uint32_t instanceIndex;
    uint32_t geometryIndex;
    uint32_t primitiveIndex;
    float baryU;
    float baryV;
    uint32_t echoFlags;
};
static_assert(sizeof(GpuHit) == kHitStride, "HitOut 布局漂了（shader 头注释是唯一声明点）");

struct GpuRay {
    glm::vec4 originW;   ///< xyz = 起点
    glm::vec4 dirW;      ///< xyz = 方向，w = tMax
    glm::vec4 tMaxFlags; ///< x 的位模式 = rayFlags
};
static_assert(sizeof(GpuRay) == kRayStride, "RayIn 布局漂了（shader 头注释是唯一声明点）");

// ── C API 小工具（AS 相关类型不在 rlvk 导出字典里；引擎先例 = ::vkCmdBlitImage）──
#define RGL_RT_CHECK(expr)                                                                          \
    do {                                                                                             \
        const VkResult _r = static_cast<VkResult>(expr);                                             \
        REQUIRE_MESSAGE(_r == VK_SUCCESS, #expr " → VkResult=" << static_cast<int>(_r));            \
    } while (0)

VkPhysicalDeviceMemoryProperties g_memProps{};

uint32_t findMemoryType(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_memProps.memoryTypeCount; ++i)
        if ((bits & (1u << i)) != 0u
            && (g_memProps.memoryTypes[i].propertyFlags & want) == want)
            return i;
    REQUIRE_MESSAGE(false, "找不到满足属性的内存类型（device-local / host-visible 之一）");
    return 0;
}

/**
 * RT 相关入口的函数表。
 *
 * 🔴 **不是可选项**：`vkCreateAccelerationStructureKHR` 一类 **KHR 设备级**命令不经本仓库链接的
 * `libvulkan.so` 导出（core 1.2 的 `vkGetBufferDeviceAddress` 导，所以引擎里那处直调没问题）。
 * 取不到 = 扩展没真启起来，当场 REQUIRE 出声——**不许**留一个空指针进去段错误。
 */
struct RtApi {
    PFN_vkCreateAccelerationStructureKHR createAs = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR getBuildSizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR cmdBuild = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR getAsAddress = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroyAs = nullptr;

    void load(VkDevice dev);
};

void RtApi::load(VkDevice dev) {
    auto get = [dev](const char* name) {
        void* p = reinterpret_cast<void*>(::vkGetDeviceProcAddr(dev, name));
        REQUIRE_MESSAGE(p != nullptr,
            "vkGetDeviceProcAddr(\"" << std::string(name)
                                      << "\") 返回空 ⟹ 扩展没真启用");  // std::string：见 RayCase::what 的注
        return p;
    };
    createAs = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
        get("vkCreateAccelerationStructureKHR"));
    getBuildSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
        get("vkGetAccelerationStructureBuildSizesKHR"));
    cmdBuild = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        get("vkCmdBuildAccelerationStructuresKHR"));
    getAsAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        get("vkGetAccelerationStructureDeviceAddressKHR"));
    destroyAs = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
        get("vkDestroyAccelerationStructureKHR"));
}

struct RawBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceAddress addr = 0;
};

/**
 * 一个**带 RT 能力**的逻辑 device（夹具只贡献 physical device，理由见文件头）。
 *
 * 既不可拷贝也**不可移动**：析构会释放句柄，两份副本 = 双重释放。所以只作为成员原地构造
 * （`initRtDevice`），绝不经返回值传递——那需要移动语义。
 */
struct RtDevice {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    RtApi rt;
    std::vector<RawBuf> owned;
    std::vector<VkAccelerationStructureKHR> createdAs;  // 析构时要逐个销毁（VVL 报 leaked）

    // ── 刀 2 那套：引擎形态的绑定通路（raii device + VMA + descriptor heap）───────
    // 🔴 声明顺序 = 析构逆序，这条顺序是**功能性的**：heap（VMA buffer）必须在 alloc 之前没，
    //    alloc 必须在 device 之前没。写反 = vmaDestroyAllocator 见到已销毁的 device。
    std::unique_ptr<vk::raii::Device> raii;
    std::unique_ptr<vk::raii::CommandPool> raiiPool;
    std::unique_ptr<vk::raii::CommandBuffer> raiiCmd;  // 刀 2 用它调 bindResourceHeap/bindShaders
    std::unique_ptr<RGL::VmaAllocatorRAII> alloc;
    RGL::VmaDescriptorHeap heap;
    /// `vkGetPhysicalDeviceDescriptorSizeEXT(AS)` 的实测读数（0 = 入口取不到）。
    /// 🔴 heap 的属性结构里**没有** AS 描述符宽度字段（那是 descriptor **buffer** 的
    /// `accelerationStructureDescriptorSize`），per-type 查询才是权威来源。
    uint64_t asDescriptorSize = 0;
    /// AS 句柄 → 背身 buffer 大小（heap 写描述符时 `pAddressRange->size` 要用；规范说该字段
    /// 对 AS 不参与寻址、可为 0，但"给一个合法范围"是规范建议的自我校验形态，所以照实给）。
    std::vector<std::pair<VkAccelerationStructureKHR, VkDeviceSize>> asSizes;

    RtDevice() = default;
    RtDevice(const RtDevice&) = delete;
    RtDevice& operator=(const RtDevice&) = delete;
    RtDevice(RtDevice&&) = delete;
    RtDevice& operator=(RtDevice&&) = delete;
    ~RtDevice();

    RawBuf makeBuffer(VkDeviceSize bytes, VkBufferUsageFlags usage, bool hostVisible);
    void submit(VkCommandBuffer cb);
};

RtDevice::~RtDevice() {
    if (dev == VK_NULL_HANDLE)
        return;
    for (auto as : createdAs)
        rt.destroyAs(dev, as, nullptr);
    for (auto& b : owned) {
        if (b.mapped != nullptr)
            ::vkUnmapMemory(dev, b.mem);
        if (b.buf != VK_NULL_HANDLE)
            ::vkDestroyBuffer(dev, b.buf, nullptr);
        if (b.mem != VK_NULL_HANDLE)
            ::vkFreeMemory(dev, b.mem, nullptr);
    }
    if (pool != VK_NULL_HANDLE)
        ::vkDestroyCommandPool(dev, pool, nullptr);
    // device 由 raii 成员销毁（声明顺序保证它在 heap/alloc 之后才没）；此处**不许**再
    // vkDestroyDevice —— 那会让 raii 析构时对已销毁句柄再调一次。
}

RawBuf RtDevice::makeBuffer(VkDeviceSize bytes, VkBufferUsageFlags usage, bool hostVisible) {
    RawBuf b;
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = bytes;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    RGL_RT_CHECK(::vkCreateBuffer(dev, &bi, nullptr, &b.buf));
    VkMemoryRequirements req{};
    ::vkGetBufferMemoryRequirements(dev, b.buf, &req);
    // 🔴 带 eShaderDeviceAddress 用途的 buffer，其**内存分配**必须显式声明要设备地址。
    //    漏了不报错也不出空地址——RADV 照样给一个能用的地址，于是判据全绿而 VVL 每次绑定都在
    //    喊 VUID-vkBindBufferMemory-shaderDeviceAddress-03323（本文件第一版就漏了这条，
    //    且"测试全绿"把它盖了整整一刀）。换驱动/换分配器这就是空地址。
    VkMemoryAllocateFlagsInfo addrFlags{};
    addrFlags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    const bool wantsDeviceAddress = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0u;
    if (wantsDeviceAddress)
        addrFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.pNext = wantsDeviceAddress ? &addrFlags : nullptr;
    ai.allocationSize = req.size;  // 🔴 取**需求**而非请求值（同 test_device_primitives_impl）
    ai.memoryTypeIndex = findMemoryType(req.memoryTypeBits, hostVisible
            ? static_cast<VkMemoryPropertyFlags>(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
            : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    RGL_RT_CHECK(::vkAllocateMemory(dev, &ai, nullptr, &b.mem));
    RGL_RT_CHECK(::vkBindBufferMemory(dev, b.buf, b.mem, 0));
    if (hostVisible)
        RGL_RT_CHECK(::vkMapMemory(dev, b.mem, 0, bytes, 0, &b.mapped));
    VkBufferDeviceAddressInfo dai{};
    dai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    dai.buffer = b.buf;
    b.addr = ::vkGetBufferDeviceAddress(dev, &dai);
    owned.push_back(b);
    return owned.back();
}

void RtDevice::submit(VkCommandBuffer cb) {
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    RGL_RT_CHECK(::vkQueueSubmit(queue, 1, &si, nullptr));
    RGL_RT_CHECK(::vkQueueWaitIdle(queue));
}

/// 缺能力 = **FAIL 不 SKIP**（gpu 套件纪律：静默跳过 = 假绿）
void requireRtSupport(VkPhysicalDevice phys) {
    static const std::array<const char*, 3> kNeed{
        VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
        VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    uint32_t n = 0;
    ::vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> props(n);
    ::vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, props.data());
    for (const char* e : kNeed) {
        const bool found = std::any_of(props.begin(), props.end(),
            [&](const VkExtensionProperties& p) { return std::strcmp(p.extensionName, e) == 0; });
        CHECK_MESSAGE(found,
            "物理设备不 advertise " << std::string(e) << " ⟹ 本判据无从谈起");  // 同上：指针会打成地址
    }
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asf{};
    asf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR rqf{};
    rqf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    asf.pNext = &rqf;
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &asf;
    ::vkGetPhysicalDeviceFeatures2(phys, &f2);
    CHECK_MESSAGE(asf.accelerationStructure, "accelerationStructure 特性位为 false");
    CHECK_MESSAGE(rqf.rayQuery, "rayQuery 特性位为 false");
}

void initRtDevice(RtDevice& d, const Fixture& fx) {
    d.phys = *fx.physical();  // raii → 句柄（解引用，不是 static_cast）
    ::vkGetPhysicalDeviceMemoryProperties(d.phys, &g_memProps);
    requireRtSupport(d.phys);

    uint32_t fn = 0;
    ::vkGetPhysicalDeviceQueueFamilyProperties(d.phys, &fn, nullptr);
    std::vector<VkQueueFamilyProperties> fps(fn);
    ::vkGetPhysicalDeviceQueueFamilyProperties(d.phys, &fn, fps.data());
    bool found = false;
    for (uint32_t i = 0; i < fn; ++i)
        if ((fps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0u) {
            d.family = i;
            found = true;
            break;
        }
    REQUIRE_MESSAGE(found, "找不到 graphics 队列族");

    // 🔴 扩展与 required 特性**吃引擎的唯一声明点**，不在本文件重抄一份：
    //    `kDeviceExtensions()` 给 descriptor heap / shader object / descriptor buffer 等，
    //    `buildRequestedFeatures()` 给对应的 required 特性位（含 bufferDeviceAddress 与
    //    synchronization2 —— 本文件的 BDA 与 vkCmdPipelineBarrier2 就靠它们）。
    //    本文件只追加 RT 的增量。这样"引擎那堆扩展 + shader object 与 RT 共存"这件事
    //    **就是被测对象本身**（刀 1 文件头曾把它列为不覆盖，现在收回来）。
    std::vector<const char*> exts = RGL::getDeviceExtensions();
    exts.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
    exts.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
    exts.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);

    auto chain = RGL::buildRequestedFeatures();
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asf{};
    asf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    asf.accelerationStructure = VK_TRUE;
    VkPhysicalDeviceRayQueryFeaturesKHR rqf{};
    rqf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    rqf.rayQuery = VK_TRUE;
    asf.pNext = &rqf;
    // 挂在 required 链尾（与 vkdevice 的 optional 条件链接同一手法）
    chain.get<RGL::FeatureChainTail>().pNext = &asf;

    const float prio = 1.0f;
    const std::array<vk::DeviceQueueCreateInfo, 1> qcis{
        vk::DeviceQueueCreateInfo{{}, d.family, 1, &prio}};
    vk::DeviceCreateInfo dci{};
    dci.pNext = &chain.get<vk::PhysicalDeviceFeatures2>();
    dci.setQueueCreateInfos(qcis);
    dci.setPEnabledExtensionNames(exts);
    d.raii = std::make_unique<vk::raii::Device>(fx.physical(), dci);
    const vk::Device rdev = *d.raii;  // raii → vk:: 一次转换，vk:: → 句柄再一次（不能连转）
    d.dev = rdev;
    MESSAGE("device 就绪：扩展 " << exts.size() << " 项（引擎 required 清单 + RT 3 项）");

    VkCommandPoolCreateInfo cpi{};
    cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpi.queueFamilyIndex = d.family;
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    RGL_RT_CHECK(::vkCreateCommandPool(d.dev, &cpi, nullptr, &d.pool));
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = d.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    RGL_RT_CHECK(::vkAllocateCommandBuffers(d.dev, &cai, &d.cmd));
    ::vkGetDeviceQueue(d.dev, d.family, 0, &d.queue);
    d.rt.load(d.dev);

    // ── 刀 2 前置：raii 命令缓冲 + VMA + descriptor heap ────────────────────────
    vk::CommandPoolCreateInfo raiiPoolInfo{};
    raiiPoolInfo.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
    raiiPoolInfo.queueFamilyIndex = d.family;
    d.raiiPool = std::make_unique<vk::raii::CommandPool>(*d.raii, raiiPoolInfo);
    vk::CommandBufferAllocateInfo cbai{};
    cbai.commandPool = *d.raiiPool;
    cbai.level = vk::CommandBufferLevel::ePrimary;
    cbai.commandBufferCount = 1;
    auto cbs = d.raii->allocateCommandBuffers(cbai);
    REQUIRE(cbs.size() == 1);
    d.raiiCmd = std::make_unique<vk::raii::CommandBuffer>(std::move(cbs.front()));

    // per-type 描述符宽度：入口是 **instance 级**，且不经 libvulkan.so 直接导出（同 AS 那批），
    // 所以走 vkGetInstanceProcAddr；取不到不 FAIL —— 它只影响一条"宽度够不够"的断言。
    auto* getSize = reinterpret_cast<PFN_vkGetPhysicalDeviceDescriptorSizeEXT>(
        ::vkGetInstanceProcAddr(*fx.instance(), "vkGetPhysicalDeviceDescriptorSizeEXT"));
    if (getSize != nullptr)
        d.asDescriptorSize = static_cast<uint64_t>(
            getSize(d.phys, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR));

    d.alloc = std::make_unique<RGL::VmaAllocatorRAII>(
        *fx.instance(), d.phys, d.dev, fx.apiVersion());
    // heap 参数**照引擎 Resources::createDescriptorHeap 的公式**（本刀要验的正是"引擎那条
    // 公式 + 引擎那个封装"装不装得下 AS 描述符，所以这里刻意不改公式）。
    auto props = fx.physical().getProperties2<vk::PhysicalDeviceProperties2,
        vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
    auto& hp = props.get<vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
    const uint32_t descriptorSize = static_cast<uint32_t>(
        std::max(hp.bufferDescriptorSize, hp.imageDescriptorSize));
    const uint32_t reservedSlots = static_cast<uint32_t>(
        (hp.minResourceHeapReservedRange + descriptorSize - 1) / descriptorSize);
    const uint32_t capacity = reservedSlots + 8;  // AS 1 + rays 1 + hits 1，留余量
    auto made = d.alloc->createDescriptorHeap(*d.raii, capacity, descriptorSize,
        vk::BufferUsageFlagBits::eDescriptorHeapEXT, reservedSlots, hp.resourceHeapAlignment,
        "test/rt_heap");
    REQUIRE_MESSAGE(made.has_value(), "引擎 createDescriptorHeap 失败");
    d.heap = std::move(*made);
    // heap 整体清零：反向对照的"不写"必须是确定全零（同 test_descriptor_heap_ubo 的教训）
    std::memset(d.heap.pMappedData, 0, static_cast<size_t>(d.heap.getHeapSize()));
    MESSAGE("heap 步长 = " << d.heap.getDescriptorSize() << "B（= max(buffer "
                           << hp.bufferDescriptorSize << ", image " << hp.imageDescriptorSize
                           << ")），AS 描述符实测宽 = " << d.asDescriptorSize << "B，reserved = "
                           << d.heap.getReservedSlots() << " 槽");
}

// ── 加速结构装配 ────────────────────────────────────────────────────────────────
struct AsHandle {
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
};

VkDeviceAddress asDeviceAddress(const RtDevice& d, VkAccelerationStructureKHR as) {
    VkAccelerationStructureDeviceAddressInfoKHR dai{};
    dai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    dai.accelerationStructure = as;
    const VkDeviceAddress a = d.rt.getAsAddress(d.dev, &dai);
    REQUIRE_MESSAGE(a != 0, "vkGetAccelerationStructureDeviceAddressKHR 返回 0");
    // VUID-VkResourceDescriptorInfoEXT-type-11454 要求 AS 设备地址是 256 的倍数（heap 写路径要用）。
    // 本文件走经典 descriptor set，不依赖它；但把它量出来 —— **刀 2 的可行性押在这条上**。
    MESSAGE("Q-heap 读数：AS 设备地址 = " << a << "，256 对齐 = "
                                         << ((a % 256u) == 0u ? "是" : "否"));
    return a;
}

/** 查 AS 背身 buffer 大小（heap 写描述符时 `pAddressRange->size` 要用）。 */
VkDeviceSize asSizeOf(const RtDevice& d, VkAccelerationStructureKHR as) {
    for (const auto& [h, sz] : d.asSizes)
        if (h == as)
            return sz;
    REQUIRE_MESSAGE(false, "查不到该 AS 的背身大小（createAs 没登记）");
    return 0;
}

/**
 * 构建 AS 后让结果对下一次使用可见（spec 要求，本文件自己发 barrier）。
 *
 * 🔴 dst 阶段**不能**写 `RAY_TRACING_SHADER_BIT_KHR`：VUID-VkMemoryBarrier2-dstStageMask-07946
 * 说该位要求 `rayTracingPipeline` 特性，而本路线只开 ray **query**（拍板⑤）。ray query 是在
 * **调用它的那个 shader** 里执行的 ⟹ 正确写法是 compute 阶段。
 */
void emitBuildBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 dstStage) {
    VkMemoryBarrier2 mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    mb.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    mb.dstStageMask = static_cast<VkPipelineStageFlags2>(
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | dstStage);
    mb.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    ::vkCmdPipelineBarrier2(cmd, &dep);
}

/**
 * 建 AS 句柄。🔴 背身 buffer 的所有权进 `RtDevice::owned`（**不是**返回给调用方）——
 * `vkCreateAccelerationStructureKHR` 只是给一块已有 buffer 打上 AS 解释，buffer 先没 = 句柄变
 * 悬空引用（AGENTS「生命周期红线」同一类坑，只是这次背的是显存）。本文件所有 AS 活到 device
 * 析构为止，所以这条约束是隐式的，写在这里防后来人把 backing 改成局部量。
 */
VkAccelerationStructureKHR createAs(RtDevice& d, VkDeviceSize size,
    VkAccelerationStructureTypeKHR type, RawBuf& backingOut) {
    backingOut = d.makeBuffer(size,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR
            | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        /*hostVisible=*/false);
    VkAccelerationStructureCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    ci.buffer = backingOut.buf;
    ci.size = size;
    ci.type = type;
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
    RGL_RT_CHECK(d.rt.createAs(d.dev, &ci, nullptr, &as));
    d.createdAs.push_back(as);
    d.asSizes.emplace_back(as, size);
    return as;
}

/**
 * 建 BLAS。两种几何形态走**同一个函数**（刀 4 的判据是"两版命中事实相同"，那么除了几何描述，
 * 其余装配代码必须逐字共用，否则不一致会被归因到别处）：
 *
 *  · **去索引**（`indexAddr == 0`，Q6）：`indexData` 留 NULL + `vertexStride = 48` +
 *    `vertexFormat = R32G32B32_SFLOAT` ⟹ Vulkan 从每个 stride 里取前 12B 当 position，
 *    normal/uv/tangent 原样躺在 buffer 里不被读。这就是"BLAS 直吃引擎现有顶点池"的形态。
 *  · **索引化**（`indexAddr != 0`，Q8）：`indexData` 指索引 buffer + `indexType = UINT32`
 *    （引擎内建几何同型）⟹ 顶点数从"3×三角形数"降到"不同顶点数"，三角形位置不变。
 *    `maxVertex` 是索引能取到的最大顶点号（`vertexCount - 1`），`primitiveCount` 改由
 *    **索引数**除以 3 给出（与引擎 `cubeIndices.size() / 3` 同一口径）。
 *
 * @param label 只进 MESSAGE，用于区分两版的 Q1 / Q8 尺寸读数
 * @param stride 🔴 只为变异 A2 存在（把顶点步长改错）；正常路径恒传 `sizeof(ModelVertex)`
 */
VkAccelerationStructureKHR buildBlas(RtDevice& d, VkDeviceAddress vertexAddr, uint32_t vertexCount,
    VkDeviceSize stride, std::string_view label, VkDeviceAddress indexAddr = 0,
    VkIndexType indexType = VK_INDEX_TYPE_NONE_KHR, uint32_t indexCount = 0) {
    const bool indexed = indexAddr != 0u;
    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    geom.geometry.triangles.sType =
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    geom.geometry.triangles.vertexData.deviceAddress = vertexAddr;
    geom.geometry.triangles.vertexStride = stride;
    geom.geometry.triangles.maxVertex = vertexCount - 1u;
    geom.geometry.triangles.indexType = indexType;
    if (indexed) {
        // 本文件自己钉一条：索引地址按元素宽度对齐（buffer 设备地址实测远大于此，但"驱动给了
        // 一个对齐地址"不是断言）。读半字节正是"元素宽度错"这类错的物理形态。
        REQUIRE_MESSAGE((indexAddr % kEngineIndexSize) == 0u,
            "索引地址 " << indexAddr << " 不是 " << kEngineIndexSize << " 的倍数");
        geom.geometry.triangles.indexData.deviceAddress = indexAddr;
    }
    // 非索引化时 indexData 保持 0：规范 `accelstructures.adoc:1155`——indexType 为 NONE 时它
    // **必须**是 NULL（本头文件里 indexData 是**按值**的 union，没有 pIndexData 可置空）。
    geom.geometry.triangles.transformData.deviceAddress = 0;

    VkAccelerationStructureBuildGeometryInfoKHR bg{};

    bg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bg.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bg.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bg.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bg.geometryCount = 1;
    bg.pGeometries = &geom;

    // 三角形数：索引化看索引、去索引看顶点（引擎两侧同口径：cubeIndices.size()/3、
    // gltf 的 triangleCount = vertices.size()/3）
    const uint32_t primCount = indexed ? indexCount / 3u : vertexCount / 3u;
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    d.rt.getBuildSizes(d.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bg, &primCount,
        &sizes);
    // 阳性锚点：构建器必须报出**非零**尺寸，否则后面全是"建了个空东西却看着能用"
    const bool sizesSane = sizes.accelerationStructureSize > 0 && sizes.buildScratchSize > 0;
    REQUIRE_MESSAGE(sizesSane, "vkGetAccelerationStructureBuildSizesKHR 报 0（as="
                              << sizes.accelerationStructureSize << " scratch="
                              << sizes.buildScratchSize << "）");
    MESSAGE("BLAS 尺寸（" << label << "）：as=" << sizes.accelerationStructureSize
                          << "B scratch=" << sizes.buildScratchSize << "B（" << primCount
                          << " 三角形，stride " << stride << "，"
                          << (indexed ? "索引化" : "去索引") << "）");

    RawBuf backing{};
    const VkAccelerationStructureKHR as = createAs(d, sizes.accelerationStructureSize,
        VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, backing);
    RawBuf scratch = d.makeBuffer(sizes.buildScratchSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false);

    bg.dstAccelerationStructure = as;
    bg.scratchData.deviceAddress = scratch.addr;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primCount;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;

        const VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    RGL_RT_CHECK(::vkBeginCommandBuffer(d.cmd, &beginInfo));
    d.rt.cmdBuild(d.cmd, 1, &bg, &ranges);
    emitBuildBarrier(d.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    RGL_RT_CHECK(::vkEndCommandBuffer(d.cmd));
    d.submit(d.cmd);
    return as;
}

/**
 * 建 TLAS：实例数组在 CPU 侧拼好、写进一块 host-visible buffer，再一次构建。
 *
 * 🔴 变换是 **3×4 行主序**（`VkTransformMatrixKHR::matrix[3][4]`），而引擎的对象矩阵表是 4×vec4
 * 列主序 64B（`scene_data.cppm`）⟹ 必须逐实例转置，不能 memcpy。本函数是那次转置的**唯一**实现处，
 * 摆法错了 Q4 会红（A1 变异担保这件事）。
 */
VkAccelerationStructureKHR buildTlas(RtDevice& d, VkAccelerationStructureKHR blas,
    const std::vector<InstanceSpec>& insts) {
    REQUIRE_MESSAGE(!insts.empty(), "实例数组为空 ⟹ 后面的断言全在空集合上恒真");
    std::vector<VkAccelerationStructureInstanceKHR> arr(insts.size());
    for (size_t i = 0; i < insts.size(); ++i) {
        const glm::mat4& m = insts[i].transform;
        auto& out = arr[i];
        std::memset(&out, 0, sizeof(out));
        // glm 列主序：m[c][r] = 第 c 列第 r 行 ⟹ 行主序 matrix[r][c] = m[c][r]
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                out.transform.matrix[r][c] = m[c][r];
        out.instanceCustomIndex = insts[i].customIndex;  // ≠ 数组下标（Q3 的分辨器）
        out.mask = 0xFF;
        out.flags = 0;  // 不在实例级覆盖剔除 ⟹ Q5 只由射线 flags 决定，归因才干净
        out.accelerationStructureReference = asDeviceAddress(d, blas);
    }
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(sizeof(arr[0]) * arr.size());
    RawBuf ib = d.makeBuffer(bytes,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
            | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        /*hostVisible=*/true);
    std::memcpy(ib.mapped, arr.data(), static_cast<size_t>(bytes));

    VkAccelerationStructureGeometryKHR geom{};

    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geom.geometry.instances.sType =
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geom.geometry.instances.arrayOfPointers = VK_FALSE;
    geom.geometry.instances.data.deviceAddress = ib.addr;

    VkAccelerationStructureBuildGeometryInfoKHR bg{};

    bg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bg.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    bg.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bg.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bg.geometryCount = 1;
    bg.pGeometries = &geom;

    uint32_t primCount = static_cast<uint32_t>(arr.size());
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    d.rt.getBuildSizes(d.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bg, &primCount,
        &sizes);
    const bool tlasSizesSane = sizes.accelerationStructureSize > 0 && sizes.buildScratchSize > 0;
    REQUIRE_MESSAGE(tlasSizesSane, "TLAS 构建尺寸报 0");
    MESSAGE("TLAS 尺寸：" << sizes.accelerationStructureSize << "B / " << insts.size() << " 实例");

    RawBuf backing{};
    const VkAccelerationStructureKHR as = createAs(d, sizes.accelerationStructureSize,
        VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, backing);
    RawBuf scratch = d.makeBuffer(sizes.buildScratchSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false);
    bg.dstAccelerationStructure = as;
    bg.scratchData.deviceAddress = scratch.addr;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primCount;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;

        const VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    RGL_RT_CHECK(::vkBeginCommandBuffer(d.cmd, &beginInfo));
    d.rt.cmdBuild(d.cmd, 1, &bg, &ranges);
    emitBuildBarrier(d.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    RGL_RT_CHECK(::vkEndCommandBuffer(d.cmd));
    d.submit(d.cmd);
    return as;
}

/** 读 SPV 建 shader module（测试侧 spike 产物；缺文件 = 响亮失败，不 skip）。 */
VkShaderModule makeModule(const RtDevice& d, const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(), "打不开 " << path << "（产物缺失 = 失败，不 skip）");
    std::vector<char> raw(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    const std::vector<uint32_t> code(reinterpret_cast<const uint32_t*>(raw.data()),
        reinterpret_cast<const uint32_t*>(raw.data()) + raw.size() / 4);
    VkShaderModuleCreateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = code.size() * sizeof(uint32_t);
    mi.pCode = code.data();
    VkShaderModule m = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateShaderModule(d.dev, &mi, nullptr, &m));
    return m;
}

std::vector<GpuRay> packRays(uint32_t rayFlags) {
    std::vector<GpuRay> out;
    out.reserve(rays().size());
    float flagBits = 0.0f;
    std::memcpy(&flagBits, &rayFlags, sizeof(flagBits));
    for (const auto& r : rays()) {
        GpuRay g{};
        g.originW = glm::vec4(r.origin, 0.0f);
        g.dirW = glm::vec4(r.dir, r.tMax);
        g.tMaxFlags = glm::vec4(flagBits, 0.0f, 0.0f, 0.0f);
        out.push_back(g);
    }
    return out;
}

/** 往引擎 descriptor heap 的某个槽写一条描述符（机制照 `vkresources` 的写路径）。 */
void writeHeapDesc(const RtDevice& d, uint32_t slot, vk::DescriptorType type, uint64_t addr,
    uint64_t size) {
    const vk::DeviceAddressRangeEXT range{addr, size};
    vk::ResourceDescriptorInfoEXT desc{};
    desc.type = type;
    desc.data.pAddressRange = &range;  // 🔴 AS 也走这个成员：union 里没有 AS 专属分支
    auto slotAddr = d.heap.getSlotCpuAddress(slot);
    REQUIRE_MESSAGE(slotAddr.has_value(), "heap 槽 " << slot << " 越界");
    d.raii->writeResourceDescriptorsEXT(desc,
        vk::HostAddressRangeEXT{*slotAddr, d.heap.getDescriptorSize()});
}

/**
 * 刀 2 的往返：AS 描述符写进**引擎 descriptor heap 的槽**，shader 经**引擎 shader object 的
 * binding→heapOffset 映射**读它，派发走 bindResourceHeapEXT + bindShadersEXT + pushDataEXT。
 *
 * 与 `runTrace`（经典 descriptor set + 传统 pipeline）的**唯一**区别就是这条绑定通路：射线集、
 * 期望值、命中事实的读回形态全部共用 ⟹ 两侧读数不一致时，能归因到绑定通路本身。
 */
std::vector<GpuHit> runTraceViaHeap(RtDevice& d, VkAccelerationStructureKHR tlas,
    const std::vector<GpuRay>& inRays) {
    const VkDeviceSize rayBytes = sizeof(GpuRay) * inRays.size();
    const VkDeviceSize hitBytes = sizeof(GpuHit) * inRays.size();
    const VkBufferUsageFlags storage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    RawBuf rayBuf = d.makeBuffer(rayBytes, storage, /*hostVisible=*/true);
    std::memcpy(rayBuf.mapped, inRays.data(), static_cast<size_t>(rayBytes));
    RawBuf hitBuf = d.makeBuffer(hitBytes, storage, /*hostVisible=*/true);

    const uint32_t base = d.heap.getReservedSlots();
    const uint32_t slotTlas = base + 0u;
    const uint32_t slotRays = base + 1u;
    const uint32_t slotHits = base + 2u;
    writeHeapDesc(d, slotTlas, vk::DescriptorType::eAccelerationStructureKHR,
        asDeviceAddress(d, tlas), asSizeOf(d, tlas));
    writeHeapDesc(d, slotRays, vk::DescriptorType::eStorageBuffer, rayBuf.addr, rayBytes);
    writeHeapDesc(d, slotHits, vk::DescriptorType::eStorageBuffer, hitBuf.addr, hitBytes);

    // 引擎的映射烘焙：binding → **槽号**（×descriptorSize 的换算在 makeMappedCompute 内）
    const std::array<std::pair<uint32_t, RGL::HeapSlot>, 3> bindingToSlot{{
        {0, RGL::HeapSlot{slotTlas}},
        {1, RGL::HeapSlot{slotRays}},
        {2, RGL::HeapSlot{slotHits}},
    }};
    auto shaderObj = RGL::makeMappedComputeByBinding(*d.raii,
        RGL_TEST_SHADER_DIR "/rt_hit.comp.spv",
        std::span<const std::pair<uint32_t, RGL::HeapSlot>>(bindingToSlot),
        d.heap.getDescriptorSize());

    const uint32_t rayCount = static_cast<uint32_t>(inRays.size());
    d.raiiCmd->reset();
    vk::CommandBufferBeginInfo beginInfo{};
    beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
    d.raiiCmd->begin(beginInfo);

    // host 写（描述符 + buffer 内容）→ GPU 读。dst 必须含 eResourceHeapReadEXT：漏它 =
    // 描述符堆的读侧没排序（同 test_descriptor_heap_ubo 记的"采样恒 garbage"先例）。
    vk::MemoryBarrier2 pre{};
    pre.srcStageMask = vk::PipelineStageFlagBits2::eHost;
    pre.srcAccessMask = vk::AccessFlagBits2::eHostWrite;
    pre.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
    pre.dstAccessMask = vk::AccessFlagBits2::eResourceHeapReadEXT | vk::AccessFlagBits2::eShaderRead
        | vk::AccessFlagBits2::eShaderWrite;
    vk::DependencyInfo dep0{};
    dep0.setMemoryBarriers(pre);
    d.raiiCmd->pipelineBarrier2(dep0);

    d.raiiCmd->bindResourceHeapEXT(vk::BindHeapInfoEXT(vk::DeviceAddressRangeEXT{
                                       d.heap.getGpuAddress(), d.heap.getHeapSize()},
                                       0,
                                       static_cast<vk::DeviceSize>(d.heap.getReservedSlots())
                                           * d.heap.getDescriptorSize()));
    const std::array<vk::ShaderStageFlagBits, 1> stages{vk::ShaderStageFlagBits::eCompute};
    const std::array<vk::ShaderEXT, 1> handles{*shaderObj};
    d.raiiCmd->bindShadersEXT(stages, handles);
    // push constant 在 shader object 下走 pushDataEXT（与 descriptor heap 互斥，不是可选项）
    d.raiiCmd->pushDataEXT(
        vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&rayCount, sizeof(rayCount))));
    d.raiiCmd->dispatch((rayCount + 31u) / 32u, 1, 1);

    vk::MemoryBarrier2 post{};
    post.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
    post.srcAccessMask = vk::AccessFlagBits2::eShaderWrite;
    post.dstStageMask = vk::PipelineStageFlagBits2::eHost;
    post.dstAccessMask = vk::AccessFlagBits2::eHostRead;
    vk::DependencyInfo dep1{};
    dep1.setMemoryBarriers(post);
    d.raiiCmd->pipelineBarrier2(dep1);
    d.raiiCmd->end();

    const vk::CommandBuffer rawCmd = *d.raiiCmd;  // 同 device 句柄：raii → vk:: → 句柄
    d.submit(rawCmd);
    std::vector<GpuHit> out(rayCount);
    std::memcpy(out.data(), hitBuf.mapped, static_cast<size_t>(hitBytes));
    return out;
}

/**
 * 一次完整的 ray query 往返：descriptor set + 传统 compute pipeline + dispatch + 回读。
 *
 * ⚠ 经典 descriptor set 是**测试侧例外**（同 `test_mip_gen_chain`）。引擎侧绝不允许这套：全项目
 *   零 pool，走 VmaDescriptorHeap 用户槽 + shader object。本文件用它是因为刀 1 只想孤立地量
 *   "RT 本身在这台机器上行不行"，把 heap / shader-object 两个变量一起引进来会让失败无法归因。
 */
std::vector<GpuHit> runTrace(RtDevice& d, VkAccelerationStructureKHR tlas,
    const std::vector<GpuRay>& inRays) {
    const VkDeviceSize rayBytes = sizeof(GpuRay) * inRays.size();
    const VkDeviceSize hitBytes = sizeof(GpuHit) * inRays.size();
    const VkBufferUsageFlags storage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    RawBuf rayBuf = d.makeBuffer(rayBytes, storage, /*hostVisible=*/true);
    std::memcpy(rayBuf.mapped, inRays.data(), static_cast<size_t>(rayBytes));
    RawBuf hitBuf = d.makeBuffer(hitBytes, storage, /*hostVisible=*/true);

    const std::array<VkDescriptorSetLayoutBinding, 3> bindings{{
        {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo dli{};
    dli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dli.bindingCount = static_cast<uint32_t>(bindings.size());
    dli.pBindings = bindings.data();
    VkDescriptorSetLayout dsLayout = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateDescriptorSetLayout(d.dev, &dli, nullptr, &dsLayout));

    const std::array<VkDescriptorPoolSize, 2> poolSizes{{
        {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
    }};
    VkDescriptorPoolCreateInfo dpi{};
    dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpi.maxSets = 1;
    dpi.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    dpi.pPoolSizes = poolSizes.data();
    VkDescriptorPool pool = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateDescriptorPool(d.dev, &dpi, nullptr, &pool));

    VkDescriptorSetAllocateInfo dsai{};

    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &dsLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkAllocateDescriptorSets(d.dev, &dsai, &set));

    const VkDescriptorBufferInfo rayInfo{rayBuf.buf, 0, rayBytes};
    const VkDescriptorBufferInfo hitInfo{hitBuf.buf, 0, hitBytes};
    std::array<VkWriteDescriptorSet, 3> writes{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    VkWriteDescriptorSetAccelerationStructureKHR asWrite{};
    asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    asWrite.accelerationStructureCount = 1;
    asWrite.pAccelerationStructures = &tlas;
    writes[0].pNext = &asWrite;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = set;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &rayInfo;
    writes[2] = writes[1];
    writes[2].dstBinding = 2;
    writes[2].pBufferInfo = &hitInfo;
    ::vkUpdateDescriptorSets(d.dev, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    const VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &dsLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreatePipelineLayout(d.dev, &pli, nullptr, &pipeLayout));

    VkShaderModule mod = makeModule(d, RGL_TEST_SHADER_DIR "/rt_hit.comp.spv");
    VkPipelineShaderStageCreateInfo ssi{};
    ssi.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ssi.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ssi.module = mod;
    ssi.pName = "main";
    VkComputePipelineCreateInfo cpi{};
    cpi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpi.stage = ssi;
    cpi.layout = pipeLayout;
    VkPipeline pipe = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateComputePipelines(d.dev, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipe));

    const uint32_t rayCount = static_cast<uint32_t>(inRays.size());
        const VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    RGL_RT_CHECK(::vkBeginCommandBuffer(d.cmd, &beginInfo));
    ::vkCmdBindPipeline(d.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    ::vkCmdBindDescriptorSets(
        d.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayout, 0, 1, &set, 0, nullptr);
    ::vkCmdPushConstants(
        d.cmd, pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rayCount), &rayCount);
    ::vkCmdDispatch(d.cmd, (rayCount + 31u) / 32u, 1, 1);
    // compute 写 → host 读
    VkMemoryBarrier2 toHost{};
    toHost.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    toHost.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    toHost.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &toHost;
    ::vkCmdPipelineBarrier2(d.cmd, &dep);
    RGL_RT_CHECK(::vkEndCommandBuffer(d.cmd));
    d.submit(d.cmd);

    std::vector<GpuHit> out(rayCount);
    std::memcpy(out.data(), hitBuf.mapped, static_cast<size_t>(hitBytes));

    ::vkDestroyPipeline(d.dev, pipe, nullptr);
    ::vkDestroyShaderModule(d.dev, mod, nullptr);
    ::vkDestroyPipelineLayout(d.dev, pipeLayout, nullptr);
    ::vkDestroyDescriptorPool(d.dev, pool, nullptr);
    ::vkDestroyDescriptorSetLayout(d.dev, dsLayout, nullptr);
    return out;
}

/**
 * 装配一次、多档 flags 复用的现场（AS 构建不便宜，别每个用例重建）。
 *
 * 现场里**同时**有两条几何形态、共用同一个 device / 同一组实例数组 / 同一组射线：
 *  · `blas` / `tlas` = 去索引展开（6 顶点，glTF 加载期同形）；
 *  · `blasIndexed` / `tlasIndexed` = 索引化（4 顶点 + 6 个 uint32 索引，引擎内建 cube 同形）。
 * 两枚 BLAS 的三角形在世界里**逐点相同**（顶点直接取 `kLocalPositions` 的成员，见 `kQuadCorners`），
 * 所以"两版命中事实逐字段相同"是判据，而不是巧合。放同一个 device 里还有一层意思：
 * 读数若有差异，不能拿"换了个 device / 换了份驱动状态"当解释。
 *
 * ⚠ `stride` 参数只为变异 A2 存在（把 BLAS 的顶点步长改错）；正常路径恒传 `sizeof(ModelVertex)`。
 */
struct Scene {
    mutable RtDevice dev;
    RawBuf vertices;
    /// 索引化那一路的顶点（4 枚）与索引（6 个 uint32），各自独立 buffer——**不复用** `vertices`：
    /// 复用就得让同一块 buffer 同时是"6 顶点"与"4 顶点"两种解释，读起来分不清哪个 maxVertex 归谁。
    RawBuf corners;
    RawBuf indices;
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE;
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    VkAccelerationStructureKHR blasIndexed = VK_NULL_HANDLE;
    VkAccelerationStructureKHR tlasIndexed = VK_NULL_HANDLE;
    /// 只含实例 0 的第二枚 TLAS。**TC5 的因果激励靠它**：把 heap 槽里那条 AS 描述符的
    /// **内容**从 `tlas` 换成 `tlasReduced`，shader object 与槽号全不变 ⟹ 读数若跟着变，
    /// 才证明"结果来自槽里的描述符"，而不是编译期烘进了 shader object。
    VkAccelerationStructureKHR tlasReduced = VK_NULL_HANDLE;
    std::vector<InstanceSpec> insts;

    explicit Scene(const Fixture& fx, std::vector<InstanceSpec> instsIn = makeInstances(),
        VkDeviceSize stride = sizeof(ModelVertex));
    std::vector<GpuHit> trace(uint32_t rayFlags) const;
    /// 打**索引化**那枚 TLAS（TC7 用；射线集与 `trace` 完全相同）。
    std::vector<GpuHit> traceIndexed(uint32_t rayFlags) const;
    std::vector<GpuHit> traceViaHeap(uint32_t rayFlags,
        VkAccelerationStructureKHR whichTlas) const;
};

/** 把一组位置铺成引擎的 48B 交错 `ModelVertex`（position@0，其余字段填而不读）。 */
template <size_t N>
std::vector<ModelVertex> fillInterleaved(const std::array<glm::vec3, N>& pos) {
    std::vector<ModelVertex> v(pos.size());
    for (size_t i = 0; i < pos.size(); ++i) {
        v[i].position = pos[i];
        v[i].normal = glm::vec3(0.0f, 0.0f, 1.0f);
        v[i].uv = glm::vec2(0.5f);
        v[i].tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
    }
    return v;
}

/// BLAS 输入 buffer 的 usage：构建期只读 + 设备地址（索引与顶点同一条要求）。
/// 🔴 与引擎给索引 buffer 的那份 usage（`eShaderDeviceAddress | eStorageBuffer`，见
/// `kEngineIndexType` 的注释）**不是一回事**——那是 mesh shader 运行期读的 storage buffer，
/// 这是 AS 构建器的输入。本文件自己建的 buffer 自己给 usage。
constexpr VkBufferUsageFlags kBlasInputUsage =
    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
        | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

Scene::Scene(const Fixture& fx, std::vector<InstanceSpec> instsIn, VkDeviceSize stride)
    : insts(std::move(instsIn)) {
    initRtDevice(dev, fx);
    // 顶点用**引擎真实的 48B 交错 ModelVertex** 布局（Q6 的输入）：position@0，其余填而不读。
    const std::vector<ModelVertex> v = fillInterleaved(kLocalPositions);
    vertices = dev.makeBuffer(static_cast<VkDeviceSize>(sizeof(ModelVertex) * v.size()),
        kBlasInputUsage, /*hostVisible=*/true);
    std::memcpy(vertices.mapped, v.data(), sizeof(ModelVertex) * v.size());
    blas = buildBlas(dev, vertices.addr, static_cast<uint32_t>(v.size()), stride, "去索引");
    tlas = buildTlas(dev, blas, insts);

    // ── 索引化那一路（Q8）：4 顶点 + 6 索引，三角形位置与上面逐点相同 ─────────────
    const std::vector<ModelVertex> cornersV = fillInterleaved(kQuadCorners);
    corners = dev.makeBuffer(static_cast<VkDeviceSize>(sizeof(ModelVertex) * cornersV.size()),
        kBlasInputUsage, /*hostVisible=*/true);
    std::memcpy(corners.mapped, cornersV.data(), sizeof(ModelVertex) * cornersV.size());
    const VkDeviceSize indexBytes = sizeof(kQuadIndices[0]) * kQuadIndices.size();
    indices = dev.makeBuffer(indexBytes, kBlasInputUsage, /*hostVisible=*/true);
    std::memcpy(indices.mapped, kQuadIndices.data(), static_cast<size_t>(indexBytes));
    blasIndexed = buildBlas(dev, corners.addr, static_cast<uint32_t>(cornersV.size()),
        sizeof(ModelVertex), "索引化", indices.addr, kEngineIndexType,
        static_cast<uint32_t>(kQuadIndices.size()));
    tlasIndexed = buildTlas(dev, blasIndexed, insts);

    // 缩减版 TLAS 只在多实例场景下存在（TC3 会拿单实例场景复用本结构，那时它是空的）
    if (insts.size() >= 2u)
        tlasReduced = buildTlas(dev, blas, {insts[0]});
}

std::vector<GpuHit> Scene::trace(uint32_t rayFlags) const {
    return runTrace(dev, tlas, packRays(rayFlags));
}

std::vector<GpuHit> Scene::traceIndexed(uint32_t rayFlags) const {
    return runTrace(dev, tlasIndexed, packRays(rayFlags));
}

std::vector<GpuHit> Scene::traceViaHeap(uint32_t rayFlags,
    VkAccelerationStructureKHR whichTlas) const {
    return runTraceViaHeap(dev, whichTlas, packRays(rayFlags));
}

/**
 * 只比**命中事实**七个字段，不比 `echoFlags`。
 *
 * ⚠ 第一版直接 `memcmp(&a, &b, sizeof(GpuHit))`，把"本条用了哪档剔除标志"的回显字段也算进
 * 差异里 ⟹ 两档 dispatch 之间**每条**射线都"不同"，"其余射线逐位不变"这半边判据整个失效
 * （而且是以"全红"的方式失效，反而容易被误读成"装配彻底坏了"）。回显字段是诊断用的，
 * 不是命中事实的一部分。
 */
bool sameHitFacts(const GpuHit& a, const GpuHit& b) {
    return a.hitKind == b.hitKind && a.instanceIndex == b.instanceIndex
        && a.geometryIndex == b.geometryIndex && a.primitiveIndex == b.primitiveIndex
        && a.distanceT == b.distanceT && a.baryU == b.baryU && a.baryV == b.baryV;
}

/** 逐条把 GPU 命中事实与 CPU 闭式对拍；`cullBack` 决定参考实现剔不剔背面。 */
void compareWithClosedForm(const Scene& s, const std::vector<GpuHit>& hits, bool cullBack,
    std::string_view label) {
    REQUIRE(hits.size() == rays().size());
    for (size_t i = 0; i < rays().size(); ++i) {
        const RayCase& rc = rays()[i];
        const CpuHit want = cpuTrace(rc.origin, rc.dir, rc.tMax, s.insts, cullBack);
        const GpuHit got = hits[i];
        INFO(label << " #" << i << " " << rc.what);
        const uint32_t wantFlags = cullBack ? kRayFlagCullBack : 0u;
        REQUIRE_MESSAGE(got.echoFlags == wantFlags,
            "shader 回显的 flags 与本档不符（" << got.echoFlags
                              << " ≠ " << wantFlags << "）⟹ 输入没传到，两侧对照不成立");
        CHECK_MESSAGE(got.hitKind == (want.hit ? 1u : 0u), "命中与否不符：GPU=" << got.hitKind
                              << " 闭式=" << (want.hit ? 1u : 0u));
        if (!want.hit || got.hitKind == 0u)
            continue;
        CHECK(got.instanceIndex == static_cast<uint32_t>(want.instance));
        CHECK(got.primitiveIndex == static_cast<uint32_t>(want.primitive));
        CHECK_MESSAGE(got.distanceT == doctest::Approx(want.t).epsilon(1e-3),
            "距离不符：GPU=" << got.distanceT << " 闭式=" << want.t);
        // 重心坐标不单独比"u/v 两个数"，而是比**重建出的命中点**：那样连"哪一维对应哪个顶点"
        // 的排列错也抓得住（单看两个浮点数，排列错了也可能"看着挺像"）。
        const size_t inst = got.instanceIndex < s.insts.size() ? got.instanceIndex : 0;
        const glm::vec3 dir = glm::normalize(rc.dir);
        const glm::vec3 pRay = rc.origin + got.distanceT * dir;
        const glm::mat4& m = s.insts[inst].transform;
        const uint32_t p = got.primitiveIndex < 2u ? got.primitiveIndex : 0u;
        const glm::vec3 v0 = xform(m, kLocalPositions[p * 3u + 0u]);
        const glm::vec3 v1 = xform(m, kLocalPositions[p * 3u + 1u]);
        const glm::vec3 v2 = xform(m, kLocalPositions[p * 3u + 2u]);
        const glm::vec3 pBary =
            (1.0f - got.baryU - got.baryV) * v0 + got.baryU * v1 + got.baryV * v2;
        CHECK_MESSAGE(glm::length(pRay - pBary) < 1e-2f,
            "重心坐标重建点与射线点差 " << glm::length(pRay - pBary)
                                      << "（u=" << got.baryU << " v=" << got.baryV << "）");
    }
}

}  // namespace

// ── 判据本体（设备级）──────────────────────────────────────────────────────────

TEST_SUITE("gpu") {

TEST_CASE("rt_asm TC1：BLAS/TLAS 装配 + ray query 命中事实 vs CPU 闭式（不剔除）") {
    const Fixture fx;  // 无设备 / 缺 VVL 即抛（**不 skip**，gpu 套件纪律）
    const Scene s(fx);
    const auto hits = s.trace(0u);
    compareWithClosedForm(s, hits, /*cullBack=*/false, "TC1");

    // 阳性锚点（"从未生效"版）：这批射线必须**既有命中也有打空**。全命中或全打空都说明场景/装配
    // 是坏的，而那种情况下逐条对拍可能因两侧同错而假绿。
    size_t hitCount = 0;
    for (const auto& h : hits)
        hitCount += h.hitKind == 1u ? 1u : 0u;
    const bool mixed = hitCount > 0 && hitCount < hits.size();
    CHECK_MESSAGE(mixed, "命中数 = " << hitCount << "/" << hits.size()
                       << "（既不全中也不全空才算激励成立）");

    // Q3 的分辨器：customIndex 写的是 0xAA/0xAB。若读数落在 {0,1} ⟹ CommittedInstanceIndex()
    // 给的是 **TLAS 数组下标**；若落在 {0xAA,0xAB} ⟹ 给的是 customIndex。两种都"能用"，但
    // instanceIndex → objectSlot 的映射写法完全不同，所以必须钉住是哪一种。
    bool allArray = true;
    bool allCustom = true;
    for (const auto& h : hits) {
        if (h.hitKind != 1u)
            continue;
        allArray = allArray && h.instanceIndex < kCustomIndexTag;
        allCustom = allCustom
            && (h.instanceIndex == kCustomIndexTag || h.instanceIndex == kCustomIndexTag + 1u);
    }
    const std::string q3 = allArray ? "= TLAS 数组下标"
                       : (allCustom ? "= instanceCustomIndex" : "= 两者都不是");
    MESSAGE("Q3 读数：CommittedInstanceIndex() " << q3);
    // 不裁决"哪一种"（两种都能用，只是映射写法不同），但**裁决"是不是这两种之一"**：出现第三种
    // 取值 = 语义既不是下标也不是 customIndex，映射会整个写错。
    const bool knownSemantics = allArray || allCustom;
    CHECK_MESSAGE(knownSemantics,
        "instanceIndex 出现了既非数组下标(0/1)也非 customIndex(" << kCustomIndexTag << "/"
                              << (kCustomIndexTag + 1u) << ") 的取值 ⟹ Q3 的语义假设不成立");

    // Q6 的读数：本 BLAS 吃的是 48B 交错 stride。若它其实只认 12B 连续，位置会整体错、TC1 就红。
    MESSAGE("Q6 读数：BLAS 以 stride=" << sizeof(ModelVertex) << "B 交错布局装配，命中全部正确");
}

TEST_CASE("rt_asm TC2：背面剔除与顶点绕序的约定（Q5，两侧各一条）") {
    const Fixture fx;
    const Scene s(fx);
    const auto noCull = s.trace(0u);
    const auto cullBack = s.trace(kRayFlagCullBack);
    REQUIRE(noCull.size() == cullBack.size());

    // 正面（#0 沿 −z）与背面（#9 沿 +z）两条，是这一对的全部区别所在。
    constexpr size_t kFront = 0;
    constexpr size_t kBack = 9;
    INFO("正面射线 #" << kFront << "，背面射线 #" << kBack);
    // 半边一：不剔除时两条**都**命中（否则"剔除导致不命中"会被读成"那条本来就打空"）
    CHECK_MESSAGE(noCull[kFront].hitKind == 1u, "不剔除时正面射线没命中 ⟹ 场景装配就是坏的");
    CHECK_MESSAGE(noCull[kBack].hitKind == 1u, "不剔除时背面射线没命中 ⟹ 场景装配就是坏的");
    // 半边二：剔背面后，正面仍命中、背面必须掉
    CHECK_MESSAGE(cullBack[kFront].hitKind == 1u,
        "剔背面把**正面**也剔掉了 ⟹ 绕序/剔除的约定与假设相反，Q5 的读数要反过来记");
    CHECK_MESSAGE(cullBack[kBack].hitKind == 0u,
        "剔背面之后背面射线**仍命中** ⟹ 剔除标志没生效（A3 变异要抓的就是这个形态）");
    // 其余射线的命中事实必须与不剔除时**逐位相同**（剔除只该影响那一条背面射线）
    for (size_t i = 0; i < noCull.size(); ++i) {
        if (i == kBack || i == kFront)
            continue;
        INFO("第 " << i << " 条：" << rays()[i].what);
        CHECK_MESSAGE(sameHitFacts(noCull[i], cullBack[i]),
            "这一条的命中事实被剔除标志改变了（只该影响背面那一条）");
    }
    compareWithClosedForm(s, cullBack, /*cullBack=*/true, "TC2");
}

TEST_CASE("rt_asm TC3：从 TLAS 拿掉实例 1 —— 只准影响打它的那些射线（因果泄漏恒等式的 RT 版）") {
    const Fixture fx;
    const Scene both(fx);
    std::vector<InstanceSpec> one = makeInstances();
    one.pop_back();
    const Scene single(fx, std::move(one));

    const auto a = both.trace(0u);
    const auto b = single.trace(0u);
    REQUIRE(a.size() == b.size());

    size_t becameMiss = 0;
    size_t unchanged = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        INFO("第 " << i << " 条：" << rays()[i].what);
        // 🔴 第一版在这里断言"原本命中实例 1 的必须变 miss"，**断言写过头了**：拿掉实例 1 之后
        //    射线完全可以改命中实例 0（那正是"取次近"的正确行为，实测第 9 条就是这样）。
        //    正确的判据是**对拍缩减后场景的闭式解**，而不是我对"应该变 miss"的猜测。
        const CpuHit wantB = cpuTrace(rays()[i].origin, rays()[i].dir, rays()[i].tMax,
            single.insts, /*cullBack=*/false);
        CHECK_MESSAGE(b[i].hitKind == (wantB.hit ? 1u : 0u),
            "缩减场景下命中与否不符：GPU=" << b[i].hitKind << " 闭式=" << (wantB.hit ? 1u : 0u));
        if (wantB.hit && b[i].hitKind == 1u) {
            CHECK(b[i].instanceIndex == static_cast<uint32_t>(wantB.instance));
            CHECK(b[i].primitiveIndex == static_cast<uint32_t>(wantB.primitive));
        }
        // 因果这一半仍然严格：**任何**射线都不许还报告实例 1（它已经不在加速结构里了）
        if (b[i].hitKind == 1u)
            CHECK_MESSAGE(b[i].instanceIndex != 1u,
                "拿掉实例 1 之后仍有射线报告命中实例 1 ⟹ 实例边界泄漏，被删的几何仍在贡献命中");
        if (a[i].hitKind == 1u && a[i].instanceIndex == 1u)
            ++becameMiss;
        if (a[i].hitKind == 1u && a[i].instanceIndex == 0u) {
            // 原本命中实例 0 的：命中事实必须**逐位不变**——这是"该附件是交付差的唯一来源"
            // 那半句。实例 1 在实例 0 之后（z=−3 vs z=−1），删掉它不该动任何近处命中。
            CHECK_MESSAGE(sameHitFacts(a[i], b[i]),
                "拿掉实例 1 影响了原本命中实例 0 的射线（#" << i << "）⟹ 装配或 BVH 有跨实例污染");
            ++unchanged;
        }
    }
    // 阳性锚点：激励必须真的存在过——若没有任何一条原本命中实例 1，上面整段循环是空转（假绿）
    CHECK_MESSAGE(becameMiss > 0,
        "没有任何一条射线原本命中实例 1 ⟹ TC3 的判据在空集合上恒真，激励要重设");
    CHECK_MESSAGE(unchanged > 0, "所有射线都命中实例 1 ⟹「其余不变」这半边没测到东西");
}

TEST_CASE("rt_asm TC4：heap + shader object 通路（引擎真正形态）与闭式解一致") {
    const Fixture fx;
    const Scene s(fx);
    const auto viaHeap = s.traceViaHeap(0u, s.tlas);
    compareWithClosedForm(s, viaHeap, /*cullBack=*/false, "TC4");

    // 🔴 与经典 descriptor set 通路**逐字段相同**：两条路唯一的区别就是绑定形态，所以
    // 命中事实必须逐位一致。不一致 = 其中一条路在悄悄改数据，而两侧都可能"看着是对的"。
    const auto viaSet = s.trace(0u);
    REQUIRE(viaSet.size() == viaHeap.size());
    for (size_t i = 0; i < viaSet.size(); ++i) {
        INFO("第 " << i << " 条：" << rays()[i].what);
        CHECK_MESSAGE(sameHitFacts(viaSet[i], viaHeap[i]),
            "同一场景、同一射线，heap 通路与 descriptor set 通路的命中事实不同 ⟹ 绑定通路之一在改数据"
                << "（set: hit=" << viaSet[i].hitKind << " inst=" << viaSet[i].instanceIndex
                << " t=" << viaSet[i].distanceT << " / heap: hit=" << viaHeap[i].hitKind
                << " inst=" << viaHeap[i].instanceIndex << " t=" << viaHeap[i].distanceT << "）");
    }
    // 激励存在性（否则上面整段在空集合上恒真）
    size_t hitCount = 0;
    for (const auto& h : viaHeap)
        hitCount += h.hitKind == 1u ? 1u : 0u;
    const bool mixed = hitCount > 0 && hitCount < viaHeap.size();
    CHECK_MESSAGE(mixed, "heap 通路的命中数 = " << hitCount << "/" << viaHeap.size()
                   << "（既不全中也不全空才算激励成立）");
}

TEST_CASE("rt_asm TC5：换掉 heap 槽里的 AS 描述符内容，读数必须跟着换（阳性锚点）") {
    const Fixture fx;
    const Scene s(fx);
    // 同一个 Scene、同一个 heap、同样的槽号、同样的射线，**只换描述符指向的 TLAS**
    //（缩减版 = 只含实例 0）。若结果不跟着变，说明槽里的内容根本没被读（比如映射在
    // vkCreateShadersEXT 期被驱动缓存成了别的东西），那 TC4 的"一致"就毫无意义。
    const std::vector<InstanceSpec> reduced{s.insts[0]};
    const auto hits = s.traceViaHeap(0u, s.tlasReduced);
    REQUIRE(hits.size() == rays().size());

    size_t hitCount = 0;
    for (size_t i = 0; i < rays().size(); ++i) {
        const RayCase& rc = rays()[i];
        const CpuHit want = cpuTrace(rc.origin, rc.dir, rc.tMax, reduced, /*cullBack=*/false);
        const GpuHit got = hits[i];
        INFO("第 " << i << " 条：" << rc.what);
        CHECK_MESSAGE(got.hitKind == (want.hit ? 1u : 0u),
            "缩减 TLAS 下命中与否不符：GPU=" << got.hitKind << " 闭式=" << (want.hit ? 1u : 0u));
        if (got.hitKind == 1u) {
            ++hitCount;
            // 实例 1 已经不在被指向的加速结构里 ⟹ 报告它 = 读的是旧描述符/旧 TLAS
            CHECK_MESSAGE(got.instanceIndex == 0u,
                "仍报告命中实例 " << got.instanceIndex << " ⟹ 槽里的描述符没换过来");
            CHECK(got.primitiveIndex < 2u);
        }
    }
    // 阳性锚点的另一半：缩减前后必须**确实有差别**，否则"跟着变"没被观察到
    const auto full = s.traceViaHeap(0u, s.tlas);
    size_t differ = 0;
    for (size_t i = 0; i < full.size(); ++i)
        differ += sameHitFacts(full[i], hits[i]) ? 0u : 1u;
    CHECK_MESSAGE(differ > 0,
        "换成缩减 TLAS 后 " << rays().size()
        << " 条射线的命中事实**一条都没变** ⟹ 这条通路根本没在读 heap 槽");
    const bool stillSomeHit = hitCount > 0;
    CHECK_MESSAGE(stillSomeHit, "缩减后全打空 ⟹ 激励退化，上面的逐条对拍无从判起");
}

TEST_CASE("rt_asm TC6：heap 装得下 AS 描述符（步长与地址对齐两条前提）") {
    const Fixture fx;
    const Scene s(fx);
    // 🔴 引擎的 heap 步长公式 = max(bufferDescriptorSize, imageDescriptorSize)，**不含** AS。
    // 而 heap 的属性结构里没有 AS 描述符宽度字段（那是 descriptor **buffer** 的
    // accelerationStructureDescriptorSize），per-type 查询 vkGetPhysicalDeviceDescriptorSizeEXT
    // 才是权威。本机实测：步长 32B、AS 16B ⟹ 装得下。换一台"AS 描述符比 image 还宽"的机器，
    // 这条会红，而那时引擎的 createDescriptorHeap 必须把 AS 宽度也算进 max。
    const uint64_t stride = s.dev.heap.getDescriptorSize();
    if (s.dev.asDescriptorSize > 0) {
        CHECK_MESSAGE(s.dev.asDescriptorSize <= stride,
            "AS 描述符宽 " << s.dev.asDescriptorSize << "B > heap 步长 " << stride
                          << "B ⟹ 引擎的 max(buffer,image) 公式在这台机器上会静默越界");
        MESSAGE("TC6 读数：heap 步长 " << stride << "B ≥ AS 描述符 " << s.dev.asDescriptorSize << "B");
    } else {
        MESSAGE("TC6：vkGetPhysicalDeviceDescriptorSizeEXT 入口取不到，本条退化为只查地址对齐");
    }
    // 刀 2 的编码形态（pAddressRange 装 AS 设备地址）依赖 256 对齐：
    // VUID-VkResourceDescriptorInfoEXT-type-11454
    const VkDeviceAddress a = asDeviceAddress(s.dev, s.tlas);
    CHECK_MESSAGE((a % 256u) == 0u,
        "AS 设备地址 " << a << " 不是 256 的倍数 ⟹ 规范要求的 heap 编码形态在这台机器上不可用");
}

TEST_CASE("rt_asm TC7：索引化 BLAS（引擎内建 cube 同型）与去索引版命中事实逐字段相同") {
    const Fixture fx;
    const Scene s(fx);

    // ── 夹具自证（CHECK 而非 REQUIRE）────────────────────────────────────────────
    // "两版命中事实相同"这条判据的全部力气来自"两版三角形逐点相同"。它现在是构造性的
    //（kQuadCorners 的元素就是 kLocalPositions 的成员），但仍然当场回读一遍——
    // 后来人改坐标时这句话就不再成立，而那时"命中事实不同"会被读成后端坏了。
    // 🔴 用 CHECK 不用 REQUIRE：C2 那种"索引换成另一个置换"的变异若只红在这条自证上，
    // 判据本体（下面的逐字段比对）就没被观察到；CHECK 让两条红都出来。
    for (size_t i = 0; i < kLocalPositions.size(); ++i) {
        const glm::vec3 want = kQuadCorners[kQuadIndices[i]];
        INFO("索引展开的第 " << i << " 点");
        CHECK_MESSAGE(glm::length(want - kLocalPositions[i]) == 0.0f,
            "索引展开后与去索引版第 " << i << " 点不同 ⟹「两版命中事实相同」不成立");
    }

    const auto plain = s.trace(0u);
    const auto indexed = s.traceIndexed(0u);
    REQUIRE(plain.size() == indexed.size());

    // 阳性锚点：激励必须存在（全命中或全打空都让"逐字段相同"在空集合上恒真 = 假绿）
    size_t hitCount = 0;
    for (const auto& h : indexed)
        hitCount += h.hitKind == 1u ? 1u : 0u;
    const bool mixed = hitCount > 0 && hitCount < indexed.size();
    CHECK_MESSAGE(mixed, "索引化版命中数 = " << hitCount << "/" << indexed.size()
                   << "（既不全中也不全空才算激励成立）");

    for (size_t i = 0; i < indexed.size(); ++i) {
        INFO("第 " << i << " 条：" << rays()[i].what);
        // 🔴 本刀最强的判据：索引读错元素宽度 / 索引与顶点错位 / primitiveIndex 语义变了，
        // 三种错法都会让它红，而"AS 能建出来"不会。
        CHECK_MESSAGE(sameHitFacts(plain[i], indexed[i]),
            "索引化版与去索引版的命中事实不同（去索引: hit=" << plain[i].hitKind
                << " inst=" << plain[i].instanceIndex << " prim=" << plain[i].primitiveIndex
                << " t=" << plain[i].distanceT << " u=" << plain[i].baryU
                << " v=" << plain[i].baryV << " / 索引化: hit=" << indexed[i].hitKind
                << " inst=" << indexed[i].instanceIndex << " prim=" << indexed[i].primitiveIndex
                << " t=" << indexed[i].distanceT << " u=" << indexed[i].baryU
                << " v=" << indexed[i].baryV << "）");
        // geometryIndex：一枚 BLAS 里只有一个 geometry ⟹ 命中时恒 0。不是 0 说明场景搭错了
        //（比如误把两枚 geometry 建进了同一个 BLAS），而不是"驱动给了个新语义"。
        if (indexed[i].hitKind == 1u) {
            CHECK_MESSAGE(indexed[i].geometryIndex == 0u,
                "索引化版 geometryIndex = " << indexed[i].geometryIndex << " ≠ 0");
            CHECK_MESSAGE(plain[i].geometryIndex == 0u,
                "去索引版 geometryIndex = " << plain[i].geometryIndex << " ≠ 0");
        }
    }
    // 覆盖自证（C3 的激励本体）：**必须**有射线落在 `primitiveIndex == 1` 上。少了这条，
    // 后来人改射线集把第二个三角形的激励删光时，"只建了第一个三角形"那种错会静默地不再变红
    // ——判据还在，但它已经什么都抓不到了（空集合上的恒真）。
    size_t prim1 = 0;
    for (const auto& h : indexed)
        prim1 += (h.hitKind == 1u && h.primitiveIndex == 1u) ? 1u : 0u;
    CHECK_MESSAGE(prim1 > 0,
        "没有任何一条射线命中 primitiveIndex == 1 ⟹ 第二个三角形没被激励到，C3 类错无从表现");

    // 索引化版**自己**也要与闭式对拍，不能只靠"与去索引版相同"这一条腿（那条腿只说两版一致，
    // 不说一致的那版是对的）。上面的夹具自证成立 ⟹ CPU 参考里那 6 个位置就是索引展开后的三角形。
    compareWithClosedForm(s, indexed, /*cullBack=*/false, "TC7-indexed");

    // 读数落盘（关系引擎该不该为 RT 保留去索引展开的那份顶点：primitiveIndex 与重心坐标在
    // 索引化下**没有**变语义，所以两版可以共用同一份 CPU 闭式对拍，不需要各写一套）
    size_t firstHit = indexed.size();
    for (size_t i = 0; i < indexed.size(); ++i)
        if (indexed[i].hitKind == 1u) {
            firstHit = i;
            break;
        }
    MESSAGE("TC7 读数：索引化与去索引 " << indexed.size() << " 条射线命中事实逐字段相同（命中 "
                                       << hitCount << " / 打空 " << (indexed.size() - hitCount)
                                       << "，其中 primitiveIndex==1 共 " << prim1
                                       << " 条）；geometryIndex 命中态恒 0");
    if (firstHit < indexed.size())
        MESSAGE("TC7 读数（第 " << firstHit << " 条 " << rays()[firstHit].what << "）：去索引 t="
                                << plain[firstHit].distanceT
                                << " prim=" << plain[firstHit].primitiveIndex
                                << " u=" << plain[firstHit].baryU << " v=" << plain[firstHit].baryV
                                << " ／ 索引化 t=" << indexed[firstHit].distanceT
                                << " prim=" << indexed[firstHit].primitiveIndex
                                << " u=" << indexed[firstHit].baryU
                                << " v=" << indexed[firstHit].baryV);
}

// ── TC8：退化三角形（Q7，刀 1 登记的唯一"没做"缺口）────────────────────────────
/**
 * 零面积三角形喂进 BLAS 会怎样？
 *
 * 为什么这是个**工程问题**而不是学术问题：网格简化（meshoptimizer 的 `simplify_permissive`、
 * 以及 LOD 链上的位置-only 简化）**会造出退化三角形**，而 GI 的命中着色要用
 * `cross(dPdu, dPdv)` 求几何法向——一枚被报出来的零面积命中会给法向带来 0/0。
 * 答案只有两种，且**设计后果相反**：
 *   · 永不命中 ⟹ BLAS 输入不需要过滤退化三角形（省一遍网格遍历）；
 *   · 会被命中 ⟹ 必须在装配期剔除，否则远处糊掉的 LOD 会在 GI 里点出亮斑。
 * 所以这条不是"补个覆盖率"，是 5b 装配逻辑的输入条件。
 *
 * 🔴 **阳性锚点是本用例的骨架，不是装饰**：一枚零面积三角形的足迹是**线段或点**（测度为零），
 * 所以"没命中它"天然有一个廉价解释——"小东西本来就打不到"。为了让结论不空转，场景里放一枚
 * **半幅 1e-2 的非零面积**三角形（T2）并让一条射线精确穿过它：这条**必须**命中（REQUIRE）。
 * 它红了就说明"射线太细打不到小三角形"，此时"退化三角形不被命中"这个结论**不成立**，
 * 用例以红结束而不是给一个空转的绿。
 *
 * ⚠ 本用例**不复用 `Scene`**：它把 `kLocalPositions` 写死了。这里直接用自由函数
 *   （`initRtDevice` / `makeBuffer` / `buildBlas` / `buildTlas` / `runTrace`）自建场景 ⟹ 对
 *   TC1…TC7 的夹具**零改动**，本批主判据没有因为补一条缺口而被碰。
 *
 * ## 实测（本机 RADV STRIX_HALO，但结论**不限于本机**——见下）
 *
 * - 构建成功、`[error]` 行数 **0** ⟹ 退化输入不违反任何 VUID。
 * - **0/4 条射线命中退化三角形**，其中两条（`(0.5,0)` 穿共线足迹、`(0.5,0.5)` 穿重合点足迹）
 *   是**精确**打在退化三角形的线段/点上取的。
 * - 锚点成立：面积 `4e-4` 的非零三角形被正常命中（prim=2，t=1.5）⟹ 上面那条不是空转。
 * - 全部命中点的重心坐标有限。
 *
 * 🔴 **这不是"本机驱动如此"，是规范保证**：`acceleration-structure-degenerate-prims` 原文
 * "Degenerate triangles do not generate any intersections."，且它对"退化"的定义是**按分量重合**
 * （"three vertices that have at least two of the (X), (Y), or (Z) components identical,
 * therefore forming a line or point"）——本用例的两枚正好各命中定义的一种（T0 三点 Y/Z 全同、
 * T1 两顶点重合）。⟹ **5b 的装配路径不需要过滤退化三角形**，省一遍网格遍历。
 *
 * 🔴🔴 **但真正会坏 GI 的不是退化，是近退化**：规范只豁免"精确分量重合"，一枚**微小但非零**的
 * 薄片（LOD 链上位置-only 简化的典型产物）**照常求交**——本用例的锚点就是它的存在性证明。
 * 命中它会给出一组数值上病态的重心坐标，而命中着色的几何法向是 `cross(dPdu, dPdv)` ⟹ 分母接近
 * 零。⟹ 结论要反过来用：**别拿"退化不命中"当"简化产物无害"的依据**；病态薄片得由 GI 侧的
 * 法向求交口径兜（本用例只保证有限，不保证良态）。
 *
 * ## 变异 F1…F3（全部实测红；每条还原后重跑基线全绿且 VVL 零 error）
 *
 *   F1 锚点三角形改成共线      → 🔴 红在 `area2(2) > 1e-6`（**前提自检**那行）
 *   F2 T1 改成实心三角形        → 🔴 红在 `area2(1) == 0`（**前提自检**那行）
 *   F3 主判据阈值改成 `>= 4`    → 🔴 红在 `CHECK(notDegenerate)`（**主判据**那行）
 *
 * 🔴 **F1/F2 教的东西比 F3 多**：它们本来是想打主判据的，却先撞在前提自检上——因为两者都改了
 * 几何，而本用例开头就钉着"这两枚的面积必须为零"。**前提自检越严，改输入的变异就越到不了主判据**。
 * ⟹ 方法学：**变异红了要读是哪一行红**；只读颜色会把"前提检查抓住了"误记成"主判据抓住了"。
 * 主判据自身的活性由 F3 单独证（前提全真、只动断言），而它之所以**不可能**被合法输入触发，
 * 是因为规范保证退化不命中——这条断言的存在意义正是"哪天驱动违反规范就会红"。
 */
TEST_CASE("rt_asm TC8：退化三角形（Q7）——零面积输入会不会被命中、会不会挡光") {
    const Fixture fx;
    RtDevice dev;
    initRtDevice(dev, fx);

    // 4 枚三角形（去索引展开 12 顶点 ⟹ primitiveIndex 就是这里的 0..3）：
    //   T0 共线三点：面积 0，足迹 = 线段 {y=0, z=−1, x∈[−1,1]}
    //   T1 两顶点重合：面积 0，足迹 = 线段 {z=−1, (x,y) 从 (0,0) 到 (1,1)}
    //   T2 微小但**非零**面积（半幅 1e-2，z=−1.5）——🔴 阳性锚点
    //   T3 大背景（z=−2，覆盖整个取样区）
    const std::array<glm::vec3, 12> degeneratePositions{{
        {-1.0f, 0.0f, -1.0f}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f, -1.0f},         // T0 共线
        {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f, -1.0f},          // T1 重合
        {-1e-2f, -1e-2f, -1.5f}, {1e-2f, -1e-2f, -1.5f}, {0.0f, 1e-2f, -1.5f},  // T2 微小非零
        {-10.0f, -10.0f, -2.0f}, {10.0f, -10.0f, -2.0f}, {0.0f, 10.0f, -2.0f},  // T3 背景
    }};
    // 闭式自证：两枚退化三角形的有向面积**确实**为零（否则本用例测的根本不是退化输入）
    const auto area2 = [&](size_t t) {
        const glm::vec3 a = degeneratePositions[3u * t];
        const glm::vec3 b = degeneratePositions[3u * t + 1u];
        const glm::vec3 c = degeneratePositions[3u * t + 2u];
        return glm::length(glm::cross(b - a, c - a));
    };
    CHECK_MESSAGE(area2(0) == 0.0f, "T0 面积非零（" << area2(0) << "）⟹ 它不是退化三角形，本用例失效");
    CHECK_MESSAGE(area2(1) == 0.0f, "T1 面积非零（" << area2(1) << "）⟹ 同上");
    // 锚点三角形必须**非零**且非病态（1e-4 量级，远大于 float 在 1.0 附近的 eps）
    CHECK_MESSAGE(area2(2) > 1e-6f, "T2 面积退化成 0 ⟹ 阳性锚点不存在，本用例结论会空转");

    const std::vector<ModelVertex> v = fillInterleaved(degeneratePositions);
    RawBuf verts = dev.makeBuffer(static_cast<VkDeviceSize>(sizeof(ModelVertex) * v.size()),
        kBlasInputUsage, /*hostVisible=*/true);
    std::memcpy(verts.mapped, v.data(), sizeof(ModelVertex) * v.size());
    // 构建本身要成功（`buildBlas` 内部 REQUIRE 尺寸非零）——退化输入不该让构建器罢工
    const VkAccelerationStructureKHR blas = buildBlas(dev, verts.addr,
        static_cast<uint32_t>(v.size()), sizeof(ModelVertex), "退化输入");
    const VkAccelerationStructureKHR tlas = buildTlas(dev, blas, {InstanceSpec{glm::mat4(1.0f), 0u}});

    struct DegenerateCase {
        glm::vec3 origin;
        uint32_t expectPrim;  ///< 期望命中的三角形（0/1 = 退化，2 = 微小锚点，3 = 背景）
        float expectT;
        std::string_view what;
    };
    // 每条射线的 origin 都**精确**落在某个特征点上（沿 −Z 打，tMax = 10）
    const std::vector<DegenerateCase> cases{{
        {{0.0f, 0.0f, 0.0f}, 2u, 1.5f, "同时穿 T0 线段、T1 重合点、T2 中心 ⟹ 锚点：微小非零必须打到"},
        {{0.5f, 0.0f, 0.0f}, 3u, 2.0f, "精确穿 T0（共线退化）的足迹 ⟹ 该打到背景"},
        {{0.5f, 0.5f, 0.0f}, 3u, 2.0f, "精确穿 T1（顶点重合退化）的足迹 ⟹ 该打到背景"},
        {{0.3f, 0.7f, 0.0f}, 3u, 2.0f, "谁都不穿（背景控制，证明场景本身能打到）"},
    }};

    std::vector<GpuRay> raysIn;
    raysIn.reserve(cases.size());
    for (const auto& c : cases) {
        GpuRay g{};
        g.originW = glm::vec4(c.origin, 0.0f);
        g.dirW = glm::vec4(0.0f, 0.0f, -1.0f, 10.0f);
        g.tMaxFlags = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);  // flags = NONE（不剔除）
        raysIn.push_back(g);
    }
    const auto hits = runTrace(dev, tlas, raysIn);
    REQUIRE_MESSAGE(hits.size() == cases.size(), "射线数与结果数不等 ⟹ 读回错位");

    // 🔴 锚点先行（REQUIRE）：它不成立时后面全是空转，不许给绿
    // ⚠ 复合表达式要先落成具名 bool：doctest 对 `a == 1u && b == 2u` 直接
    // static_assert「Expression Too Complex Please Rewrite As Binary Comparison!」
    const bool anchorHit = hits[0].hitKind == 1u && hits[0].primitiveIndex == 2u;
    REQUIRE_MESSAGE(anchorHit,
        "阳性锚点丢失：穿 T2 中心的射线没打到那枚半幅 1e-2 的三角形（hitKind="
            << hits[0].hitKind << " prim=" << hits[0].primitiveIndex
            << "）⟹ 说明小三角形根本打不到，那「退化三角形没被命中」是空转结论，不成立");

    size_t degenerateHits = 0;
    for (size_t i = 0; i < cases.size(); ++i) {
        const auto& h = hits[i];
        INFO("第 " << i << " 条：" << cases[i].what);
        REQUIRE_MESSAGE(h.hitKind == 1u, "完全没命中 ⟹ 背景三角形都没打到，场景是坏的");
        CHECK_MESSAGE(h.distanceT == doctest::Approx(cases[i].expectT).epsilon(1e-4),
            "t=" << h.distanceT << " 与期望 " << cases[i].expectT << " 不符");
        // 主判据：**没有一条**射线报出退化三角形（prim 0/1）
        const bool notDegenerate = h.primitiveIndex >= 2u;
        degenerateHits += notDegenerate ? 0u : 1u;
        CHECK_MESSAGE(notDegenerate, "命中了退化三角形 prim=" << h.primitiveIndex
                                                          << "（t=" << h.distanceT << " u=" << h.baryU
                                                          << " v=" << h.baryV
                                                          << "）⟹ 装配期必须过滤零面积输入");
        // 命中着色会直接吃这两个重心坐标：退化命中若带 NaN，GI 法向就是 NaN
        const bool baryFinite = std::isfinite(h.baryU) && std::isfinite(h.baryV);
        CHECK_MESSAGE(baryFinite,
            "重心坐标非有限（u=" << h.baryU << " v=" << h.baryV << "）⟹ 命中着色的法向会是 NaN");
    }

    MESSAGE("Q7 读数：4 条射线（其中 2 条精确穿过退化三角形的足迹、1 条同时穿过两枚退化 + 锚点）"
            "命中退化三角形的条数 = "
            << degenerateHits << "；微小非零（面积 " << area2(2) << "）正常命中 ⟹ 结论不空转");
}


}  // TEST_SUITE("gpu")

}  // namespace RGL::testing::rtasm
