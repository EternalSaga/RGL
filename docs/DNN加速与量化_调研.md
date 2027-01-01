# DNN 加速与量化调研（FSR 加 DNN 的 Vulkan / Slang 路径）

> **状态：2026-12-31 调研，只落文档/参考资料，不改代码**（可微训练由另一 session 推进）。
> 目标：回答「以后改 FSR 加 DNN 时，怎么通过 SPIR-V + Slang 调用原生张量加速设施
> （tensor core / WMMA / XMX 一类的 cooperative matrix），int8 / fp8 怎么用；AMD 最低支持
> RDNA3.5、没有 FP8，量化策略怎么定」。
>
> 配套参考文件：`docs/参考资料/dnn加速与量化/`（SPIR-V / Vulkan / Slang 规范与量化论文）；
> 设备实测记录：`docs/参考资料/dnn加速与量化/设备实测_2026-12-31.md`。
> 相关：`docs/FSR纳入自身_规范.md`（可替换节点契约/8 pass 现状/§8 移交项）、
> `docs/上采样可微训练_plan.md`（GT、可微、参数/权重分层、QAT/STE 后续项）、
> `docs/架构.md` §5（渲染图=计算图）、`docs/FSR输入契约.md`。

---

## 0. 结论摘要

1. **Vulkan 没有 CUDA/TensorRT 式名册 API；跨厂商调用张量核心的唯一标准入口是
   `VK_KHR_cooperative_matrix` + `SPV_KHR_cooperative_matrix`**（GPU 上表现为 NVIDIA
   tensor core / Intel XMX / AMD WMMA）。它只暴露核心的矩阵乘加（`OpCooperativeMatrixMulAddKHR`）、
   加载/存储与 shape 枚举，不暴露厂商内部 tensor core API；也不需要把权重/推理交给外部库。
2. **最低支持口径（AMD RDNA3.5）下，可移植的矩阵类型只有 FP16 与 INT8/UINT8**：
   - RDNA3.5 WMMA 支持 F16 / BF16 / IU8 / IU4，**没有 FP8**（RDNA4 才加入 FP8/BF8）；
   - Intel Arc Pro B50 有 FP16 / BF16 / INT8 cooperative matrix，**没有 FP8**；
   - NVIDIA RTX 5090 有 FP16 / BF16 / INT8 / FP8 cooperative matrix。FP8 只能当 **NVIDIA/RDNA4
     可选快路径**，不能作为基线依赖。
3. **三家 shape 不一样，不能硬编码 16x16x16**：本机实测 NVIDIA 有 16x16x16（fp16）、16x16x32（int8）、
   16x16x32（fp8）；Intel 是 **8x16x16（fp16/bf16）、8x16x32（int8）**；RDNA3/3.5 公开实测为
   16x16x16（fp16、int8，K=16）。实现必须查 `vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR`
   并按设备编译/选择 shape 变体；未列出的 shape 是未定义行为，不能「编译过了就发」。
4. **Slang 2026.22.1 已原生支持**：`linalg.CoopMat<T, MemoryScope.Subgroup, M, N, Use>` +
   `coopMatMulAdd` + `Load`/`Store` 直接生成 `OpTypeCooperativeMatrixKHR` /
   `OpCooperativeMatrixMulAddKHR` / `SPV_KHR_cooperative_matrix`；FP16、INT8、FP8（E4M3/E5M2）
   本机探针均编译且 `spirv-val` 通过；`dot(int8_t4)` 直接生成 `OpSDot`（DP4A 回退可用）。
5. **接进本仓前必须补的 Vulkan 能力位**（当前都不在 `kdx/features_config.json`）：
   - `VK_KHR_cooperative_matrix` 扩展 + `cooperativeMatrix` feature；
   - `VkPhysicalDeviceVulkanMemoryModelFeatures::vulkanMemoryModel`——Slang 用 `CoopMat` 会自动
     启用 `vk_mem_model`，探针确认生成 `OpCapability VulkanMemoryModel` +
     `SPV_KHR_vulkan_memory_model`，不开该 feature 会在 `vkCreateShadersEXT` 被拒；
   - `shaderInt8`、`storageBuffer8BitAccess` / `uniformAndStorageBuffer8BitAccess`（int8 从 buffer
     加载；经 groupshared 中转可少一项，但三设备都支持，建议开）；
   - `shaderFloat16` 目前被 `probeShader16Supported` 绑在 `shaderInt16` 上（FSR 3.1.4 的前置条件），
     DNN 路径应独立探测；若从 buffer 直接 Load half 还要 `uniformAndStorageBuffer16BitAccess`
     （当前只开了 `storageBuffer16BitAccess`）；
   - `shaderIntegerDotProduct`（DP4A 回退）；可选 `VK_EXT_shader_float8` +
     `shaderFloat8`/`shaderFloat8CooperativeMatrix`（仅 NVIDIA/RDNA4 快路径）。
6. **量化主线**：
   - **先 FP16（FP32 累加）打通**——三设备 min 目标全支持，精度/调试最稳；
   - **生产目标走 INT8 全量化（权重+激活，INT32 累加，FP32 epilogue 反量化）**——RDNA3.5、
     Intel B50、NVIDIA 全支持；AMD 官方 FSR Upscaling 4.1.2 也是 RDNA3/RDNA3.5（以及 RDNA2）
     跑 **INT8 模型**、RDNA4 才跑 **FP8 模型**，直接印证「基线 INT8 + FP8 可选」；
   - **FP8 只做可选快路径**（NVIDIA 5090 / RDNA4），单独训练/导出的模型，不做默认依赖；
   - **DP4A 降级**用于没有 cooperative matrix 的设备（例如本机 RDNA2 核显/旧卡）；
   - 训练侧 FP32 master + STE 假量化 / QAT（可学习 scale），ONNX/框架训练与 Slang 推理解耦；
     量化激活逐通道/逐 tile 动态 scale，HDR 输入/首尾层与残差保留 FP16/FP32，别把整张
     HDR 特征图压成单一 per-tensor int8。
7. **接入形态建议**：作为 `upscale` 角色下的**新目录实现**（如 `upscale.fsr_dnn`，`ownedPasses`
   多 compute pass）落地，不动默认 `upscale.fsr_own`/`aa.fsr` 的 8 pass 与现有逐位锚；权重为
   resident 只读 buffer（二进制 sidecar），激活/中间量走图属附件或图属 buffer，屏障/布局由
   图计划发；能力不满足时在 plan/feature 层结构化选路（DNN→DP4A fallback→保留 8 pass），
   不静默派发未支持 shape。默认是否翻到 DNN 必须另走 A/B + 用户验收。

---

## 1. 原生张量加速设施与三设备事实

### 1.1 Vulkan 入口 = cooperative matrix

- `VK_KHR_cooperative_matrix`（ratified，rev 2）提供 `vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR`，
  枚举设备支持的 `(M, N, K, A/B/C/Result 类型, saturatingAccumulation, scope)` 组合。
