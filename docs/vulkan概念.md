# Vulkan 概念与设计决策

> **权威文档**：
> - Vulkan spec：<https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html>
>   （VUID 与章节号的最终依据）
> - Vulkan-Docs 源码：<https://github.com/KhronosGroup/Vulkan-Docs>；本地克隆
>   `/home/robin/program/Vulkan-Docs`（在线检索被拦时用）
> - 扩展与能力实测库：<https://vulkan.gpuinfo.org/>
> - 本机能力：`vulkaninfo` + `features.cppm` 的 `queryOptionalFeatures`
>
> **spec 比系统头/loader 新，结构体字段以系统头为准**。本文只记录「我们为什么这样用」，
> 不重复 spec 正文。

## 核心 Vulkan 模式

### Synchronization2
所有屏障均使用 `pipelineBarrier2` + `vk::DependencyInfo`，不再使用旧的 `pipelineBarrier` API。

### Dynamic Rendering（动态渲染）
不使用 Render Pass，通过 `beginRendering` + `RenderingInfo` 直接开始/结束渲染。无需创建 RenderPass 对象，简化了渲染流程。

### ShaderObject（着色器对象）
不再创建 Pipeline，直接通过 `bindShadersEXT` + dynamic state 绑定着色器。省去了 PipelineLayout 和传统 Pipeline 创建流程。

### Push Data
通过 `vkCmdPushDataEXT` 推送 `DrawArgs` 数据到着色器。与 descriptor heap 独立，在 shader 中通过 `[[vk::push_constant]]` 访问。push data 区域大小 ≥256 字节。

### DescriptorHeap
`VmaDescriptorHeap` 管理单个 GPU-visible buffer。Descriptors 通过 `vkWriteResourceDescriptorsEXT` 写入 heap slots（slot 由 `Resources::allocSlot(SlotSegment, name)` 按用途段分配：`geometry` 段（内建几何 + 模型拼接块）、`texture` 段（首槽 = 白纹理契约）、`runtime` 段（scene data / RT 采样槽 / mip-gen / env-prefilter / cull）。几何段连续性断言仍见 `AssetTable::expectedGeometrySlot`；白纹理契约只断言等于纹理段首槽，不再依赖跨段上传顺序。`vkCmdBindResourceHeapEXT` 在渲染前绑定 heap。

### 渲染图（RenderGraph，Phase 6）
帧拓扑从"drawFrame 硬编码三段 + 手写 barrier"升级为**声明 → 编译 → 执行**三层：

1. **声明**（`configs/render_graph.lua`，luacpp 沙箱。**选路只有一条规则**：文件里有
   `attachments`/`passes` 任一键 = 自定义图，否则（含文件缺失，warn 一句）= **内建 deferred 图**；
   段数不在本文件抄写，真相源 = `deferredRenderGraphDesc()` + `renderGraphSelfCheck` 的断言。
   原顶层 `variant` 键与 `RgGraphVariant` 枚举已删——写它 = 启动报错，不静默换渲染路线，
   裁决 → `git:docs/archive/图变体收敛_plan.md` §4）：
   `attachments`（kind=swapchain/depth/offscreen）+ `passes`（outputs/inputs 带 usage、
   load/store/clear、state/drawSource 名字字符串）。纯数据，零 Vulkan handle 零每帧回调。
2. **编译**（`render_graph::compileRenderGraph`，启动期 fail-fast）：结构校验
   （读先于写/同 pass 读写冲突/DontCare 后仍被使用/usage 与 kind 匹配/blit 拓扑/
   swapchain 必须被写）+ **barrier 自动推导**——每个 attachment 一条"上次 usage"游标，
   跨 pass 转换按查表物化：

   | usage | layout | stage | access |
   |---|---|---|---|
   | colorWrite | ColorAttachmentOptimal | ColorAttachmentOutput | ColorAttachmentWrite |
   | depthWrite | DepthStencilAttachmentOptimal | EarlyFragmentTests | DepthRead\|DepthWrite |
   | sampleRead | ShaderReadOnlyOptimal | AllGraphics | ShaderRead |
   | transferRead | TransferSrcOptimal | Transfer | TransferRead |
   | transferWrite | TransferDstOptimal | Transfer | TransferWrite |

   **帧首规则**：swapchain/depth = oldLayout `eUndefined` + src TopOfPipe/eNone（内容按
   loadOp 重建，与图化前实践逐位一致）；offscreen 持久图 = 执行器跨帧追踪的真实布局
   （帧间已由 fence 同步，src 仍 TopOfPipe）。**跨 render pass 实例 LOAD 的执行依赖** =
   同布局也发 identity barrier（写→写；读→读跳过——写后的首条 read barrier 传递覆盖
   后续所有读者）。帧末 present 转换 src 由 swapchain 最后 usage 派生，submit
   waitStage = 命令流首个 swapchain barrier 的 dstStage（直渲图 ColorAttachmentOutput、
   blit 上屏图 Transfer——旧手工特判被机制接管）。
3. **执行**（`Renderer::drawFrame` 盲循环）：逐 pass `emitBarriers`（物化 +
   `attachmentLayouts` 追踪推进）→ `beginRendering`（逐 pass 附件）→
   `applyDynamicState(pass.state)` → 段内逐 draw（`pass.drawSource`→FrameDrawList
   段边界）→ `endRendering`；blit pass = transferRead→transferWrite 整幅拷贝。
   **图的边界**：heap host-write barrier、scene staging copy、heap 绑定、acquire/present
   信号量与双 fence 帧槽 = 数据通路/时序基础设施，不入图。

设计定位：Frostbite 第一代全自动图只保留核心一条（自动 barrier），aliasing/pass
fusion/多线程录制不做——与 GDC 2022 "The Future of Render Layers"（API-tight）收敛
方向一致。验收 = 图化后截图与旧硬编码路径 **BIT-IDENTICAL**（headless swapchain 回读
sha256 对账，基线 71e50427）；`renderGraphSelfCheck()`（无 GPU）main 启动期常跑。

---

## 着色器缓冲访问

### 三种缓冲访问方式的分工（2026-10-13 换轨：scene data 已全量类型化）

Descriptor heap 模式下 shader 侧缓冲访问的**现状**是三种方式并存，按"要不要每帧换绑 /
元素是否同构"选，不是按历史习惯：

| 数据类型 | 访问方式 | 原因 |
|---|---|---|
| 每绘制小数据（MVP、光源数等） | **Push Data** | ≤256B，零 descriptor 开销，最快 |
| **scene data 全部 12 个区** | **`ConstantBuffer<T>`（UBO）/ `StructuredBuffer<T>`（SSBO）**，binding 22–33 | 布局由反射契约给，shader 侧**一个字节数都不写**；`sceneData` 全区 `ByteAddressBuffer` 已退役（R6 永久禁止，见下） |
| 同构表（簇化产物、cull 私有表、IZB 链表、顶点/索引池） | **ByteAddressBuffer** | 仍是手写字节偏移——**这是遗留，不是设计**；逐条归属见 `git:docs/archive/constantbuffer_迁移计划.md` §9.10 |

**scene data 为什么可以全量类型化**（三条机制，别再重新推一遍）：一个物理 buffer + **N 条
子范围描述符**（拆描述符不拆 buffer，VUID-…-12350/12351 允许 buffer 内非零偏移）⟹ 每帧 CPU
代价增量 = 0；mapping 按 **SPV 实际声明的 binding** 过滤 ⟹ 新增 binding 不需要在 C++ 侧登记
消费者；布局原地重排到 **256B 对齐** ⟹ 迁移期零数据复制。全过程与每批实测 →
`git:docs/archive/constantbuffer_迁移计划.md` §9。

### StructuredBuffer 的 stride：旧结论已被实测推翻（2026-10-12）

**旧结论（错）**：「HLSL `StructuredBuffer<T>` 强制元素 stride ≥16 字节对齐，与 C++
`sizeof(T)` 不一致，导致静默数据损坏」——那是 **std430 口径**的行为，不是这种访问方式的固有属性。
项目全量带 `-fvk-use-scalar-layout`（`cmake/RglSlang.cmake` 的 `SLANG_FLAGS` 唯一声明点），
scalar layout 下 `ArrayStride` **就是** `sizeof(T)`：同一个 `struct { float3; float3; }`
（`sizeof` 24），带 scalar layout 编出 `ArrayStride 24`、不带编出 `32`。