- SPIR-V 侧对应 `SPV_KHR_cooperative_matrix`：`OpTypeCooperativeMatrixKHR`、
  `OpCooperativeMatrixLoadKHR` / `StoreKHR`、`OpCooperativeMatrixMulAddKHR`，
  capability 名 `CooperativeMatrixKHR`；扩展允许 shape/scope 用 specialization constant，
  但不同 shape 仍必须在驱动枚举范围内。
- 这一层**只覆盖矩阵乘加**；卷积要靠 implicit GEMM / im2col 折叠成 `M×N×K`，逐元素/归一化/
  激活用普通 compute 或融进 GEMM epilogue。NVIDIA 的 `VK_NV_cooperative_matrix2` /
  `VK_EXT_cooperative_matrix_maintenance1` 提供更灵活的 shape、workgroup scope、tensor
  addressing、reduce/convert/transpose 等高级能力；本机 NVIDIA 与 Intel 都广告
  `VK_NV_cooperative_matrix2`（Intel 通过 RADV/anv 的 Mesa 实现），AMD RDNA3.5 没有；
  **可作为后续优化，不作基线**。
- 不应走的路：CUDA/TensorRT/oneDNN/OpenVINO 外部库会绕开渲染图、跨厂商不一致、与
  `docs/FSR纳入自身_规范.md` 的图边界/零挂载默认冲突；Vulkan 的 `VK_ARM_tensors/data_graph/TOSA`
  等也不是本仓三设备/当前驱动可用的通用路径。

### 1.2 本机三设备实测（2026-12-31，`vulkaninfo --show-all`）

完整记录见 `docs/参考资料/dnn加速与量化/设备实测_2026-12-31.md`。要点：

| 设备 | cooperative matrix | 实测支持类型/shape | FP8 | BF16 | 备注 |
|---|---|---|---|---|---|
| NVIDIA RTX 5090 | `VK_KHR_cooperative_matrix` + `VK_NV_cooperative_matrix2` + maintenance1 | FP16：16x16x16、16x8x16、16x8x8（C/Result=f16/f32）；INT8/U8：16x16x32、16x8x32→s32/u32；BF16：16x16x16→f32；FP8 E4M3/E5M2：16x16x32→f16/f32 | 有 | 有 | 21 条属性，全部 subgroup scope |
| Intel Arc Pro B50 | `VK_KHR_cooperative_matrix`（还广告 `VK_NV_cooperative_matrix2`） | FP16/BF16：**8x16x16**；INT8/U8：**8x16x32**→s32/u32 | 无 | 有（type/dot/coopMat） | M=8、N=16，与 NVIDIA 不同 |
| AMD 9950X 核显（RADV RAPHAEL，RDNA2） | **无** | — | 无 | 无 | 低于用户最低标准 RDNA3.5，仅作主机现状记录；有 4x8bit packed dot（DP4A） |

**测试矩阵缺口**：当前主机 AMD 是 RDNA2，不暴露 cooperative matrix，不能验证 RDNA3.5；
需要在 Strix Halo / Strix Point（RDNA3.5）或 RDNA3 离散卡上再跑一次
`vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR` + 最小 GEMM 探针。按公开 Mesa 实测
（RDNA3 Navi32，Mesa 26.2），RADV 对 RDNA3 的 coop matrix 枚举是 **16x16x16** 的
FP16 与 S8/U8→S32（含 saturating 变体），且**未暴露** `VK_KHR_shader_bfloat16` /
`VK_EXT_shader_float8`；RDNA3.5 的 shape/扩展需实机确认，本调研按「FP16+INT8 16x16x16」做保守规划。

### 1.3 AMD RDNA3.5 的目标口径

- AMD 官方 RDNA3.5 ISA：WMMA 覆盖 F16、BF16、IU8、IU4（与 RDNA3 同类），**没有 FP8/BF8**；
  FP8/BF8 WMMA 是 RDNA4（gfx12）新增（公开 ISA/ROCm 资料称 16x16x16 FP8/BF8）。
- RADV 自 Mesa 23.3 起对 GFX11+（RDNA3 及更新）暴露 `VK_KHR_cooperative_matrix`，底层用 WMMA；
  RDNA3.5（gfx115x）与 RDNA3 共享同一代 WMMA 指令（ROCm 博客明确 FP16 kernel 同一二进制服务
  gfx1100 与 gfx1151）。
- **AMD 官方 FSR Upscaling 4.1.2（GPUOpen，2026-10-28）的模型分档**——与本次量化结论同向：
  - Radeon RX 9000（RDNA4）：**Full FP8**；
  - RX 7000（RDNA3）/ Ryzen AI Max 300/400（RDNA3.5 Strix Halo/Gorgon Halo）：**Full INT8**；
  - Ryzen AI 9 300/400（RDNA3.5 Strix Point 等受限核显）：更小的优化 **INT8** 模型；
  - RX 6000（RDNA2）后来也支持 **Full INT8**（走 DP4A 类整数路径）。
  ⟹ 这正说明「FP8 不是跨厂商基线，INT8 才是 RDNA3.5 上已有产业先例的主力精度」。

### 1.4 可选高级扩展（只做后续优化）

- `VK_EXT_cooperative_matrix_maintenance1`：`vkGetPhysicalDeviceCooperativeMatrixProperties2EXT` 可按
  subgroup/workgroup 大小查属性；reductions/conversions/per-element/coordinate。本机仅 NVIDIA 暴露。
- `VK_NV_cooperative_matrix2`：可变 shape、workgroup scope、tensor addressing/block load（依赖
  `SPV_NV_tensor_addressing`）。本机 NVIDIA/Intel 广告，AMD 无；Slang 侧对应
  `cooperative_matrix_2` 等 capability 与 `CoopMat` 的 Transpose/Reduce/MapElement 等方法。
- `VK_VALVE_shader_mixed_float_dot_product`：`OpFDot2MixAcc32VALVE` / `OpFDot4MixAcc32VALVE`
  等混合浮点点积；本机 AMD RDNA2 也广告该扩展，但它是点积增强，不是矩阵单元；没有 coop
  matrix 时的可选微优化，不是基线。文件已收入参考资料。

---

## 2. Slang + SPIR-V 的落地方式

### 2.1 Slang 已支持的能力（2026.22.1 实测）

- 核心 API（`import linalg`/`using namespace linalg`，标准库内置）：
  - `CoopMat<T, MemoryScope.Subgroup, M, N, CoopMatMatrixUse::MatrixA|MatrixB|MatrixAccumulator>`；
  - `coopMatMulAdd<ResultT, saturating>(A, B, C)`；
  - `Load<CoopMatMatrixLayout::RowMajor|ColumnMajor>` / `Store<...>`（支持
    `ByteAddressBuffer`/`StructuredBuffer`/`RWStructuredBuffer`/`groupshared`/指针）；
  - `MemoryScope.Subgroup` 要求整 subgroup 处于一致控制流（不能带发散分支做 coop 运算）。