**现行边界**：`StructuredBuffer<T>` 的 `T` **必须是反射契约类型**（`R3`，集合机械取自
`rgl/generated/*_types_generated.cppm`），且 `ArrayStride == sizeof` 由 **`R4`**
（`tools/check_spirv_stride.py`，每次 `just build` 现场编探针对账）+ 设备端往返
（`just test-gpu -tc="*stride*"`，stride 8 / 44）两道护栏守着。无契约的裸 struct 仍然红。
完整实测与理由 → `git:docs/archive/constantbuffer_迁移计划.md` §8。

> 本节保留的理由：`ByteAddressBuffer` 在**同构表**上仍是现状形态（49 条裸偏移，逐条归属见
> 迁移计划 §9.10），但它现在是**选择/遗留**而不是**被迫**——把它当"因为 StructuredBuffer
> 会静默错位所以不能用"读，就把那条已被推翻的理由又续了一年。

### 为什么 scene data 用 UBO/SSBO、别处还留 ByteAddressBuffer

旧结论"UBO 的缓存优势可忽略、ByteAddressBuffer 已覆盖所有场景"**已被推翻**：真正的理由从来
不是性能，而是**类型化把布局从人肉双源变成反射契约**——`objectDraws[i].baseColor` 写错字段名是
编译错误，`sceneData.Load4(525312u + 16u)` 写错数字是**静默读错行**。scene data 已按这条换完。
剩下的同构表（簇化 / cull 私有 / IZB / 顶点池）留着字节偏移是**遗留债**：它们的元素类型还没进
反射契约，且各自的越界判据不在 scene data 那条线上（`R5` 棘轮只准减不准增，`R6` 已把
`sceneData` 全区读永久封死）。

---

## 设计决策

### GPU 评分：`pickPhysicalDevice`

评分权重：`coreCount * 1000 + vramGB * 10 + discrete(+500) / integrated(+200)`

流处理器数量是性能的决定性指标，其次是显存，最后是 GPU 类型。这避免了高端核显被误排到弱独显之后（例如高端 iGPU 搭配入门级亮机卡）。

### Present Mode：窗口 `eImmediate` / headless `eFifo`

直接返回 `eImmediate`，不可用则抛异常。

headless 模式（`VK_EXT_headless_surface`，present 为 no-op）无 eImmediate，走 `selectHeadlessPresentMode`：优先 `eFifo`，回落首个可用（vkswapchain.cppm）。

在 Wayland 下，compositor 已管理 triple-buffering 和帧同步。`eImmediate` 是正确选择，无需回退。

**双模式开关（批 9.3，2026-09-27）**：`configs/runtime.lua` 的 `present_mode = "immediate"|"fifo"`
（默认 immediate = 上述现状）。窗口路径 `vkswapchain::createPresentMode` 按偏好分支（fifo = find
eFifo，spec 必保；immediate = 原硬要求路径）；headless 忽略此键恒 eFifo。用途 = phase9 9.4 需
FIFO vs eImmediate 对比证据（决策记录见 `phase9_plan.md` §9 D5，修订 archive 2026-09-01
"不加开关"）。

**批 9.4 判定（本机 forward 1280×720 / RADV Strix Halo / 165 Hz）**：两模式的帧墙钟与 IPD
分布**在噪声内重合**（avg 7.10 ms vs 7.10 ms）且 `drop` 双零——因为本机是 CPU-bound
（CPU 录制 7.03 ms > GPU 2.98 ms），帧率被 CPU 压到 ≈141 fps **低于**刷新率，FIFO 的 vsync
背压根本没触发。故**当前不需要帧率上限/CPU pacing**；开关保留作为"负载形态变化后的复测入口"
（Phase 11 阴影若把成本推向 GPU 侧则需复测）。完整判定链 = `git:docs/archive/phase9_plan.md` §10。

### Swapchain 图像数量：Wayland 不加 1

Wayland compositor（如 KWin）自身维护 triple-buffer。额外 +1 会变为 quadruple-buffer，增加不必要延迟。X11 仍 +1 以保持向后兼容。

### Viewport Y 轴翻转