- 本机 2026.22.1 临时探针结果（`/tmp` 编译 + `spirv-val`，未写仓库）：
  - FP16：生成 `OpTypeCooperativeMatrixKHR`、`OpCooperativeMatrixMulAddKHR`、
    `SPV_KHR_cooperative_matrix`、`SPV_KHR_vulkan_memory_model`；
  - INT8（S8×S8→S32，16x16x32）：生成 `OpCapability Int8`、带 signed operand mask 的
    `OpCooperativeMatrixMulAddKHR`；从 `ByteAddressBuffer` Load 时生成
    `UniformAndStorageBuffer8BitAccess`；
  - FP8（E4M3，16x32 × 32x16→16x16 FP32）：生成 `Float8EXT`、
    `Float8CooperativeMatrixEXT`、`SPV_EXT_float8`；`spirv-val` 通过；
  - `dot(int8_t4, int8_t4)`：生成 `OpSDot` + `DotProduct` + `SPV_KHR_integer_dot_product`；
  - 从 `ByteAddressBuffer` 直接 Load half 会额外生成 `UniformAndStorageBuffer16BitAccess`；
    改用 `groupshared` 中转则只保留 `Float16` + `CooperativeMatrixKHR`（但需要显式同步/
    屏障，且仍需 `shaderFloat16`）。
- Slang 编译参数：
  - 仓库当前 `SLANG_FLAGS` 是 `-target spirv -capability spvDescriptorHeapEXT -profile sm_6_6+spirv_1_6 -fvk-use-scalar-layout`；
    它**不包含** coop matrix / fp8 / bf16 capability。用 `CoopMat` 时 Slang 会隐式升级 profile
    并打 `E41012` 警告；应给 DNN shader 配方显式加 `-capability spvCooperativeMatrixKHR`
    （FP8 再加 `-capability spvFloat8EXT`；BF16 再加 `-capability spvBFloat16KHR`），并考虑对
    DNN 配方加 `-restrictive-capability-check` 把缺能力变成硬错误（探针实测缺 capability 时变 E41013）。
  - `CoopMat` 会让 Slang 自动启用 Vulkan memory model（`SPV_KHR_vulkan_memory_model` /
    `OpCapability VulkanMemoryModel`），与 `-profile sm_6_6+spirv_1_6` 兼容；但设备侧必须
    启用 `vulkanMemoryModel` feature（见 §2.2）。
  - `CoopMat` 的 shape 是模板字面量；不同厂商 shape 不同 ⟹ 每个 shape family 编一份变体
    （可复用仓里既有的泛型特化/`-specialize` 机制，把变体登记进 shader manifest），运行期按
    `vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR` 选变体。不要用「NVIDIA 16x16x16
    编过了就在 Intel/AMD 上跑」——未列出 shape 未定义。
  - FP8 注意：SPIR-V 规范限制 `Float8E4M3/E5M2` 只能用于常量/内存/转换/`OpCooperativeMatrixMulAddKHR`
    等有限指令，不能做普通算术；缩放/反量化要转 float。另 Slang issue #14766 记录
    `FloatE4M3` 在 **GLSL emitter** 会崩——保持直接 SPIR-V 发射（默认 `-emit-spirv-directly`），
    不要对 FP8 走 `-emit-spirv-via-glsl`。

### 2.2 设备启用清单与本仓现状缺口

| 项 | 用途 | 三设备支持？ | 本仓当前状态 |
|---|---|---|---|
| `VK_KHR_cooperative_matrix` 扩展 | 设备/属性入口 | NVIDIA/Intel 有；RDNA3.5 预期有（本机 RDNA2 无） | 未启用，需要新扩展 + 可选能力探测 |
| `VkPhysicalDeviceCooperativeMatrixFeaturesKHR::cooperativeMatrix` | SPIR-V `CooperativeMatrixKHR` 前置 | 同上 | 未启用 |
| `VulkanMemoryModelFeatures::vulkanMemoryModel` | Slang `CoopMat` 自动发 `VulkanMemoryModel` capability | 三设备均 true | **未启用**（`features_config.json` 无此位）；不开会在建 shader object 时被拒 |
| `shaderInt8`、`storageBuffer8BitAccess`、`uniformAndStorageBuffer8BitAccess` | int8 类型/buffer 加载 | 三设备均 true | `shaderInt8`/8bit storage **未启用**（当前只启用了 16bit 的 `storageBuffer16BitAccess`） |
| `shaderFloat16` + `uniformAndStorageBuffer16BitAccess` | fp16 矩阵/加载 | 三设备均 true；当前 `storageBuffer16BitAccess` 已开，`uniformAndStorageBuffer16BitAccess` 未开 | `shaderFloat16` 现在从属于 `shaderInt16` 探测（FSR 3.1.4 口径），DNN 应独立探测 |
| `shaderIntegerDotProduct` | `OpSDot`/`OpUDot`（DP4A 回退） | 三设备均 true（4x8 packed signed/unsigned accelerated） | **未启用** |
| `VK_EXT_shader_float8` + `shaderFloat8`/`shaderFloat8CooperativeMatrix` | FP8 快路径 | 仅 NVIDIA 5090（RDNA4 硬件有 FP8，但本机无 RDNA4；Intel 无） | 未启用，按可选能力探测 |
| `VK_KHR_shader_bfloat16`（`shaderBFloat16Type`/`CoopMat`） | BF16 可选 | NVIDIA/Intel 有；AMD RADV RDNA3 公开实测无，RDNA3.5 待实机核 | 不作为基线依赖 |
| `VK_EXT_cooperative_matrix_maintenance1` / `VK_NV_cooperative_matrix2` | 高级 shape/reduction/conversion/tensor addressing | NVIDIA（及 Intel 的 NV2 广告）；AMD 无 | 后续优化，可选 |

**图能力门**：现有 `RgCapabilityKey::fsrUpscaler` 只由 `shader16Supported()` 决定
（`kdx/gfx/vkdevice.cppm`）。DNN 实现需要自己的设备能力对象（至少：coop matrix + 类型/
shape 列表 + memory model + int8/dot 位），并在特性解析/图 plan 期选择实现或拒绝；
不要只在节点体里运行期 `if` 兜底。

### 2.3 训练侧注意（与可微训练计划衔接）

- `CoopMat` 是 inference 原语；Slang 标准库的 `coopMatMulAdd` 没有 `[Differentiable]` 标注，
  不要把「用 `bwd_diff` 自动微 coop matrix 训练」当默认前提。
- Slang 自带实验模块 `slang.neural`（`WaveMatrix`、`TiledMMAVulkan`、`WaveTangledVector`、
  `TiledMMAHelper` 等）在 Vulkan 上已有 coop matrix 前向/反向（`mmTiled` forward/backward、
  bias reduce、outer product accumulate），但模块头明确 `[ExperimentalModule]`/
  「DO NOT USE IN PRODUCTION」，接口随时会变；适合做小网络原型/参考，不建议作为生产训练
  或推理契约。
- 与 `docs/上采样可微训练_plan.md` §3.4 一致：完整链反向本来就允许手写 adjoint；DNN 权重
  训练可以先在外部 FP32 框架/离线做，再把导出的权重/scale 给 Slang 推理；若以后要在图内训
  权重，优先手写/框架式 GEMM 反向（FP32/FP16），不要绑定实验模块。量化感知训练用 FP32
  master + STE/LSQ 在训练框架里做，推理内核保持简单。

---

## 3. 接进 FSR / 渲染图的结构建议

### 3.1 契约层：优先新增实现，不动默认 8 pass

- `docs/FSR纳入自身_规范.md §2` 已把 `upscale` 做成可替换角色（`ownedPasses` 多 pass / `opaqueNode`）。
  建议未来 DNN 走**新目录实现**（如 `upscale.fsr_dnn`，`ownedPasses`），由多枚 compute pass
  组成（卷积/GEMM、激活融合、重投影/历史等），能力位复用现有接口族
  （`ownsTemporalHistory=true`、`needsVelocity`/`needsDepth`/`needsJitter`/`needsExposure`、
  `changesResolution=true`），消费者仍只读 `upscale_out`，tonemap 不改。
- 不应把 DNN 直接塞进现役 `upscale.fsr_own` 的 8 个逐位对拍 pass 里：原因不是不能做，而是
  (1) 现在 8 pass 有 A1 逐位 oracle/截图锚，coop matrix 的浮点累加顺序是 implementation-defined，
  输出不会逐位相同；(2) 默认交付要保持原样直到 A/B + 用户验收。新实现可以并存、在 QA/训练/
  候选档里选，验收通过后再讨论默认翻不翻。
- DNN 中间量（特征图）可以走图属附件或图属 buffer；权重是**resident 只读 buffer**
  （图资源已有 `RgAttachmentKind::buffer` + `resident=true` 形态，如 DI 灯 buffer），启动期
  加载/更新一次，不每帧分配。若未来有 GPU 侧权重更新/梯度 buffer，再走图外同步声明
  （`RgExternalBufferBarrier`）或并入训练模式图；交付默认不挂训练节点。
- 节点体仍遵守图边界：图属附件/ buffer 的布局与屏障只由图计划发；黑盒/自绘 compute
  走现有 descriptor heap + `makeMappedCompute` 名字映射；权重/激活可以用普通的
  `ByteAddressBuffer`/`StructuredBuffer` binding（Slang 的 `CoopMat.Load` 支持这些），
  不引入 classic descriptor set 绕过。

### 3.2 数据布局 / tiling / 性能要点

- 网络内部建议 **NHWC / channel-last**：通道连续便于按输出通道做 per-channel scale、向量化
  读写；输入侧从现有 RGBA16F 图像/附件转换到 tensor buffer（或直接在首层读取），输出侧再回
  到图属图像/`upscale_out`。首/尾层可保留 FP16 图像读写，内部用 buffer 承载 int8/fp16。
- GEMM 映射：每 subgroup 负责一个 `M×N` 输出 tile（M/N/K 按设备 shape），K 方向在
  groupshared 中双缓冲 A/B tile；卷积用 implicit GEMM（kernel tap×C_in 展开为 K）。卷积的
  3×3 等可用 9 次矩阵乘累加，逐元素 bias/激活放 epilogue；不要把每层拆成大量小 dispatch。
- **布局影响很大**：公开 RADV WMMA 分析指出，A 行主序 + B 列主序可用 16B/lane 加载，
  其他组合会退化成逐字节加载/重排；NVIDIA/Intel 也各有最佳布局。建议权重 sidecar **按
  (dtype, shape 变体, layout) 预打包**，或在加载期一次性重排；不要假设一份布局三家都最优。
- 共享内存：三设备 compute max shared memory 48–64KB；16x16 tile 双缓冲通常够，别规划
  超大 tile。groupshared 在 Load 前必须有 `GroupMemoryBarrierWithGroupSync`/wave 屏障；
  `Workgroup`/`Subgroup` 作用域按选型固定，subgroup size 用设备查询结果（NVIDIA 32、
  Intel 16–32、AMD 32/64，必要时用 `VK_EXT_subgroup_size_control`/`requiredSubgroupSize`）。
- 把 `CoopMat` 形状/布局/类型做成编译期特化变体，并在设备能力探测里按
  `(M,N,K,A,B,C,Result)` 精确匹配；匹配不到就选 DP4A 内核或退回现有 8 pass 实现。

### 3.3 权重 sidecar（与训练计划的参数分层一致）

按 `docs/上采样可微训练_plan.md` §3.3：Lua `fsr.tunables` 只放标量超参，CNN 权重/大张量走
二进制 sidecar + GPU buffer。建议 sidecar 至少自描述：schema 版本、模型/训练运行 ID、
dtype（fp16 / int8 / fp8e4m3）、layout 与 shape 变体、tensor 清单（名字/维度/偏移/字节数）、
量化元数据（权重 per-channel scale、激活 scale 策略/校准数据版本）、整体 sha256。同一网络
按 dtype/shape 各自导出**独立训练**的权重（INT8 与 FP16 或 FP8 的权重不能假设可互换；
FSR4 公开资料也显示不同精度/档位各自训练）；加载时校验哈希/版本，缺变体明确失败而不是
静默转精度。

---

## 4. 量化策略（AMD RDNA3.5 无 FP8）

### 4.1 精度路径梯子

| 路径 | 输入/权重 | 累加 | 支持设备（本仓目标） | 用途 |
|---|---|---|---|---|
| FP32 | FP32 / FP32 | FP32（标量/向量 FMA，不走矩阵单元） | 全部 | 训练、参考、现有 8 pass 基线 |
| **FP16 基线** | FP16 / FP16 | FP32（coop matrix） | NVIDIA 5090、Intel B50、AMD RDNA3.5（RADV） | **第一步打通**；精度对照；无 FP8 设备的主力备选 |
| **INT8 主线** | S8 / S8（+ scale） | S32（coop matrix 或 DP4A） | 同上；DP4A 还可覆盖更老设备 | **生产目标**；RDNA3.5 上已有 AMD FSR4 Full INT8 先例 |
| FP8 快路径（可选） | E4M3/E5M2 | FP32/FP16（coop matrix） | NVIDIA 5090（RDNA4 硬件有 FP8，Vulkan 暴露需实机核；Intel/RDNA3.5 无） | 带宽/算力富余的 NVIDIA/RDNA4 加速档，单独训练/验证 |
| 权重-only INT8→FP16 反量化 | 权重存 S8，加载时转 FP16；激活 FP16 | FP32（FP16 coop matrix） | 全部 | 省显存/带宽但保留 FP16 激活精度；算力仍按 FP16，作为中间方案 |
| BF16 | BF16 | FP32 | NVIDIA/Intel；AMD RDNA3.5 的 Vulkan 暴露待核实 | 不列为基线（AMD 驱动暴露不确定） |

**为什么首选 INT8 而不是 FP8 作为跨厂商量化目标**：RDNA3.5 WMMA 有 IU8 单元没有 FP8；
Intel B50 的 coop matrix 也只有 INT8/FP16/BF16；INT8 是唯一三家 `vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR`
都列出的量化类型（本机 NVIDIA/Intel 实测 + AMD 公开 Mesa 实测），且 AMD 官方 FSR4 在
RDNA3/RDNA3.5/RDNA2 上正是用 INT8 模型。

### 4.2 INT8 量化配方（建议）