`viewport(0, height, width, -height, 0, 1)` 反转 Y 轴。

Vulkan NDC 的 Y 轴向上，窗口/屏幕坐标向下。翻转后视图与预期坐标系一致。

### 双 Fence：inFlight + present

使用两套 fence（`inFlightFences` + `presentFences`），而非单 fence。

**问题：** 在 triple-buffer swapchain（KWin）下，单 fence 附加于 `queueSubmit` 无法追踪异步的 `presentKHR`。fence 信号时 present 可能仍在等待，导致 semaphore 重用违规（VUID-00067）。

**方案：** 利用 `VK_KHR_swapchain_maintenance1`：
- `inFlightFences` — 附加于 `queueSubmit`，追踪 command buffer 完成
- `presentFences` — 通过 `SwapchainPresentFenceInfoEXT` 附加于 `presentInfo.pNext`，追踪 present 完成

`beginFrame` 开始时同时等待两个 fence；但 **reset 必须放在 acquire 成功后**（本帧确认会提交并重新 signal 才 reset）。若先 reset 再 acquire，acquire 超时返回 `skipped` 时本帧不提交、无人 signal fence，下一帧会永久等待（Intel ANV Wayland 实测；详见 `docs/Intel_B50_Wayland卡死排查.md`）。

### PresentFenceInfoKHR

使用 `vk::SwapchainPresentFenceInfoEXT`（`SwapchainPresentFenceInfoKHR` 的 typedef 别名）于 `presentInfo.pNext`。

现代同步方式，利用 `VK_KHR_swapchain_maintenance1` 实现更干净的 present 端 fence 追踪。EXT 和 KHR 的 sType 值相同。

### DrawArgs 布局规则

所有 slangc 编译（反射 + SPV）统一 `-fvk-use-scalar-layout`（scalar 布局）：DrawArgs 全字段 4 对齐、零 padding，与 C++（glm 自然对齐）逐字段一致。**Phase 7b+ bindless 化后（2026-09-10，`4283b67`）DrawArgs 只剩 `objectIndex@0`（4B）**——原先的 mvp@0 / totalTriangles@64 / vertexOffset@68 / baseColor@72 / roughnessMetallic@88 / objectIndex@96（共 100B）已全部迁入 scene data per-object 表（`scene.slang` readObjectMvp / readObjectDraw），push 不再带它们。尺寸由 `material_types_generated` 的 `static_assert(sizeof(DrawArgs) == 4)` 钉死（漂移即编译错，消息 "Size of C++ struct DrawArgs does not match shader reflection!"；逐字段偏移则由 `material_schema.lua` 与 slangc 反射 JSON 比对）。运行时错配症状 = shader 从 push data 读到垃圾（静默画面错，非校验错误）。**历史尺寸口径**（旧文档/日志里出现的 100B / 36B 是当时的实测值：100B→NV 驱动约 112 条序列挂死、36B（去 mvp）→约 1200 条挂死、4B→1591 全量不崩，见 `material.slang` 头注释与 `git:调试历史` 2026-09-10 条目）。

### Matrix 布局

Slang 面向 Vulkan/SPIR-V 时 `float4x4` 默认为 column-major，与 `glm::mat4` 一致。`mul(M, v)` 严格计算 `M×v`（列向量）。**两端内存布局相同，直接透传，切勿 `glm::transpose()`**。

### 帧首丢弃规则 `oldLayout = eUndefined`（原 colorToDrawBarrier）

Swapchain image 第1帧 layout 为 `Undefined`（刚创建），帧2+ 为 `PresentSrcKHR`。`eUndefined` 作为 `oldLayout` 在 spec 中**唯一正确**——它覆盖两种状态，无需分支判断。

渲染图化后该规则由 `compileRenderGraph` 的 frameStartDiscard 固化（swapchain/depth 帧首 oldLayout = eUndefined + src TopOfPipe/eNone），执行器按 `plan.oldLayoutDiscard` 发射（vkrenderer emitBarriers）。

### Push Data 无需显式 mapping

`[[vk::push_constant]]` 在 descriptor heap 模式下不需要显式 mapping。Spec 3.4.1 明确说明 push constants 以旧方式访问，只是不再需要构建 pipeline layout。