- **权重**：对称、**per-output-channel**（卷积按输出通道）量化：
  `s_w[o] = max_abs(W[o]) / 127`（或按分位数裁 outlier 后再取 max），
  `q = clamp(round_nearest_even(W / s_w), -127, 127)`；采用 [-127,127] 对称可避免 zero-point
  修正，直接匹配 S8×S8→S32 coop matrix / DP4A。若某层 outlier 严重，先做 per-channel
  敏感度分析/裁剪，不把 -128 与不对称符号混用（否则要额外校正项）。
- **激活**：
  - 不要用全图单一 per-tensor 静态 scale 直接压线性 HDR 特征：HDR 亮部/暗部动态范围大，
    per-tensor scale 会被极亮像素支配，暗部被量化成零/噪声。
  - 优先 **逐通道静态 scale**（用 GT 训练/校准集统计，按通道记录；与 NHWC 布局和 epilogue
    反向缩放天然对齐）或 **逐 tile/逐行动态 scale**（在线算 amax，写小 scale buffer，再
    在 GEMM 后反量化）。对运动/时域历史分支，scale 用与特征同分布的训练帧统计，不在线
    漂移。
  - **首层与 HDR 输入转换、最后一层输出、残差/跳跃连接保留 FP16/FP32**；只量化中间卷积层，
    必要时用混合精度（每层敏感度决定）。
- **累加与 epilogue**：S8×S8→S32 整数累加无舍入误差（只需保证不溢出：127²×K，K=1024 时
  约 16M << 2³¹；常规 K 安全）；bias、scale、激活函数在 FP32/FP16 epilogue 里做：
  `out = (acc * (s_w[o] * s_a)) + bias`，再按下一层需要量化。不要把 `s_w*s_a` 提前舍入到
  FP16 导致小通道精度丢失。
- **舍入与单源**：训练假量化与推理真量化必须用同一舍入/饱和规则（round-to-nearest-even、
  先 clamp 后转整型）；把量化公式写进单一参考实现，并用 CPU/GPU 对拍（int8 GEMM 可用
  int32 精确对拍，避免用浮点容差掩盖舍入差异）。
- **校准/训练**：
  - PTQ 起步：用 `docs/上采样可微训练_plan.md` 的 GT 数据集（按场景/序列划分，留出集
    隔离）统计权重/激活范围；每层做敏感度分析（int8 后 loss/画质退化），决定哪些层回退
    FP16。
  - QAT：FP32 master 权重 + 权重/激活 fake-quant（STE 直通），必要时 learnable scale
    （LSQ 类）；loss 继续遵守债-103 红线（必须含时域项，不能只单帧 loss）；用现有 GT/
    留出集 + `just regress`/`smoke` 验收。与训练计划 §3.4 的 stop-grad/STE 口径一致：
    量化/round 是不可导点，反向按 STE，前向/推理用同一舍入函数。
  - 多精度模型分开训练/导出（FP16、INT8、可选 FP8）；不要把 FP32 权重直接 PTQ 到 FP8
    后当 INT8 模型，也不要只凭单帧 PSNR 选精度（用现有指标口径 + 时域项 + 留出场景）。

### 4.3 FP8 可选快路径（有则用，没有不依赖）

- 格式来自 `FP8 Formats for Deep Learning`（arXiv 2209.05433）：E4M3（4 位指数/3 位尾数，
  最大 ±448，表示范围窄、精度较好）适合权重/激活；E5M2（5 位指数/2 位尾数，最大 ±57344，
  动态范围大、精度差）更常用于梯度或需大范围处。SPIR-V `SPV_EXT_float8` 的这两种编码
  与 OCP 兼容；RDNA4 硬件 FP8/BF8 也是 OCP 口径。
- 量化：per-tensor 或 per-block（如按 32/128 通道分组）scale 到 ±448；E4M3 适合前向，
  累加用 FP32（NVIDIA 的 coop matrix 属性有 E4M3/E5M2→FP32 与 →FP16 两种；优先 FP32）；
  对 outlier 做 block scaling / 保留边界层 FP16。训练 FP8 需要单独的 fake-quant/缩放
  策略与校准，不是本期目标。
- 设备条件：必须同时有 `VK_EXT_shader_float8`、`shaderFloat8`、
  `shaderFloat8CooperativeMatrix`、以及支持对应 `(16,16,32,E4M3,E4M3,FLOAT32/FLOAT16)` 的
  coop matrix 属性；本机只有 NVIDIA 5090 满足。RDNA4 需后续实机验证 Vulkan 驱动是否暴露
  `VK_EXT_shader_float8`（硬件能力 ≠ 驱动扩展已暴露）。Slang 用 `FloatE4M3`/`FloatE5M2`
  和 `-capability spvFloat8EXT`；避免 GLSL emitter。

### 4.4 DP4A 降级路径

- 用 Slang 的 4×int8 向量 `dot`（探针确认生成 `OpSDot` + `SPV_KHR_integer_dot_product`），
  或 packed 4×8-bit 形式；设备需 `shaderIntegerDotProduct`（Vulkan 1.3 核心位）且
  `integerDotProduct4x8BitPackedSignedAccelerated`（三设备均 true）；底层是 NVIDIA DP4A /
  Intel DP4A / AMD V_DOT4。它不做矩阵输出排布优化，吞吐低于 coop matrix，但可覆盖
  RDNA2/旧卡/无 coop matrix 设备，并可作为 coop matrix 内核的正确性参考（int32 精确）。
- AMD 的 `VK_VALVE_shader_mixed_float_dot_product`（本机 RDNA2 广告）提供 fp16 点积类指令，
  可在无 coop matrix 的旧卡上研究，但不属于 RDNA3.5 基线；不优先。

### 4.5 数值与确定性验收口径

- 当前自家 8 pass 默认有 A1 逐位对拍/截图锚；**coop matrix 的浮点乘法累加顺序由实现定义**
  （Vulkan 规范明确 implementation-dependent），所以 DNN 新实现与当前 fp32 8 pass 之间只能
  走 **B 容差档 + 显式预算**（maxAbs/maxUlp/diffPixelRatio 等按 `docs/FSR纳入自身_规范.md §5.1`
  登记），不能宣称 A1。INT8 coop matrix 在无饱和/无溢出时是整数精确的，若设备均支持
  saturating=false 的 S8×S8→S32，可用 CPU int32 参考做**逐元素精确**正锚（更有牙）。
- 确定性：同一设备/驱动/输入下矩阵内核应可重复；跨设备/跨驱动因 shape/布局/归约顺序不同
  只能按各自预算比对；不要把跨厂商逐位一致当判据。训练反向若用 coop matrix 也需确定性
  归约（训练计划阶段 3 已有块部分和/二段归约口径）。
- 先在合成夹具上做最小 GEMM 探针（每设备、每类型、每 shape）并与 CPU 参考对拍，再进
  上采样网络；反锚至少包括：错 shape/类型必拒绝、未初始化/越界必被 VVL 或探针抓、量化
  退化（如 per-tensor 压 HDR 暗部、冻结 scale）在留出数据上读数变差。

---

## 5. 推荐验证顺序（不写代码，供后续排期）

1. **硬件补齐**：在 RDNA3.5（Strix Halo/Strix Point）或 RDNA3 机器上实跑
   `vulkaninfo --show-all` + `vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR`，确认
   FP16/INT8 shape、subgroup size、是否有 BF16/FP8 扩展；当前主机只有 NVIDIA/Intel 可验证
   coop matrix。
2. **最小矩阵探针**（先于网络结构）：三设备（+RDNA3.5）各跑 FP16→FP32 与 INT8→INT32
   GEMM，对比 CPU 参考、测 layout（A/B 行列主序）与 tile/共享内存配置的吞吐；同时验证
   Slang 生成的 SPIR-V 在 VVL 下零报错。
3. **设备能力接入设计**：按 `kdx-decide` 确认新增 feature 探测/能力位与图能力门（会触及
   设备创建/feature 链/无设备形态）；注意 `vulkanMemoryModel`、`shaderInt8`、
   `storageBuffer8BitAccess`、`shaderIntegerDotProduct` 目前都未启用。
4. **网络/精度路线拍板**：先 FP16 打通端到端 DNN 上采样（新 `upscale` 实现），再决定
   INT8 全量化 QAT；FP8 只作为 NVIDIA/RDNA4 独立实验档。量化前先确定层结构/特征图尺寸/
   HDR 边界层，再谈 per-channel/逐 tile scale。
5. 任何接进默认 `aa.fsr` 的候选都单独 A/B + 预算 + 用户验收；DNN/权重/训练数据不入默认
   交付路径，沿用 `docs/上采样可微训练_plan.md` §3.7。

---

## 6. 参考文件索引

- 本调研配套规范/论文：`docs/参考资料/dnn加速与量化/README.md`
- 设备实测：`docs/参考资料/dnn加速与量化/设备实测_2026-12-31.md`
- 官方 AMD FSR 模型精度分档（网页引用，2026-10-28）：
  `https://gpuopen.com/learn/amd-fsr-sdk-2-4-rx-6000-ryzen-apus`
  （RDNA4 Full FP8；RDNA3/RDNA3.5 Strix Halo Full INT8；Strix Point 小 INT8；RDNA2 Full INT8）
- RDNA3.5 WMMA 指令表（AMD RDNA3.5 ISA Reference Guide，2024-09-11）与 ROCm 博客
  `FP16 GEMM Optimization on AMD RDNA 3 and RDNA 4 Architectures`（gfx1100/gfx1151/gfx1201）。
- RADV cooperative matrix 支持（Mesa 23.3+ 对 GFX11+，Phoronix 2023-10-24；Mesa 26.2 RDNA3
  实测列表为公开社区资料，RDNA3.5 以实机为准）。

---

## 7. 增补（用户口径）：不做全套 DNN，只把 FSR 里明显人工设计的特征换成小 DNN

> 2026-12-31 用户澄清：不要从头造一个完整 CNN/Transformer 上采样器；从现役 FSR 8 pass
> 出发，把**明显人工设计的特征/启发式**换成小 DNN，CNN/Transformer 都可。以下按现役
> `kdx/shaders/upscale_*.comp.slang` 实际代码位置给候选、优先级与边界。

### 7.1 哪些地方是真正「人工设计特征」，哪些不是

| 现役位置 | 人工设计内容（代码事实） | 是否值得换 DNN | 判断 |
|---|---|---|---|
| pass 1 `prepare_inputs` | 9 邻域深度极值、MV dilation、重投影深度原子 min、阈值筛小 MV、luma 提取 | **不优先** | 几何/管线预处理，便宜且定义明确；换网络只增开销/风险 |
| pass 2 `luma_pyramid` / pass 3 `shading_change_pyramid` | SPD luma 金字塔 + 5 邻域最小比例差 + 符号和 + mip 逐级聚合 | **可换聚合头，不换金字塔** | 金字塔是廉价多尺度特征提取；把金字塔输出当特征，换后面的聚合公式更稳 |
| pass 4 `shading_change` | 半分辨率上对 mip 0..2 取 `abs(s.x*s.y)` 并加权最大 | **候选（低风险）** | 典型手工阈值/加权；可用小 CNN 从多尺度 luma 特征学「明暗变化置信度」 |
| pass 5 `prepare_reactivity` | `Ksep` 深度差遮挡判定、运动散度置信度比、9 邻域 luma 相似度薄特征置信度（阈值 `0.9`）、`round(acc*100)>1` 硬门、3×3 max 膨胀 | **最高优先级** | 几乎全是手工谓词/阈值/硬门；输出只是 4 通道 mask/accumulation，换小网络收益/风险比最高 |
| pass 6 `luma_instability` | 当前 luma 对 4 帧历史做相似度、`sign` 同号判据、最老帧非零门，输出 0/1 不稳定因子 | **最高优先级** | 最像手工写死的「时序稳定性判据」；输出 1 个标量，网络极小，直接决定闪烁/鬼影 |
| pass 7 `accumulate_sharpen` | base accumulation weight、lock 状态机、rectification box 方差、Lanczos2 空间重采样 + deringing、history 混合 | **换标量权重，保留空间核/颜色数学** | 混合权重（历史 vs 当前）是手工调参最密处，可用小网络预测 per-pixel history weight；Lanczos2/deringing 是解析滤波器，先保留 |
| pass 8 `rcas` | RCAS 解析锐化 | **不换** | 便宜、稳定、独立；学锐化等于开始做全图上采样，超出本期 scope |
| 全局自动曝光 / SPD 归约 | 固定公式/归约 | **不换** | 全局统计，无需 DNN |

结论：**优先改「时序置信度/mask 子系统」（pass 4/5/6 及 pass 7 的混合权重），不要改空间
重采样核、RCAS 与几何预处理。** 这样 DNN 只是给现有解析上采样器加几个低分辨率/逐像素的
小模块，不是重做一个 CNN 上采样器。

### 7.2 推荐的网络形态：小 CNN / 逐像素 MLP，Transformer 放最后

- 这些输出都是**低维标量/掩膜**（disocclusion、shading_change、thin_feature/reactive、
  accumulation/history weight、lock/instability），分辨率在 render 或 half-res；输入已经
  显式给出 MV、depth、上一帧深度、4 帧 luma history、当前/上帧 luma、解析反应性/明暗
  变化图。问题结构是**局部邻域 + 显式时序特征**，不是长程语义：
  - **推荐**：2–3 层逐像素 MLP 或 3×3 depthwise-separable/1×1 conv（8–16 通道），输入是
    特征栈 + 3×3/5×5 邻域特征；参数量约几千到几万；可把逐像素特征矩阵直接看成
    `M=pixels, K=特征维, N=输出通道` 的 GEMM，正好用 cooperative matrix。
  - **Transformer**：不是首选。全分辨率 self-attention 的带宽/延迟/量化都重，而误差源
    （边缘、遮挡、薄特征、闪烁）局部且有显式 MV/depth；若以后确实需要更大感受野，优先
    「局部窗口 token mix / 通道方向注意力 / 低分辨率全局 token」，不要上全图 attention。
    除非留出集证明 CNN 感受野不够，再试小 Transformer。
- **首选结构 = 残差头覆盖解析启发式**：
  - 把现有解析输出（disocclusion、shading_change、thin_feature、accumulation、history weight）
    当**输入特征**，小网络只预测修正量（乘法/加法 residual），最后层零初始化；
  - 初始时行为 = 现役 8 pass（残差 0），可逐模块 A/B、可随时关掉回退；网络学「解析公
    式在哪偏了」比从零学更容易、训练更稳、风险更小。
  - 第二期再考虑让网络直接输出整个 mask 替换公式；不要一上来就全替换。
- 分辨率/预算：pass 4/5/6 的 mask 保持原分辨率（render/half-res）即可；优先 1×1/逐像素
  MLP（每像素几百 MAC）或 half-res 上 3×3 depthwise（避免全分辨率 3×3 高通道 conv 在
  RDNA3.5 核显上超预算）。一个模块 <10k 参数、<1 MB 权重；训练/部署都很轻，也自然
  落到 `docs/上采样可微训练_plan.md` §3.3 的二进制 sidecar + resident buffer 分层。

### 7.3 分阶段落地顺序（每步都可独立验收）

1. **阶段 A：时序稳定性头（pass 6 `luma_instability` + pass 5 的 accumulation/disocclusion/
   thin-feature 输出）**
   - 输入：当前/历史 luma、曝光、MV、dilated depth/prev depth、现役解析 mask、局部邻域；
   - 输出：per-pixel 的 stability/instability、disocclusion、reactive/thin、accumulation 修正；
   - 训练信号：直接走最终 GT 图像 loss + **时域项**（不能用单帧 loss——mask 直接控历史混合，
     单帧 loss 的平凡解就是锁死历史 ghosting，债-103 红线在这里尤其致命）；通过
     `docs/上采样可微训练_plan.md` 的可微反向/TBPTT 训练；若先固定其他 8 pass 参数、只训头，
     更容易定位收益；
   - 现役硬门（`round(acc*100)>1`、阈值、`sign` 判据）在训练时可用连续 sigmoid/soft 版本，
     推理时再按验收决定是否保留硬门/STE；残差头零初始化保证起点等于基线。
2. **阶段 B：`shading_change` 聚合头（pass 3/4）**
   - 保留 SPD luma 金字塔作为多尺度输入，只把「5 邻域最小比例差 + 符号和 + mip 加权最大」
     的聚合换成小 CNN/MLP 输出 shading-change 置信度；half-res，计算很轻；
   - 可与阶段 A 共用或独立网络；同样残差/零初始化。
3. **阶段 C：`accumulate_sharpen` 的历史混合权重/锁状态残差（pass 7）**
   - 只学 per-pixel history weight / lock confidence / rectification 置信度；保留 Lanczos2
     空间采样、YCoCg/tonemap、deringing 解析数学；
   - 这是质量上限最高的一刀（直接决定 ghosting vs 稳定），但需要阶段 A 的时序训练设施，
     放第三。
4. **明确不做**：prepare_inputs 几何/MV dilation、SPD 归约、RCAS、自动曝光；也不做全图
   细节生成/完整 CNN 上采样（那是 FSR4/DLSS 级新实现，另立题）。

### 7.4 与现役契约/可微/量化的衔接

- **放在哪**：优先做新的 `upscale` 目录实现（如 `upscale.fsr_dnn`，仍 `ownedPasses`），
  或先在 dev-only 变体里替换对应 pass 的输出附件；默认 `upscale.fsr_own`/`aa.fsr` 的 8 pass
  与现有逐位锚不改。输出接口保持不变（仍写原来的 4 通道 reactive mask / shading change /
  luma instability / history weight），所以 pass 7/8 消费者无需认识 DNN。
- **图/资源**：mask 仍是图属附件；权重是 resident 只读 buffer + 二进制 sidecar（带
  dtype/layout/shape/哈希）；用现有 descriptor heap + `makeMappedCompute`；屏障由图发；
  小网络可以走 cooperative matrix 的 1×1/逐像素 GEMM（`K=特征通道`），shape 按设备枚举
  选变体；没有 cooperative matrix 时可用 FP16/FP32 小 MLP 或 DP4A 回退，不阻塞主路径。
- **量化**：这类头参数量极小、激活是低维归一化特征（log/线性化 luma、归一化 MV、线性化
  深度），**FP16 就足够**；若以后要省带宽/算力再做 INT8 per-channel/逐 tile scale（参考
  §4），不需要 FP8。输入特征不要直接喂未归一化线性 HDR；先做曝光归一化/log luma 等
  固定预处理。
- **验收**：初始残差 0 时行为/锚逐位不变；训练后在留出静态/动态序列 + 现有
  `just regress`/`smoke` 上 A/B，必须同时看时域指标（闪烁/ghosting/遮挡区）；
  反锚包含「冻结历史/损掩膜必被时域项与留出集检出」。DNN 头若过拟合或锁历史，按
  `docs/上采样可微训练_plan.md` 的留出集/伪影判据退回解析基线。

### 7.5 为什么论文/业界多数走「全神经网络」，但小 DNN 替换仍有位置

读参考资料里的四篇（`dlss2_gtc2020_liu.pdf`、`xess_gamedev2023_slides.pdf`、
`temporal_losses_stop_accumulation_2026.pdf`、`causal_diffusion_extreme_sr_games_2026.pdf`）：

- **DLSS / XeSS / FSR4 走全网络**：DLSS2 讲座明确「神经网络比手工启发式强得多」，直接
  用网络替换 neighborhood clamp/history rectification/TAA 整套；XeSS 是全模型 + XMX/DP4a
  两套 kernel，甚至为 DP4a 单独训小模型；FSR4 是整网络 INT8/FP8 模型。**全网络的收益
  来自联合学习整条重建链**（特征提取 + 历史权重 + 空间重建 + 锐化一起优化），而不是
  单点替换；单点的小 mask 头存在「质量上限受其余解析部分限制」的问题。
- **CIDER（Causal Diffusion）不是反例，是另一个极端**：它做的是 **120p→960p 8× 极端
  超分**，输入只有输出 1/64 像素，信息论上从「重建已有信息」转成「生成缺失高频细节」，
  必须用因果扩散 Transformer + G-buffer 条件 + 潜空间 KV cache；代价是 RTX Pro 6000
  Blackwell 上约 0.075 s/帧（~13 FPS），不是 RDNA3.5/实时 60 FPS 的路线。它证明的是
  **全生成模型在极端倍率下的必要性**，不是「小 DNN 替换启发式没意义」。
- **Frozen History（Frozen History: When Temporal Losses Stop Accumulation）其实最接近
  这个方向**：它不把整个上采样藏进黑盒，而是显式保留归一化累积器，让网络预测
  `reliability`/`retention`（Eq.1–2：`S_t = ρ_t v_t R_t[S_{t-1}] + w_t ĉ_t`，
  `α_t = w_t / N_t`）——本质就是**学习时序混合权重**，比我们的 mask 头更大但结构
  同族；它还给出两条直接教训：(1) 精确的 un-jittered MV/双 lattice 配准是前提；
  (2) 时域 loss 权重过大会让网络学会「冻结历史」——对小 DNN mask 头同样成立，必须
  用留出集 + 时域指标 + 反锚防住。
- **为什么工业界不单独卖「小 DNN 替换启发式」**：收益是增量而非代际（宣传和画质上限
  不如全神经模型）；小头在全分辨率上算术强度低、访存/pass 开销占比高，常不如把预算
  并入大网络；训练需要整链可微 + TBPTT 和覆盖全内容的 GT（正是 `上采样可微训练_plan`
  在补的地基）；且手工启发式有可预测性/OOD 安全/零幻觉优势，小 DNN 的失败模式需要
  完整数据与回退护栏。学术上「局部替换」也不容易成为独立论文卖点，更多出现在
  learned TAA / 去噪器 / 运动修正 / reliability 头里。
- **所以本方向的定位**：不是「击败 DLSS/FSR4」，而是**低风险、低算力、可回退地先验证
  「哪些手工特征真的该学」**：残差 0 初始化保留现役 8 pass，指标不行就关掉；它也是未来
  做更大 learned accumulator 的中间台阶（Frozen History 的 reliability/retention 头就是
  放大版）。如果目标变成「大幅超过解析 FSR3」，那终究要走到整链神经重建（届时仍是
  另一条独立路线，不属于本期小 DNN 替换）。

---

## 8. 旁路调研：RDNA3.5 的 XDNA2 NPU 能不能拿来跑这些 DNN

> 2026-12-31 用户提问（半玩笑）：Strix Point / Strix Halo 的 XDNA2 NPU、Linux 支持、
> UMA，是不是「破烂有用了」。结论：**做 LLM/后台 CNN 推理已经能用；做 FSR 每帧图内
> 小 DNN 头基本是负收益；做完整神经上采样也远不够格。**

### 8.1 硬件事实

- XDNA2（Ryzen AI 300 / 400、Strix Point/Strix Halo 等）是 **4×8 = 32 个 AIE2P tile** 的
  空间数据流阵列，不是固定 matmul 单元；支持 INT8 / INT16 / BF16（及 8 元素共享指数的
  **BFP16**），**没有 FP8**；标称峰值 50 TOPS（INT8），公开 GEMM 实测约 **38.05 TOPS
  int8-int8、14.71 TOPS bf16-bf16**（arXiv 2512.13282，2025-12）。
- 对比：RDNA3.5 iGPU 自己的 WMMA 支持 FP16/INT8 16x16x16（RDNA3.5 无 FP8），而且
  颜色/深度/MV 和中间 mask 本来就住在 Vulkan 图资源里；NPU 要另做一套编译、加载、
  内存映射和同步。

### 8.2 Linux 支持现状（2026 年底）

- 内核侧确实进步了：`drivers/accel/amdxdna`（`CONFIG_DRM_ACCEL_AMDXDNA`，依赖
  AMD_IOMMU / DRM_ACCEL）自 Linux **6.14** 进主线；FastFlowLM 等需要 **7.0+**；
  Linux 7.5（Q1 2027）把 amdxdna 标到 1.0。官方 Ryzen AI Linux 支持 Strix Point/Krackan
  等，可跑 ONNX INT8/BF16 CNN、BF16 BERT、LLM（XRT + amdxdna plugin + Vitis AI EP）。
- 但「内核支持不错」≠「游戏引擎可依赖」：
  - 用户态栈是 **XRT + xdna 插件 + Ryzen AI SDK / Vitis AI EP + 固件**，版本强耦合；
    2026 年底博客实测 in-tree 驱动接口 0.10 vs out-of-tree 0.19，差 9 个版本，必须整套
    对齐构建；NPU 固件版本也要匹配（如 1.1.2.64）。
  - 需要 memlock/rlimit 调整、IOMMU/PASID；发行版/内核版本组合踩坑多，不是插上就用。
  - 编程模型是 MLIR-AIE / IRON / Vitis AI / ONNX Runtime，不是 SPIR-V/Slang，**没有 Vulkan
    互操作**；要把一个小 CNN 头塞进去，得另跑 ONNX/Vitis AI 编译器、处理算子/动态 shape
    支持——为了几个 <10k 参数的小头完全不成比例。

### 8.3 UMA ≠ GPU/NPU 零拷贝直通

- UMA 只代表共享同一块物理 DRAM，不代表 GPU 与 NPU 共享虚拟地址/缓存一致。amdxdna 用
  DRM GEM shmem、DMA 导入导出、PASID/IOMMU；CPU↔NPU 非一致缓存模型，GPU↔NPU 要显式
  完成边界/可见性。
- 2026 年底社区实测仍显示互通链路在补洞：XRT 不能把外来 DMA-BUF 当 kernel 参数绑定、
  KFD 导入 amdxdna dma-buf 失败、NPU BO 导出 dma-buf 走 PRIME 失败、user-pointer BO 在
  页迁移/compaction 下会出现输出损坏（xdna-driver issue #1807，XRT 自分配 BO 才稳），
  只能靠 raw ioctl 或 host staging；GPU↔NPU 的 DMA-BUF 配方尚在演进（ROCm/hrx-system
  文档把 cache visibility / execution order 都列为独立边界）。对游戏每帧要读 Vulkan
  图像/写回 mask 的场景，拷贝/同步成本先吃光收益。

### 8.4 对 FSR 的具体判断

- **给 §7 的小 DNN 头（逐像素 MLP/1×1 conv，低分辨率、低通道）**：**不要上 NPU**。
  这些头是延迟/访存受限而非算力受限；每帧多一次 NPU dispatch + 输入输出搬运 + 同步，
  延迟大概率高于 iGPU 上用 WMMA/DP4A/标量直接算；还要牺牲整个渲染图同步和跨机器可移植性。
  NPU 的 50 TOPS 在这里毫无意义。
- **给完整神经上采样（FSR4/DLSS/CIDER 级）**：XDNA2 只有 INT8/BF16（无 FP8），且真实
  GEMM 吞吐 ~38 TOPS int8，远低于独显 tensor core；CIDER 在 RTX Pro 6000 Blackwell 上
  还要 ~0.075 s/帧。UMA 带宽与 iGPU 渲染抢同一份内存带宽；每帧当前帧低延迟、无 batch，
  NPU 不是这条路的答案。AMD 自己的 FSR4 在 RDNA3.5 也是走 **iGPU INT8**，不是 NPU。
- **NPU 真正可能合适的场景**：异步/低频/可批处理的推理（例如每 N 帧一次的风格/降噪
  辅助模型、编辑器离线分析、资产处理），且接受 XRT/Vitis AI 依赖与版本锁；它适合
  后台 LLM/CNN，不适合做渲染图里每个当前帧必需的低延迟小头。
- **结论**：XDNA2 Linux 现在确实「能用了」（LLM/CNN 推理），但它是另一套 accelerator
  runtime，不是 Vulkan 的一个新 compute 单元；对本仓 FSR 小 DNN 方案应明确列为
  **非目标/不推荐**，最多在做大模型/后台推理时另立可选后端实验。
