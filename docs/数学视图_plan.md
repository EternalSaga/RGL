# 数学视图与反向生成计划（先遣方案 · 开工中）

> **状态**：2027-01-01 更新——`docs/上采样可微训练_plan.md` 阶段 4 已收口（TBPTT 离线验证/
> 序列训练器/首次自动调参/候选回灌）；**阶段 1（Math View 声明层）已落地**（见阶段 1
> 「落地结果」，`just reflect` + `just checks --strict` + `just gates` 六步绿）；**阶段 2
> （敏感度 / 归因报告 dev-only）已落地**（见阶段 2「落地结果」：真 GPU 夹具
> `just sensitivity-check` 绿、结构性零清单 + 正反锚 + 两跑确定性齐）；**阶段 3 开工中**：
> **P0（Lua 角色底座）、P1（基图/ shadow 迁 Lua、显式选路、每次 `assembleGraph` 重求值、
> 特效语义组合重编译、图级 `backprop` 单开关）、P2（builder 强类型升级 + mathOps 扩面到
> rcas 7 函数）与 P3（rcas 单 pass MathRecipe 反向生成双轨试点）已落地**（见阶段 3
> 「落地结果」；`just gates` 六步全绿 + `just smoke --aa fsr` PASS）；**阶段 4 开工中**：
> **P4-A（pass5/6/7 recipe 声明 + mathOps 扩面 + 对账规则 + 双轨开关，零行为变化）已落地**
> （5 条 recipe / 27 mathOps / 双轨图哈希逐位一致，见阶段 4「P4-A 落地结果」；
> `just gates` 六步全绿 + `just smoke --aa fsr` PASS）；**P4-B0 设计已落纸**（PyTorch 式
> recipe 收敛 + 反射驱动的反向图与执行契约，见阶段 4「P4-B0 设计」）；**P4-B1 已落地**
> （PyTorch 式端口/op 声明 + 反射执行元数据 + kdxscene 纯值编译器 + checker 41 锚 + 双轨图
> 哈希逐位一致）；**P4-B2 已落地**（通用 `RecipeBackwardBody` 节点体 + 自动 binding 槽解析/
> 反射 push 写入 + Lua 收回/删旧手写路径，5 条 recipe 反向 pass 唯一生产路径，GPU 梯度夹具
> `bitwise=True`；见阶段 4「P4-B2 落地结果」）；**P4-C1 已落地**（op 级 `adjointEntry`
> 登记 + `historyDetach` 显式边策略 + loss/reduction 声明保留；零 shader/运行期变化，见阶段 4
> 「P4-C1 落地结果」）；**阶段 4 声明/编译器/运行期/检查器链路收口**；**阶段 5 P5-1/P5-2 已落地**
> （GTAO 2 条 + SSGI 7 条 nonDiff 纯数学 dual-source `mirrorModule`/`mirrorAnchor` 镜像锚入
> mathOps 声明/反射/checker；mathOps 36 条 / 镜像锚 9，见阶段 5「P5-1/P5-2 落地结果」）；
> **下一 = 阶段 5 后续消费者（PCSS/EVSSM 阈值、水/VFX 等）按收益逐 pass 迁 + 收口规范文档**。
> 主线是 C++ 声明层数据类型单一来源（`ImageViewSpec`/`BufferViewSpec`/`BoundaryOpSpec`/
> `MathOpSpec`/固定梯度 manifest）→ 生成/对账规范与反向后端，减少手抄表/字符串的维护漂移。
>
> 相关：`docs/上采样可微训练_plan.md`（训练图/反向/固定梯度代理/夹具）、
> `docs/FSR纳入自身_规范.md §3.4`（固定梯度表）、`docs/可微渲染器用途_先遣调研.md`
> （为什么做：全链路可微作为归因/性价比/死路审计工具）、`docs/架构.md`（渲染图=计算图）。

## 0. 可行性结论（评估后）

**方向可行、收益真实，建议按本计划开刀**；它顺着本仓已有的四条承重线走：参数注册表单一来源
（`kdx/base/upscale_param_registry*.cppm`）、Slang 结构/绑定/推送反射生成物（`just reflect` +
`reflection_tool`）、Lua 图计划（`kdx/data/plans/upscale_own_plan.lua` /
`upscale_train_plan.lua`）、固定梯度表 + 真 GPU 有限差分夹具。但要先钉死 6 处原方案的缺口：

1. **Math View 不是第二个图 owner**：它是数学/边界声明的单一来源与生成源；前向/反向节点仍经
   `render_graph` 编译和执行，barrier/layout/usage 所有权不动。**2027-01-01 已拍板债-240 =
   图源统一到 Lua plan**：内置基图（`plan base`）、游戏专属风格化图（`plan stylized`）、
   特性/前向/训练 plan（`plan render`）都经同一个 `GraphPlan` builder + `applyFeaturePlan`
   通路落图；recipe 生成的节点也只通过这条既有 Lua plan 通路材料化，不新造第三套图装配。
   **运行期特效语义组合/图重编译是硬约束**：base/stylized/feature plan 每次 `assembleGraph`
   安全点按当前状态重新求值，经既有 `RgGraphEditorService` trial/commit →
   `DynamicRenderGraph::recompile` → Renderer 帧边界安全点生效；不能因为图源迁 Lua 就退化成
   启动期一次性静态图。这里的“热更新”口径 = **特效语义层级的图组合/排布**（开关特效、按目录
   after/before 调次序、插入/改道/替换节点），不是运行时监视并热替换 Lua plan 源文件。
   per-pass 一个 dispatch 的红线不变（op 只是 pass 内 IR，不拆 N 个 dispatch）。
2. **Slang 自由函数反射是待证 spike，不是既有能力**：现成 `tools/reflection_tool.cpp` /
   `tools/slang_reflect.cppm` 只证过 struct 布局、push constant 与全局资源 binding；自由函数
   签名/参数名能否从 Slang C API 取到要阶段 1 实测。退路（C++ 声明表 + sourceAnchor 对账 +
   梯度编译门）已够用，但必须把「为什么退」写进规范，且 `tools/upscale_grad_check.py` /
   `tools/fsr_own_grad/upscale_grad_entry.comp.slang` 的可编译 + 对拍要继续当第二道门。
3. **结构性零梯度不能只靠图 reachability**：reachability 只能证明「图里不可达」；当前已知的
   `reactivenessScale`（默认 1×1 清零反应性遮罩）与 K=1 的 `accumulationAddedPerFrame`
   （只写下一帧 accumulation 状态）是「可达但当前帧 ∂=0」，需要 recipe / 参数注册表显式给出
   语义声明（常量零输入、next-frame-only 等），报告给出原因分类，并用真 GPU 夹具交叉验证。
   不要用纯静态 reachability 猜零梯度，也不要把「结构性零」当「公式错」。
4. **双轨对拍口径要分层**：结构、附件/边、sizeFrom、两跑逐位确定性必须硬一致；浮点逐附件/
   梯度**允许预算内差异**（先定 abs/rel 容差，且对 raw GPU FD 的误差不超过既有夹具预算），
   不强求新生成 adjoint 与手写 adjoint 逐位相同——`bwd_diff` 表达式/相加顺序与手写不同会
   产生末位差，强求逐位会把阶段 3 卡死。若某段本就能逐位（同归约树/同操作数序）再单独钉。
5. **pass 6 adjoint 会在阶段 0 前就先落地**：按当前路线图 3B-2b-2d 会手写 pass 6 反向并做门开
   夹具；阶段 4 是**把包括 pass 6 在内的既有手写反向迁进 recipe**，不是首次补 pass 6。
6. **阶段 2 敏感度 MVP 先吃现有产物**：现有图内梯度附件（`training_dparams_readout`、
   `training_rcas_dinput`、`training_accum_dmask` 等）+ 结构零清单 + `/readback` KDXRAW01 +
   imgqa 新子命令已能出一版报告；「每个 op 的 dL/dValue」若没有 recipe 级中间探针只能先覆盖
   现有邻接点，等阶段 3/4 有 op 序列后补全。避免阶段 2 被「全套 op 级探针附件」撑爆。

工期（0.5–2 天/阶段）只是量级参考，不作为承诺；真正闸门是各阶段的退出条件与对拍读数。

---

## 0.5 核心设计定调（Vulkan 第一性 × 计算图形态，2027-01-01 拍板）

**总原则**：底层守 **Vulkan 第一性**（Image 归 Image，Buffer 归 Buffer，不造伪统一 Strided Tensor 存储层），上层落**计算图形态**（Op 边、不可微通道隔离、边界导数、伴随升精度与敏感度归因统一在声明层表达）。

### 1. Image / Buffer 物理分立（为什么不做大一统）

- **Image**：2D/3D 空间网格，硬件不透明 tiling（无线性 stride）、物理固定 HWC（`1/2/4` 通道）、有 format 编码（`unorm`/`snorm`/`srgb`/`fp16`/`fp32`）、mip、sampler、跨帧 `history` 与 Vulkan layout/barrier 链；且大量存在带宽导向的异质 Channel Packing（如 `gbuffer_position.xyz` = 位置、`.w` = `objectIndex`；`gbuffer_normal` = `rg16_snorm` 八面体 3D 法向；`upscale_dilated_reactive_masks` 四合一）。
- **Buffer**：只分两类——① 参数/梯度 struct（`upscale_param_buffer`、`training_dparams`、`training_loss_scalar`），单一真相源已是 `just reflect` 反射 struct，不应硬套通道排布；② 偶发 2D 展平中转/定点累加缓冲（`training_gt_buffer`、`training_prev_out_dgrad_accum`），只在 pass 边界经显式 `BoundaryOp` 与 Image 互转。
- **收益**：省掉 `Image|Buffer` 联合类型的分支和转换开销；与 `RenderGraph` 物理边界 1:1 对齐；Lua FFI 侧甚至能靠 `ImageId` / `BufferId` 分立在签名层直接拦住 Image/Buffer 混用。

### 2. C++ 声明层类型草案（`kdx/base/math_view.cppm`，纯值、零设备、无 Vulkan/Slang 依赖）

> 分层说明：`ExtentSpec` 与 `math_view` 类型层仍住 `kdxbase`，`kdxscene` 的 `render_graph` / `lua_graph_plan_builder` 向下消费它，不反向依赖 `kdxscene`。具体图附件声明目录（catalog）住 `kdx/scene/math_view_catalog.cppm`（消费 kdxscene 的附件名契约，避免在 `kdxbase` 复制名字或反向 import）；`math_view` 类型仍住 `kdxbase`。

```cpp
export module math_view;
import kdxstd;

namespace Knodax {

/** 逻辑空间尺寸（16B 平凡可复制；同时作为 lua_cpp FFI Aggregate 值类型）。 */
export enum class ExtentKind : uint8_t { render = 0, swapchain = 1, fixed = 2 };

export struct ExtentSpec {
	uint32_t width = 0;       ///< fixed 档有效；render/swapchain 档为 0
	uint32_t height = 0;
	float scale = 1.0f;       ///< render/swapchain 档缩放系数（如 0.5f）
	ExtentKind kind = ExtentKind::render;
	uint8_t padding[3]{};
};
static_assert(sizeof(ExtentSpec) == 16 && std::is_trivially_copyable_v<ExtentSpec>);

/** 物理标量编码（直接决定硬件量化/编解码 BoundaryOp，并单源推导 vk::Format）。 */
export enum class StorageEncoding : uint8_t {
	f32, f16, unorm8, snorm16, unorm16, srgb8, u32, d32f, d16unorm,
	s32,  ///< 有符号 int32（Buffer scalar/linearGrid 档，如 TrainingAccumCell；非图像格式）
};

/** 逻辑通道语义（区分连续可微向量/流形与强制不可微通道）。 */
export enum class ChannelSemantic : uint8_t {
	radianceRgb,   ///< 线性 HDR 辐射度（连续可微）
	albedo,        ///< [0,1] 反射率（sRGB 存时带编解码导数）
	position3d,    ///< 空间坐标（连续可微）
	normalOct2d,   ///< 2 通道八面体编码的 3D 单位法向（流形约束）
	velocity2d,    ///< 屏幕/UV 运动矢量（参与 warp 采样坐标导数）
	depth,         ///< 深度标量
	scalarUnit,    ///< [0,1] 遮罩/权重/粗糙度/金属度/luma（写回带 clamp STE）
	auxiliary,     ///< 帧信息/LUT/曝光/loss 读数等控制/常量辅助数据（强制 nonDiff）
	discreteId,    ///< objectIndex / bitmask / reservoir（强制 nonDiff）
	unused,        ///< 硬件对齐空槽（如 rgba16f 的 .a；强制 nonDiff）
};

/** 伴随（梯度）视图派生策略（解决 primal=fp16/unorm8 而 grad=fp32/定点缓冲的不对称）。 */
export enum class AdjointPolicy : uint8_t {
	nonDiff = 0,          ///< 不派生梯度视图（含不可微或已是梯度/读数终端）
	same,                 ///< 与 primal 同精度同形态（可用于 Image 或 Buffer）
	promoteF32,           ///< 升格为同逻辑域 f32 Image（如 upscale_out -> dloss）
	fixedPointBuffer,     ///< 确定性 scatter 累加缓冲（如 prev_out_dgrad_accum -> finalize）
};

/** HWC 物理容器内的一段连续通道切片（如 position 的 .xyz 与 .w 分槽声明）。 */
export struct ChannelSlice {
	uint8_t laneOffset = 0;  ///< 起始分量 0..3
	uint8_t laneCount = 0;   ///< 0 = 未用槽；1..4
	ChannelSemantic semantic = ChannelSemantic::unused;
	bool differentiable = false;  ///< 默认 false（避免默认构造出非法可微空槽）；仅连续可微语义可为 true，auxiliary / discreteId / unused 恒 false（单测校验）
};

/** Image 视图声明（只服务 Image；不复制运行期 VkImage / 描述符槽）。 */
export struct ImageViewSpec {
	std::string_view name;              ///< 与图附件名同源
	ExtentSpec extent{};                ///< 符号尺寸
	uint8_t mipLevels = 1;
	bool history = false;               ///< 跨帧历史（对接 TBPTT 边）
	StorageEncoding encoding = StorageEncoding::f16;
	uint8_t physicalChannels = 4;       ///< 1 / 2 / 4（HWC；与 encoding 单源推导格式）
	std::array<ChannelSlice, 4> slices{};
	AdjointPolicy adjoint = AdjointPolicy::promoteF32;
};

/** Buffer 视图声明（只服务 Buffer；不硬套 ChannelSlice）。 */
export enum class BufferViewKind : uint8_t {
	reflectStruct = 0,  ///< `just reflect` 反射结构体（如 UpscaleTrainableParams）
	scalar = 1,         ///< 单标量（如 training_loss_scalar）
	linearGrid = 2,     ///< 2D 展平中转/定点累加（仅经 BoundaryOp 与 Image 桥接）
};

/** 定点累加尺度来源（静态 double 装不下每帧动态尺度 S=2^30·B/n）。 */
export enum class FixedPointMode : uint8_t {
	none = 0,              ///< 非定点累加器
	staticScale = 1,       ///< 固定尺度：fixedPointScale>0 有限，anchor 空
	perFrameDynamic = 2,   ///< 每帧动态尺度：fixedPointScale==0，anchor 指向 shader 公式/源码锚
};

export struct BufferViewSpec {
	std::string_view name;
	BufferViewKind kind = BufferViewKind::reflectStruct;
	std::string_view reflectSchema;  ///< reflectStruct 必填；linearGrid 逐单元为 struct 时也填（如 TrainingPixel/TrainingAccumCell）；标量档可填 schema 名
	StorageEncoding elementEncoding = StorageEncoding::f32;  ///< scalar/linearGrid 档
	ExtentSpec gridExtent{};         ///< linearGrid 档逻辑尺寸
	FixedPointMode fixedPoint = FixedPointMode::none;  ///< 定点尺度来源
	double fixedPointScale = 0.0;    ///< staticScale 档 >0 且有限；其余档恒 0
	std::string_view fixedPointAnchor;  ///< perFrameDynamic 档必填（shader 公式/源码锚）
	bool resident = false;
	AdjointPolicy adjoint = AdjointPolicy::same;
};

/** 计算图边引用：在 Op 级别统一连 Image / Buffer / Param，不合并底层存储结构。 */
export enum class MathResourceKind : uint8_t { image, buffer, param };
export struct MathEdgeRef {
	MathResourceKind kind = MathResourceKind::image;
	std::string_view viewName;       ///< 指向 ImageViewSpec / BufferViewSpec / UpscaleParamSpec
	uint8_t sliceMask = 0x0fu;       ///< image 档消费的子通道掩码（默认全切片）
};

/** 非可导点 / 硬件边界 / Buffer↔Image 桥接声明（唯一允许放 STE/stop-grad 的位置）。 */
export enum class BoundaryOpKind : uint8_t {
	imageSampleBilinear, imageStoreQuant, bufferToImageUnpack,
	fixedPointScatterAccum, historyDetach, steClamp, roundFloor, bitCast,
};
export struct BoundaryOpSpec {
	std::string_view id;
	BoundaryOpKind kind = BoundaryOpKind::imageSampleBilinear;
	std::string_view forwardBehavior;
	std::string_view backwardProxy;  ///< stopGrad / STE / bilinearTranspose / custom
	std::string_view sourceFile;
	std::string_view sourceAnchor;
};

export enum class DiffMode : uint8_t { autoBwd, manualAdjoint, nonDiff };
export struct MathOpSpec {
	std::string_view name;
	std::string_view passState;      ///< 归属 pass（保持 per-pass 一个 dispatch）
	std::string_view sourceModule;
	std::string_view entry;
	std::span<const MathEdgeRef> inputs;
	std::span<const MathEdgeRef> outputs;
	DiffMode diff = DiffMode::autoBwd;
	std::string_view adjointEntry;   ///< manualAdjoint 档必填
	std::span<const std::string_view> boundaryOpIds;
	std::string_view sourceAnchor;
};

// 校验器（实现住 math_view_impl.cppm）：扩展名/枚举越界脏值、空槽、
// 切片有序无重叠无空洞完整覆盖（differentiable 与 adjoint 两条轴独立，不强制等价）、
// 定点尺度规则、manualAdjoint ⇔ adjointEntry。
export bool isValidExtentSpec(const ExtentSpec& spec);
export bool isValidChannelSlice(const ChannelSlice& slice, uint8_t physicalChannels);
export bool isValidImageViewSpec(const ImageViewSpec& spec);
export bool isValidBufferViewSpec(const BufferViewSpec& spec);
export bool isValidBoundaryOpSpec(const BoundaryOpSpec& spec);
export bool isValidMathOpSpec(const MathOpSpec& spec);
export std::string_view formatNameFor(StorageEncoding encoding, uint8_t physicalChannels);

}  // namespace Knodax
```

### 3. Lua FFI 强类型收敛草案（`kdx/scene/lua_graph_plan_builder.cppm` + `tools/lua_graph_plan_api.hpp`）

参考 `third_party/lua_cpp` 的所有权 FFI 语义（`ADR-0015` / `FFI-方言手册.md`），并结合对 `apigen.py` / `sig_dump` / `lua_graph_api.py` / `lua_graph_plan_impl.cppm` 的实测核对：
- **`Scalar<T>`**（`enum class`，内联 ≤16B）：可按值传、可 `==`、**可做 Lua table 键**、跨类型混传即报错、无悬空；
  - `ImageId` / `BufferId` / `PassId` 定位为 **EnTT `Entity` 式的会话内运行期句柄**（不是编译期闭合词表），由 `GraphPlan` 槽位表签发——既兼容现有数据档/测试里的动态自定义名字，又能在连边/查询期消灭字符串与 `scratchName` 悬空兜底；
  - `ImageFormat` / `DepthFormat` / `ViewSpecId` 为编译期闭合枚举（颜色/深度分立，Buffer 彻底消灭 `"inherit"`）。
- **`Aggregate<T>`**（≤16B 平凡可复制）：用于 `ExtentSpec`。**实测约束**：`lua_cpp` 的 `TypeBuilder::Field` 目前只支持 `int64_t/double/float/bool` 与非零大小 extern 类型（`uint32_t` / 定长数组注册期 abort，enum 字段读出全零）⟹ **`ExtentSpec` 在 Lua 侧注册为不透明 16B `Aggregate`（不暴露 `.Field`），只经工厂函数（`rg.extent.render()` / `swapchain()` / `scaled(base, s)` / `fixed(w, h)`）构造并按值传递**，无需改 `lua_cpp` 内核。
- **`Borrowed<T>`**：仅用于构建期链式 builder（`GraphPlan` / `PassBuilder`）；不用于已落图句柄（`Borrowed` 不能做 table 键且空借用 `if b then` 恒真）。
- **`Result<T, E>`**：`lua_cpp` 原生支持 `Result<Enum, Enum>`；所有查找返回 `(handle)` 或 `(nil, code)`，彻底删除 `GraphPlan::scratchName`。
- **明确保留 `std::string_view` 的边界**：新名字声明入口（`new_pass` / `add_image` / `add_buffer`）、`refuse(code, message)` 文案、`param_number/bool/text` 的外部参数名与文本返回值、`entry_state`（运行期动态派生表 + 空串哨兵）。

新增 6 个 C++ FFI 类型：

| C++ 类型 | FFI 形态 | 语义定位与取代的 Lua 字符串 / 样板 |
|---|---|---|
| `ImageId` (`enum class : uint32_t`) | `Scalar`（会话句柄） | 取代 `input`/`output`/`size_from`/`color_input` 的图像附件名字符串；支持任意自定义名 |
| `BufferId` (`enum class : uint32_t`) | `Scalar`（会话句柄） | 取代 buffer 附件名字符串；与 `ImageId` 隔离，传错类型 FFI 当场拒 |
| `PassId` (`enum class : uint32_t`) | `Scalar`（会话句柄） | 取代 `insert_before`/`has_pass`/`redirect_input` 的 pass 名字符串 |
| `ImageFormat` / `DepthFormat` (`enum class : uint16_t`) | `Scalar`（闭合枚举） | 取代 `rg.format.*` 字符串表；移出实现分区成可 import 单源，颜色/深度分立，消灭 `"inherit"` |
| `ExtentSpec` (16B，复用 `kdxbase/math_view`) | 不透明 `Aggregate` | 取代 `{fixed=, scale=, swapchain=}` 临时 table，工厂构造 + 按值传递（不暴露 `.Field`） |
| `ViewSpecId` (`enum class : uint32_t`) | `Scalar`（闭合枚举） | 指向 `ImageViewSpec` / `BufferViewSpec` 单源表，支持 `materialize` 一行落图并返回句柄 |

目标签名轮廓（`tools/lua_graph_plan_api.hpp` 草案）：

```cpp
// @ffi ownership borrowed
class PassBuilder {
public:
	Borrowed<PassBuilder> state(std::string_view name);           // 或后续收敛为 PassStateId
	Borrowed<PassBuilder> entry_state(std::string_view name);     // 保留：运行期动态词表 + 空串哨兵
	Borrowed<PassBuilder> workgroup(int64_t x, int64_t y, int64_t z);
	Borrowed<PassBuilder> size_from(ImageId img);                 // 只收 ImageId
	Borrowed<PassBuilder> body_owned();
	Borrowed<PassBuilder> sample_read(ImageId img);               // 只收 ImageId
	Borrowed<PassBuilder> storage_image_write(ImageId img, RgLoadOp load, RgStoreOp store);
	Borrowed<PassBuilder> storage_image_rw(ImageId img, RgLoadOp load, RgStoreOp store);
	Borrowed<PassBuilder> storage_read(BufferId buf);             // 只收 BufferId
	Borrowed<PassBuilder> storage_write(BufferId buf);            // 只收 BufferId
};

// @ffi ownership borrowed
class GraphPlan {
public:
	// 从 MathView 单源直接落图并返回会话句柄
	ImageId  materialize_image(ViewSpecId spec);
	ImageId  materialize_adjoint_image(ViewSpecId primalSpec);
	BufferId materialize_buffer(ViewSpecId spec);

	// 显式构建（支持动态自定义名，立刻签发强类型句柄，后续连边不再传字符串）
	Borrowed<PassBuilder> new_pass(std::string_view name, RgPassKind kind);
	ImageId  add_image(std::string_view name, ImageFormat fmt, ExtentSpec extent, bool storage, bool history);
	ImageId  add_depth(std::string_view name, DepthFormat fmt, ExtentSpec extent);
	BufferId add_buffer(std::string_view name, bool resident);

	// 查找返回 Result<Handle, PlanLookupError>（无 scratchName 悬空问题）
	lua::ffi::Result<PassId, PlanLookupError>   find_pass(std::string_view name);
	lua::ffi::Result<ImageId, PlanLookupError>  find_image(std::string_view name);
	lua::ffi::Result<BufferId, PlanLookupError> find_buffer(std::string_view name);
	lua::ffi::Result<ImageId, PlanLookupError>  color_input(PassId pass);

	// 消费 builder 并返回 PassId
	PassId insert_before(Borrowed<PassBuilder> pass, PassId anchor);
	PassId insert_after(Borrowed<PassBuilder> pass, PassId anchor);
	void   redirect_input(PassId target, ImageId from, ImageId to, RgUsage usage);
	void   refuse(RgRefusalCode code, std::string_view message);  // 保留自由文本
};
```

> **落地节奏与已核实改造点**：
> - **阶段 1**：先落 `kdx/base/math_view.cppm`（覆盖 `upscale` / `training` + 5 张 `kGBufferAttachments` 验证异质 packing），零行为变化；
> - **阶段 3 前（连同债-240）**：增量升级 `lua_graph_plan_builder`，已核实需同步改四处——
>   1. `third_party/lua_cpp/tools/ffi/apigen.py`：`bind` 路径补 types 段（复用 `gen_fields` 的拓扑排序，过滤与 `classes` 重名项），并删掉 `lua_graph_plan_impl.cppm:212-219` 的 8 行手工 `Scalar` 防重名 abort；
>   2. `kdx/scene/render_graph_formats.cppm`：抽出可 import 的 `ImageFormat` / `DepthFormat` 枚举单源，并在 `lua_graph_plan_impl.cppm::makeEnumPrelude()` 中用 `wrapEnum` 注入替代纯字符串表；
>   3. `tools/lua_graph_api.py`：颜色/深度格式分表解析，并为枚举化后的表补「枚举表键存在性」静态检查（防止去掉字符串注解后静态 lint 变薄）；
>   4. 现有 `kdx/data/plans/*.lua` 按新句柄 API 迁移。

---

## 阶段 0：基线冻结（等阶段 4 训练收口）

- 时点：`docs/上采样可微训练_plan.md` 阶段 4 已收口（2027-01-01）；开工即冻结基线。
- 锁定三份口径为重构前快照：`docs/FSR纳入自身_规范.md`、`docs/上采样可微训练_plan.md`、
  `docs/可微渲染器用途_先遣调研.md`。
- 记录**当时实测**的基线（不抄今天的数字）：upscale 前向/共享 shader 清单与数量、训练
  shader 数量、`just upscale-grad-check` 用例数、4 个 training 夹具（loss/rcas/accum/lowres）
  的真实读数与 raw FD 容差、oracle/smoke 锚、`just gates` 六步基线、现有测试例数。
- 产出：基线清单 + 锚表（落 `docs/数学视图_plan.md` 基线节，或届时新建同目录基线文档）；
  零代码改动。
- 退出：工作树干净；不再改 upscale_*/training_*；基线锚可在干净树逐条复现。

## 阶段 1：Math View 声明层（零行为变化）

- 在 `kdxbase`（纯值、零设备、无 Slang 依赖）新增声明模块（模块 `math_view`，文件
  `kdx/base/math_view.cppm` 已创建，类型层 + 校验器落地；形制照 `kdx/base/upscale_param_registry*.cppm`，完整类型定调见 §0.5）：
  - `ExtentSpec`（16B 平凡可复制符号尺寸，`kdxscene` / Lua FFI 共用）；
  - `ImageViewSpec` + `ChannelSlice`（只服务 Image；物理 HWC 容器 + 逻辑通道语义切片 + `StorageEncoding` 单源推导格式 + `AdjointPolicy`；首期覆盖 `upscale` / `training` + 5 张 `kGBufferAttachments`）；
  - `BufferViewSpec`（只服务 Buffer；挂 `just reflect` 反射 struct 或 `scalar`/`linearGrid` 定点累加，不硬套 `ChannelSlice`）；
  - `BoundaryOpSpec`（imageSampleBilinear / imageStoreQuant / bufferToImageUnpack / fixedPointScatterAccum / historyDetach / steClamp / roundFloor / bitCast 等）——**所有非可导点、STE、stop-grad 与 Buffer↔Image 桥接只在这里声明**；
  - `MathOpSpec`（`name, passState, sourceModule, entry, inputs, outputs, diff(autoBwd/manualAdjoint/nonDiff), adjointEntry, boundaryOpIds[], sourceAnchor`；边引用用 `MathEdgeRef` 显式区分 `image/buffer/param`）；
  - `UpscaleParamSpec` 增加/派生「消费 op」关联（不复制默认值/域，继续引用
    `UpscaleTunables{}` 与现有注册表单源）。
  - 具体图附件声明目录（catalog）分步落地：`kdx/scene/math_view_catalog.cppm` 已覆
    G-buffer 5 张 + upscale 23 物理附件（25 个逻辑视图）+ `upscale_param_buffer` +
    training 19 张 Image（基础 14 + temporal 5）/ 6 个 Buffer（基础 3 + temporal 3），
    对账 `kGBufferAttachments` / `upscaleOwnAttachmentDescs()` /
    `trainingImageAttachmentDescs()`。（`spd_mips` 与 `intermediate_fp16x1` 采用同一物理
    附件的多逻辑视图表达：per-mip 双语义 / 帧内双角色；training 表住实现分区
    `math_view_catalog_training.cppm`。）
- **Spike（先做）**：`reflection_tool slang` 能否从 Slang C API 取自由函数签名/参数名？
  - 能：schema 增 mathOps 段，`just reflect` 生成校验产物（生成物入库，进 SHA1 护栏）。
  - 不能：退回「C++ 声明表 + sourceAnchor 对账 + `tools/upscale_grad_check.py` 编译/梯度门」，
    并把限制与原因写进规范，不硬造伪反射。
- 把 `docs/FSR纳入自身_规范.md §3.4` 的固定梯度表转成 machine-readable manifest（从
  BoundaryOp/noDiff 声明 + 每行 reason/前向保持/反向代理/参数必经抽取）；新增只读检查
  （stdlib-only Python 或并入 `tools/checks/rules_reflection.py` 风格）对账
  「manifest ↔ 规范文档 ↔ Slang 源码锚」，**必须带正反锚**（删一行/改锚点/改代理必红；
  规则失效/扫描面空必须出声，沿用 rules_layers/rules_reflection 的覆盖率读数纪律）。
  新增/变更项硬门；既有表按只减基线走。
- 规范文档的 §3.4 改为生成视图/理由文档：表内容由 manifest 渲染/对账，手工改表即红，
  不保留「手工表 + manifest」双份真相。
- 禁止：不改任何 `.comp.slang` 前向表达式、不改默认画面、不改输出、不新增交付图节点。
- 退出：`just reflect` + `just checks --strict` + `just gates` 六步绿；正反锚自检绿；
  固定梯度表由生成物/检查对账。
- 估计：0.5–1 天。
- **落地结果（2027-01-01）**：
  - 类型层：`kdx/base/math_view.cppm` + `math_view_impl.cppm`（`ExtentSpec` 16B 平凡可复制、
    `ImageViewSpec`/`ChannelSlice`/`BufferViewSpec`/`FixedPointMode`/`BoundaryOpSpec`/
    `MathOpSpec`、六个校验器与 `formatNameFor`；`StorageEncoding` 补 `s32`；`ChannelSemantic`
    补 `auxiliary`；`differentiable` 与 `AdjointPolicy` 两轴独立），判据 =
    `tests/test_math_view.cppm`。
  - 图附件目录：`kdx/scene/math_view_catalog.cppm` + `_impl` + `_training`（G-buffer 5、
    upscale 23 物理附件 / 25 逻辑视图、training 19 图 / 6 buffer、`upscale_param_buffer`；
    名字全部引用 `render_graph` 契约常量，`viewName` 全局唯一），与
    `kGBufferAttachments` / `upscaleOwnAttachmentDescs()` / `trainingImageAttachmentDescs()`
    逐字段对账，判据 = `tests/test_math_view_catalog.cppm`。
  - Slang 自由函数反射：`slang_reflect::queryFunctions` + `schema_loader` 的 `mathOps` 段 +
    `reflection_tool mathops` + `kdx/shaders/math_ops_schema.lua` → `kdx/generated/math_ops.json`
    （进 `REFLECTION_PAIRS` SHA1 护栏；首期 4 个真实函数验证端到端，后续阶段按
    MathOp/recipe 需要扩充）；检查面 = `tools/checks/rules_math_view.py` 的 mathOps 对账
    （schema ↔ JSON ↔ 源码唯一锚 + 18 条正反锚自检，规则失效出声）。
  - 固定梯度 manifest：`kdx/upscale_grad_manifest.lua`（58 行 / 96 源码锚，单一真相源）→
    `reflection_tool render --lua` 生成 `kdx/generated/upscale_grad_manifest.md`；
    `docs/FSR纳入自身_规范.md §3.4` 手工表已移除，保留口径与反向完备性声明并指向生成视图；
    检查面 = `rules_math_view.py` 的 `upscale_grad_manifest_checks`（manifest 自洽 / 源码锚 /
    生成视图逐格对账 / §3.4 不得留手工表 + 19 条正反锚自检，读数
    `58 行 / 源码锚 96 / 视图 58 行`）。
  - `UpscaleParamSpec` 的「消费 op」关联不新增冗余字段：消费 pass 由既有
    `UpscaleParamGroup` + `UpscaleBackwardCompletenessSpec::forwardPasses` 单一来源派生，
    MathOp/MathEdgeRef 的边关联在阶段 2/3 接入时消费该来源。
  - 门禁：`just reflect`、`just checks --strict`、`just gates` 六步全绿（`just test`
    2699 例 / 451727 断言两轮一致；`tools-check` 含 `lua-roles-check`）。

## 阶段 2：敏感度 / 归因报告（数学视图的第一个消费者，dev-only）

- 复用训练子系统与 `upscale.train` 双闸形态：默认零挂载、门关零构造、不进交付库；新增
  dev-only 敏感度模式（不改变 `fsr.tunables` 默认、不改交付 `aa=*` 图）。
- 报告内容：
  - 现有梯度产物：每参数梯度（`training_dparams_readout` 等）、每 pass 的 dL/d 附件范数
    （现有邻接图与后续 recipe 探针）、每像素贡献图导出（可选附件）；
  - **结构性零梯度清单**：由 recipe/参数注册表语义声明 + 图可达性联合给出，区分
    结构性零（常量零输入/next-frame-only/history detach 等）与公式错；对已知两条
    （`reactivenessScale`、K=1 `accumulationAddedPerFrame`）复现并断言；
  - op 级 `dL/dValue` 范数：MVP 先覆盖现有邻接/参数/显式探针，op 级全量留到 recipe 落地后
    补齐（见 §0.6）。
- 逐像素贡献图/可选附件走既有 `/readback` KDXRAW01 + `tools/imgqa`（**新增 imgqa 子命令**，
  按 kdx-diag skill，不在 /tmp 另写 Python）；白名单/格式对账照既有测试同步。
- 验收：
  - 复现现有夹具数值与结构性零清单（`reactivenessScale`=0、K=1 `accumulationAddedPerFrame`=0
    等）；
  - 正反锚：故意坏一个 adjoint / 错一个结构零声明，必须被报告或检查抓到；
  - 交付默认路径逐位不变（截图锚/smoke/oracle），`just gates` 绿。
- 收益决策门：若敏感度报告不能明确指出阶段 3 值得做的高杠杆点，就停在声明层 + 报告，
  不硬推全量反向生成。
- 估计：1 天（MVP 口径）。
- **落地结果（2027-01-01）**：
  - **分类层（纯值、零设备/零 IO）**：新增模块 `kdx/base/sensitivity_report.cppm`（`buildSensitivityReport`
    吃 12 float readout + 6 旋钮 + 图 pass 名集合 + `upscaleBackwardCompletenessSpecs()` 声明表，
    输出逐参数状态 `active/structuralZero/unreachable/declaredZeroButNonzero/undeclaredZero/nonFinite`
    + 各状态计数 + `readoutTailZero` + `ok`；分类顺序固定：无效槽/图不可达 → 非有限 → 结构零声明↔
    语义梯度 → active，`undeclaredZero` 只看「声明非零却量到 0」不猜结构零；语义梯度直接调
    `upscaleTrainableParamsFromTunables` / `upscaleTrainableParamSemanticGrads`（不复制默认值与
    sharpness 链式因子）。判据 = `tests/test_sensitivity_report.cppm`（真表阳性锚 + 4 组反锚：
    错结构零声明、坏 adjoint 读数/tail 非零、图不可达缺 pass、非有限/无效槽）。
  - **仪器层**：imgqa 子命令 `sensitivity-report`（实现在 `tools/imgqa/`：`cli_table_sensitivity.cpp` +
    `sensitivity_report_cmd.cpp` + `sensitivity_report_metric.*` + `selftest_sensitivity.cpp`），
    命令形状 `imgqa sensitivity-report --readback DIR --state PATH [--json PATH]`；读
    `DIR/manifest.json` + 附件（要求必有 `training_dparams_readout` rgba32_sfloat 3×1/48B）与
    state 的 `fsr.tunables` 6 旋钮 + `capabilities.passes[].name`；输出确定性 JSON
    （`frame` 优先 `manifest.frame` 不取 `/state.frame`、`params`（6 条含
    `name/gradFieldIndex/structuralZero/reason/rawGradient/semanticGradient/reachability/status/violation`）、
    `structuralZeros`、`summary`、`readout{values,tailZero}`、`attachments`（全浮点附件
    `pixels/nonFinitePixels/nonzeroPixels/l1/l2/maxAbs/meanAbs/contributionMap`）、`opLevel`
    （MVP = 6 参数梯度 + `training_` 前缀附件 l2Norm，op 级全量仍留阶段 3/4 recipe））；
    退出码 0 = `summary.ok=true`、1 = 报告生成但 `ok=false`（仍写 JSON + stdout 打 `VIOLATION ...`）、
    3 = 输入/manifest/state 非法。
  - **`/readback` 白名单**新增 5 枚梯度附件：`training_rcas_dinput`（rgba32_sfloat 输出分辨率）、
    `training_accum_dmask_local`（rgba32_sfloat 输出分辨率）、`training_accum_dluma_local`
    （**r32_sfloat** 输出分辨率）、`training_accum_dmask`（rgba32_sfloat render 网格）、
    `training_accum_dluma`（**r32_sfloat** render 网格）；KDXRAW01 容器新增 `r32_sfloat` 档
    （4 B/px，单通道 luma 伴随）；既有 `training_instability_dmask` 仍可点名。
  - **真 GPU 夹具**：新增 `tools/training_sensitivity_check.py`（stdlib-only，dev-only）+
    `just sensitivity-check`。流程 = 合成 `gt-dynamic-seq-v1` 320×180 数据集 → staging
    （`render_scale=0.5` + `aa=fsr` + temporal + jitter + `subsystems.lua` 声明 training +
    `training.lua enabled=true` + `camera.lua frame_yaw` + `fixed_frame_time_ms` 去墙钟 +
    `fsr.tunables` 6 旋钮直写）→ headless 起引擎、`/readback` 锚定绝对帧 2 点名 11 枚附件 +
    `/state` 存 `state.json` → `imgqa sensitivity-report` → 报告断言 → 独立进程再跑一遍
    （确定性）→ 改副本 readout 的两种坏 adjoint 反锚。产物落
    `build/training_fixture_sensitivity/`（`report.json` / `readings.json` / `logs/`，不入 git）。
  - **最终夹具参数**（2027-01-01，gentoo-9950x / RTX 5090）：`render_scale=0.5`（render 160×90 /
    输出 320×180）、`frame_yaw=0.005`、`anchor_frame=2`、`fsr.tunables`：
    `velocity_factor=0.05`（默认 1.0 在 yaw 0.005 下 `saturate(4KVelocity·vf/0.5)` 饱和 ⟹
    velocityFactor 梯度 0，降到 0.05 落线性区）、`reactiveness_scale=1.0`、
    `shading_change_scale=1.0`、`accumulation_added_per_frame=1/3`、
    `min_disocclusion_accumulation=-1/3`、`sharpness=0.2`；`/state.fsr.tunables` 6 字段与写入值
    逐字段吻合（f32 精度内）。
  - **结构性零清单（报告实测）**：2/6 = `reactiveness_scale(defaultZeroInput)`（默认反应性遮罩
    `upscale_default_reactivity_mask` 清 0 ⟹ `0×scale=0`）+ `accumulation_added_per_frame
    (k1NextFrameOnly)`（只写下一帧 accumulation 状态，K=1 history detach 当帧梯度 0）；两者
    `semanticGradient` 恰 0.0。其余 4 个首期参数全部 `active`（语义梯度有限且非 0）：
    `velocity_factor` `1.46667126e-5`、`shading_change_scale` `−2.72874718e-6`、
    `min_disocclusion_accumulation` `−7.00124001e-5`、`sharpness` raw `−6.90851721e-6` →
    语义 `−3.15931015e-6`（`raw × 2ln2 × exp2(2·0.2−2)`，相对误差 < 1e-6）。`readout[6..11]` 全 0。
  - **逐附件范数读数**（`anchor_frame=2`；`training_` 前缀进 `opLevel`）：

    | 附件 | 格式 | 维度 | `l2Norm` | `maxAbs` | `nonzeroPixels/pixels` |
    |---|---|---|---:|---:|---:|
    | `training_dloss` | rgba32_sfloat | 320×180 | `2.29429e-3` | `3.03269e-5` | 57600/57600 |
    | `training_rcas_dinput` | rgba32_sfloat | 320×180 | `2.31830e-3` | `5.26149e-5` | 57600/57600 |
    | `training_accum_dmask_local` | rgba32_sfloat | 320×180 | `3.10030e-4` | `9.65774e-5` | 11630/57600 |
    | `training_accum_dluma_local` | r32_sfloat | 320×180 | `6.29887e-5` | `1.21400e-5` | 24812/57600 |
    | `training_accum_dmask` | rgba32_sfloat | 160×90 | `3.55092e-4` | `1.30132e-4` | 5267/14400 |
    | `training_accum_dluma` | r32_sfloat | 160×90 | `1.01872e-4` | `3.12318e-5` | 13116/14400 |
    | `training_instability_dmask` | rgba32_sfloat | 160×90 | `0.0` | `0.0` | 0/14400 |
    | `training_dparams_readout` | rgba32_sfloat | 3×1 | `7.19168e-5` | `7.00124e-5` | 2/3 |

    全部 `nonFinitePixels=0`；`training_instability_dmask` 恒 0 是 pass6 gate 关（frame 2 上一帧
    accumulation=1/3 < 0.9）的量值事实，不是 op 级「该 op 无用」的证据（如实记录，不做脆弱
    全非零断言）。
  - **正反锚**：① 坏 adjoint（改副本 readout，实跑 `imgqa sensitivity-report`）：`readout[2]`
    （`shading_change_scale`）置 0 → rc=1、`summary.ok=false`、状态 `undeclaredZero`、stdout 打
    `VIOLATION shading_change_scale`；`readout[1]`（`reactiveness_scale`，结构零）置 0.25 →
    rc=1、状态 `declaredZeroButNonzero`、`summary.declaredZeroButNonzero=1`；② 错结构零声明：
    C++ 单测 `sensitivity_report: 反锚 1（错结构零声明 → undeclaredZero / declaredZeroButNonzero）`
    对真声明表拷贝做 `structuralZero none↔defaultZeroInput` 变异；脚本 `--selftest` 再独立断
    言 `validate_report` 拒绝「把结构零口径改错 / status 改 active / 梯度非 0 / 手写 expected
    zeros 改错 / structuralZeros 缺项 / active 数不对 / sharpness 语义不符 / attachment 缺项 /
    nonFinite 非 0 / 要求非零附件为 0 / 确定性布尔 false / frame 漂移」（阳性 4 + 反锚 19，rc=0）；
    `imgqa selftest` rc=0（含 §decode 四格式闭式与 cmd 正反锚）。
  - **确定性**：同 staging 配置独立进程再跑（换 port，`run_base`/`run_dup`）：11 枚请求回读附件
    SHA256 逐位相同；两次 `report.json` 字节完全相同（`bitwiseReadback=true` / `bitwiseReport=true`）。
    与既有夹具交叉口径：`build/training_fixture_lowres_grad/readings.json` 24 跑
    `reactivenessScale` / `accumulationAddedPerFrame` 恒 0（`consistent=true`），结构性零口径一致。
  - **门禁命令**：`python3 tools/training_sensitivity_check.py --selftest` rc=0、
    `just sensitivity-check` rc=0（真 GPU，读数 → `build/training_fixture_sensitivity/readings.json`）、
    `just imgqa selftest` rc=0、`just checks --strict` / `just build` / `just test` / `just tools-check`
    rc=0；未改 shader 前向/交付默认图/训练前向表达式。
  - **收益决策门结论（基于本次实测，不硬推）**：**建议继续阶段 3**（试点 rcas / pass7），依据：
    ① 报告已把「结构零（2/6，附原因）vs 公式错（violation）」分开，并且两种坏 adjoint 与错声明都被
    抓到——这是阶段 3 双轨对拍与固定梯度 manifest 体检的现成量具；② pass 级 dL/d 附件范数有
    一个量级的可排序差异：loss→rcas 链（`training_dloss` / `training_rcas_dinput`，l2 ≈ 2.3e-3）比
    accum adjoint 段（LR 邻接 `training_accum_dmask` 3.55e-4 / local 3.10e-4、`dluma` 6.3e-5–1.0e-4）
    大 6–36×，参数梯度也集中在 `min_disocclusion_accumulation`（7.0e-5）与
    `velocity_factor`（1.5e-5），说明 rcas 与 accum（pass7 LR gather/速度因子路径）两条反向链是
    当前**最值得先迁 recipe 试点**的高杠杆点；③ 结构性零集合已经把「接线缺口」
    （reactiveness 遮罩恒 0）与「时间窗口 detach」（accumulation-added 只在 K>1 贡献）区分开，
    指名了两条后续改动（外部遮罩接线、TBPTT 历史 adjoint），推进阶段 3/4 有明确的下一步。**局限
    （如实记录）**：本次读数只有 1 帧（K=1、frame 2、l2 + 合成 320×180 序列）、cost 维度不在报告里
    （`|dL/d中间量|×扰动幅度 ÷ 成本` 还缺 profiler 一侧）；`training_instability_dmask` 因 pass6
    gate 关是 0，不能读成「该 op 不重要」；`reactiveness_scale` 结构零是接线缺口而非旋钮无用；
    `opLevel` 仍只列参数梯度 + 已有邻接附件（op 级全量 dL/dValue 要等阶段 3/4 recipe 探针）。
    因此阶段 3 的直接收益主要落在**维护性/可审计性**（自动生成 adjoint 与手写对拍、声明层消费
    固定梯度 manifest），画质/性能收益不在本次读数里。

## 阶段 3：统一 Lua 图源 + 反向图生成试点（2027-01-01 拍板开工）

### 3.0 裁决与硬约束

**债-240 裁决 = 方案 B（图源统一 Lua）**：

- Lua 角色（`kdx/lua_roles.lua` 单源 + `just lua-roles` 生成物）：
  - `plan render`：既有特性 plan，`kdx/data/plans/*.lua`（water / vfx / upscale 等）；
  - `plan base`：引擎内置基础图，`kdx/data/plans/base/*.lua`；
  - `plan stylized`：游戏专属风格化图，`kdx/data/plans/stylized/*.lua`。
  `LuaGraphPlanHost::load` 增加期望角色参数，三类加载器严格匹配自己的角色，错角色/缺头拒绝。
- `configs/render_graph.lua` 改为**显式选路**：`return { preset = "builtin_deferred" }` 选
  `plan base` 脚本；`return { graph = "stylized/<name>" }` 选 `plan stylized` 脚本。空表、
  旧 `attachments`/`passes` 数据表形态、缺文件均结构化失败，不隐式回落 C++ 图。
- `deferredRenderGraphDesc()` 降为测试 oracle；生产基图由
  `kdx/data/plans/base/builtin_deferred.lua` 从空图用 builder 产出，经 `applyFeaturePlan`
  落图。无条件 shadow base 拓扑也迁入 base plan（plan input 提供 cascade 数 / map size /
  format）；reserved 附件 / entry variant 等引擎资源策略仍留 C++，catalog 的 base 名字从
  本次实际求值的 base desc 派生，不从 C++ oracle 抄。
- **运行期重编译 / “热更新”边界（2027-01-01 用户明确）**：这里的“热更新”只要求
  **特效语义层级的图组合 / 排布**——在允许的安全点按当前 `RgGraphState` 重新解析生效特性，
  对图做组合/重排（开关特效、按目录 `after`/`before` 排序、插入/改道/替换节点）并重编译；
  **不要求**运行时监视并热替换 Lua plan 脚本源文件（脚本源热重载属 Lua 脚本/工具通道，不在渲染图这个通道里）。
  - base / stylized / feature plan 在每次 `assembleGraph` 安全点按当前状态重新求值，不把 plan
    结果缓存成启动期固定图；`RgGraphAssemblyContext` 持可重求值的 base plan 来源/provider，
    生命周期随 context/seed 保活；
  - 特效门切换、特性组合/次序变化、场景切换、选路变化、`backprop` 切换（若允许运行期切）都走
    同一条 `submitState → assembleGraph → RgGraphEditorService trial/commit → Renderer 安全点
    recompile` 链；不在录制中途改图，不造第二条改图入口；图外/设备级变化按 `switchCost`
    明确拒绝或走重载路径，不静默半切换；
  - 加载/求值失败、图拒绝或编译失败保留旧 committed 图，旧图/槽位/历史不半改；
  - 运行期测试必须覆盖：开关特效后成功重编译并可关回、多个特效按目录/ops 组合与次序变化后
    图结构正确、拒绝/坏图保留旧图、场景/门变化重新求值、`backprop` 开关切换后训练节点/附件
    干净增删（若允许运行期切）；不要求写「脚本文件热替换」测试。
- **训练 / 推断唯一开关 = `backprop`**：加进 `RgGraphState` / `RgPlanInput`（canonical hash
  字段），由现有 `training.lua enabled` / `trainingActive` 单一驱动；默认 `false`（推断 =
  只前向，编译期剪掉 loss / adjoint pass、训练附件与 buffer）；`true` 生成反向子图。
  最终目标是把上采样前向与 loss+反向收成**同一个 plan owner**（脚本内按 `g:backprop()`
  分支），不再把训练图当成独立配置开关/独立 owner 的双份拓扑；过渡期旧
  `upscale_train_plan.lua` 可作双轨参考臂，但必须吃同一个 `backprop`。

### 3.1 分批工作包

- **P0 — 角色与加载底座**：`plan base` / `plan stylized` 角色 + 路径 + 生成物 +
  `rules_lua` 正反锚；`LuaGraphPlanHost::load(path, expectedRole, error)` 与各宿主调用点；
  `tests/test_lua_graph_plan.cppm` 角色错配/缺头/错路径反锚；同步
  `docs/Lua角色与资产路径治理_规范.md`。
- **P1 — 基图迁 Lua + 显式选路 + `backprop` 开关 + 重编译链**：
  - 新增 `kdx/data/plans/base/builtin_deferred.lua`（含默认 shadow base 拓扑）；
  - `render_graph_config` 改为选路 + base plan 求值；全部 30 个 `qa/configs/*/render_graph.lua`
    与出厂 `configs/render_graph.lua` 改显式 preset；移除旧数据表图回落；
  - catalog base 名字从实际 base desc 派生；`render_graph_assembly` / `RgGraphEditorService`
    的 base 来源按当前选路重新求值（不缓存启动 desc），保留 trial/commit 与失败旧图不变；
  - `RgGraphState` / `RgPlanInput` / Lua builder 加 `backprop` 与 `g:backprop()`；推断零训练
    节点/附件、训练图结构与既有 l2 / l2_temporal 一致；加特效组合/次序重编译与开关切换测试；
  - 图哈希/截图锚显式重立：旧 C++ desc 与 Lua base 用 A/B 图摘要/附件表哈希/编译产物/截图
    逐条对照，不只看“画面像”；差异按规程记录/重锚；
  - 同步 `kdx-render-feature` / `kdx-lua-pilot` skill、`docs/架构.md`、`docs/技术概念.md`、
    债-240 台账（P1 落地后结案）。
- **P2 — Lua builder 升级 + mathOps 扩面**：
  - 升级 `lua_graph_plan_builder`：颜色/深度 `ImageFormat`/`DepthFormat` 枚举单源、
    `ExtentSpec` 工厂与不透明 Aggregate、`ImageId` / `BufferId` / `PassId` 句柄与查找 Result、
    `ViewSpecId` + `materialize_image/buffer/adjoint_image`（按试点需要逐步迁既有 plan）；
    base plan 需要 clear/名称等缺口同步补；
  - 扩充 `kdx/shaders/math_ops_schema.lua` 覆盖 rcas 试点所需的纯数学函数（共享 leaf +
    fixed-gradient 对应 entry），`just reflect` 更新 `kdx/generated/math_ops.json`，扩
    `rules_math_view` 正反锚。
- **P3 — 单 pass MathRecipe 反向生成试点（优先 rcas）**：
  - 声明层加 pass 级 **MathRecipe**：有序 `MathOpSpec` + 边界适配器 + 输入/输出视图绑定，
    仍按 per-pass 单 dispatch（op 只是 pass 内 IR）；
  - 反向由 recipe 反向拓扑生成节点：自动 op 走 `bwd_diff` 薄包装（编译期静态 shader 入口，
    运行期不生成 shader/SPV；照 `training_rcas_adjoint.comp.slang` 等先例），特殊 op 挂
    `manual(adjointEntry)`（近似倒数导数、除法奇点 `finiteOrZero`、STE、固定顺序归约等）；
  - **落图只走既有 Lua plan 通路**：`GraphPlan` 暴露 recipe materializer，产普通 `RgEditOp`
    交 `applyFeaturePlan`，Lua plan owner 仍决定何时/是否按 `backprop` 追加反向段；不新增
    第三套图构造/执行路径；
  - 双轨对拍：保留手写 `training_rcas_adjoint` 作参考臂——结构/边/附件硬一致；两独立进程
    两跑逐位确定性；新旧逐附件/梯度按 §0.4 预算比对（能逐位处逐位）；raw GPU FD 误差在原
    夹具预算内；`just sensitivity-check` 分类/结构零清单一致；全绿后再移除该 pass 手写反向。
  - 风险闸门：若 manual 挂钩/边界适配/成本超预期，停在这一步 re-align，不回退声明层与报告成果。

### 3.2 验收与命令

- P0/P1：`just lua-roles-check`、`just test`（含新增角色/选路/特效组合重编译/`backprop` 正反锚）、
  `just checks --strict`、`just gates` 六步、`just smoke --aa fsr`、截图基线/`just regress`
  同机前后对照；图哈希/附件表哈希 A/B 读数落 `docs/近期实测数据.md`。
- P2：`just reflect` + `just lua-graph-api-check` + `just checks --strict`；
  既有 Lua plan 迁移后图摘要不变。
- P3：`just upscale-grad-check`、`just sensitivity-check`、`just fsr-own-oracle-gpu`（参考表就绪时）、
  `just smoke --aa fsr`、`just gates` 六步；双轨读数落 `docs/近期实测数据.md`。
- 退回线：运行期特效组合/重编译被拒时保留旧图的反锚不成立、或 `backprop` 推断图残留训练
  节点/附件、或图源统一后无法在安全点重编译——任一条即停，不推进 P3。

### 3.3 落地结果（2027-01-01，P0 + P1）

- **P0 角色底座**：`kdx/lua_roles.lua` 增 `base` / `stylized` 域与 `plan base`（`kdx/data/plans/base/*.lua`）
  / `plan stylized`（`kdx/data/plans/stylized/*.lua`）元组（20 条，`just lua-roles` 生成物 +
  `rules_lua` 正反锚）；`LuaGraphPlanHost::load(path, expectedRole, error)` 在候选 State 解析前
  装角色策略，错角色/缺头保留旧脚本；`tests/test_lua_graph_plan.cppm` / `test_lua_config.cppm`
  正反锚。计划契约类型（`RgEditOp`/`RgFeaturePlan`/`RgPlanInput`/`RgPlanProvider`）迁入
  `render_graph_features`（编译器 `export import` 转出），避免 Lua 宿主 import 闭包膨胀。
- **P1 基图与选路**：
  - 新增 `kdx/data/plans/base/builtin_deferred.lua`（`plan base`）：从空图 builder 声明 deferred
    9 附件 + 5 pass（G-buffer/ao 显式清黑、clear 字段逐格入测试）+ shadow_map + 图首 N 条
    shadow 级联 pass（viewport/名称/格式/级联数由 `evaluateBasePlanGraph` 从 C++ 单源注入
    `RgPlanInput::params`，Lua 不抄图集公式）+ 光照三 state 的 shadow 读边；`deferredRenderGraphDesc()`
    / `buildShadowBasePasses()` 降测试 oracle；`finalizeBaseGraph` 只剩 reserved 附件注入。
  - `configs/render_graph.lua` 与 30 个 `qa/configs/*/render_graph.lua` 改显式
    `return { preset = "builtin_deferred" }`；`loadRenderGraphConfig` 返回 `RgGraphSelection`
    （`preset` / `graph = "stylized/<name>"`），空表/缺文件/旧 `attachments`/`passes`/`variant`/
    未知键/双键/非法名都结构化拒绝，不回落 C++ 图。
  - `RgBasePlanProvider` + `LuaBasePlanProvider`（按选路缓存 host、每次 `resolve` 返回的 plan
    在每次 `assembleGraph` 重新求值，不缓存求值结果）；新增 `render_graph_assembly_base.cppm`；
    `RgGraphAssemblyContext::baseDesc` → `basePlanProvider`，`RgGraphAssemblyResult` 携本次
    派生 catalog；`builtinFeatureCatalog()` base 名字改由 `fillCatalogBaseNames` 从实际 base desc
    补填（provenance / `/graph/catalog` 同源）。`PassBuilder` 新增 `clear_color` / `clear_depth`
    （API 头 + 生成绑定/stub/meta 刷新）并拆分 `lua_graph_plan_builder_pass.cppm`。
  - **运行期特效语义组合/重编译**：`tests/test_render_graph_base_plan.cppm` 覆盖特效开关
    （water/vfx/taa）trial/commit 重编译并关回基线、多特效组合次序、坏选路/加载失败保留旧
    committed 图、preset/stylized 选路切换重新求值；不要求脚本源 watcher/热替换。
  - **`backprop` 单开关**：`RgGraphState` / `RgPlanInput` 增 `backprop`（默认 false=推断），
    canonical hash 纳入，`builtinIntent` 从 `trainingActive` 唯一种入；Lua `GraphPlan:backprop()`
    可读；运行期切换由 `RgGraphEditorService` 以 `notRuntimeEditable` 明确拒绝（训练 buffer
    注册/plan provider 装载仅启动期按它装配，不半切换）；推断图零训练节点/附件。
  - **A/B 读数**：Lua base plan（含 shadow 拓扑）与 C++ oracle `deferredRenderGraphDesc()+
    buildShadowBasePasses(..., kShadowMapSize)`：`activeGraphHash lua=36751babcbd902dc
    oracle=36751babcbd902dc`、`attachmentTableHash lua=e40f5e45d8593821
    oracle=e40f5e45d8593821`；测试 `test_render_graph_diff` 的装配图 `graph[3]`
    attachmentTableHash 因 shadow 附件序从 reserved 后移到 base 内而由 `13448c74274db413` →
    `c913e16eadf49a27`（activeGraphHash 四枚不变），已按来源重录。worker 实跑：
    `just lua-roles-check` / `just lua-graph-api-check` / `just build` / `just test`（2716 例 /
    453788 断言两轮一致）/ `just checks --strict` / `just gates` 六步 / `just smoke --aa fsr`
    （PASS errors=0）均 rc=0。截图基线/画面锚最终复测与 `docs/近期实测数据.md` 汇总由主 agent
    收口时补记。

### 3.4 落地结果（2027-01-01，P2）

- **mathOps 扩面**：`kdx/shaders/math_ops_schema.lua` 新增 rcas 7 个纯数学函数
  （`upscaleApproxReciprocalDeriv` / `upscaleRcasLuma2` / `upscaleRcasNoiseResidual` /
  `upscaleRcasNoiseFactor` / `upscaleRcasRingLobe` / `upscaleRcasResolve` /
  `upscaleRcasFilterColors`），按反射参数名/类型/顺序 + 唯一 `sourceAnchor`，`diff=autoBwd`、
  `adjointEntry=""`、`boundaryOpIds={}`（代理写在函数体/手写反向里，无独立 manual 入口；
  `BoundaryOpSpec` 注册表留 P3）。`tools/reflection_tool.cpp` 的 `mathops` 支持多个 `--shader`
  （`upscale_accumulate_sharpen.comp.slang` + `upscale_rcas.comp.slang`）；`kdx/generated/math_ops.json`
  更新为 11 条（4 原有 + 7 rcas），`just reflect` 幂等；`rules_math_view` 仍 18 条正反锚自检绿
  （读数 `mathOps 清单: 11 条 / 源码锚 11 / 字段对账 171`）。
- **Lua builder 强类型升级**：
  - `render_graph.cppm` / `render_graph_formats.cppm` 导出 `ImageFormat` / `DepthFormat` 强类型枚举
    与颜色/深度表单源（`kImageFormatTable` / `kDepthFormatTable`）；旧字符串词表从同表派生。
  - `new_attachment(name, kind)` 去掉 format 字符串参数；`AttachmentBuilder` 增 `image_format` /
    `depth_format` / `extent_spec`；Lua 侧 `rg.format` 字符串表删除，改
    `rg.image_format.*` / `rg.depth_format.*`（`Scalar<Enum>`）；既有 5 张图 plan 全部迁移，
    图摘要不变。
  - `ExtentSpec` 在 Lua 侧为不透明 16B `Aggregate`，只经 `rg.extent.{render,swapchain,scaled,fixed}`
    工厂构造（不暴露 `.Field`）。
  - `kdx/base/math_view.cppm` 增 `ViewSpecId`（`Scalar<ViewSpecId>`）；`math_view_catalog` 增门牌映射：
    Image 段 = gbuffer → upscale → training(true) 声明序 1..N，Buffer 段从 `kViewSpecIdBufferBase`
    （1024）+1 起；`rg.view.*` 词表现取目录；`GraphPlan:materialize_image/adjoint_image/buffer`
    从 catalog 单源落图（默认 `materialize_image` 的 storage=false；P3 若需 storage primal 再扩显式开关）。
  - `GraphPlan` 增 `ImageId` / `BufferId` / `PassId` 会话句柄（1 起，0=非法）、`find_image/find_buffer/find_pass`
    返回 `Result<Handle, PlanLookupError>`、`color_input_id/swapchain_color_consumer_id/deferred_light_id`、
    `add_image/add_depth/add_buffer`；`PassBuilder` 增句柄版连边（`sample_read/input_image/
    input_image_ops/output_image/storage_image_write/storage_image_rw/storage_read/storage_write/
    size_from_image`）；既有名字版保留兼容。`lua_graph_plan_builder` 主接口拆
    `:session` / `:materialize` / `:pass` / `:attachment` 分区；`apigen.py` bind 路径补 types 段
    （枚举→Scalar、结构体→Aggregate/Boxed）；`tools/lua_graph_api.py` 颜色/深度分表、生成
    `kRgImageFormatVocabulary` / `kRgDepthFormatVocabulary`、数据档 lint 扩到 `kdx/data/plans/**/*.lua`
    并禁用 `rg.format`（负对照 13/13）。
- **验证**：worker 实跑 `just build`、`just test`（2719 例 / 453919 断言两轮一致）、
  `just checks --strict`、`just lua-graph-api-check`、`just reflect`（生成物逐位一致）、
  `just gates` 六步、`just smoke --aa fsr` PASS 均 rc=0；`tools/lua_graph_api.py --negctl`
  13/13、`apigen.py --negctl` 17/17、`third_party/lua_cpp/test.sh check` 全绿。
- **P3 待注意**：`materialize_image` 默认 `storage=false`、`materialize_adjoint_image` 命名/规格口径
  暂定 `<物理名>_adjoint` / `promoteF32` 升 f32 / `same` 同编码（P3 与训练图既有名字对齐时按需
  扩/映射）；`third_party/lua_cpp/tools/ffi/apigen.py` 改动在子模块内（提交时随子模块指针一起入账）。

### 3.5 C++ 图源存量盘点（2027-01-01 核对）

**结论：严格意义的 C++ 内置基图 = 0（生产 owner 全是 Lua）；C++ 仍持有 26 个内置特性图的生产 plan owner，另有 5 处 oracle/对照/拒绝面与 1 处非图拓扑注入。**

- **生产 owner = Lua（5 份，已迁）**：
  - `kdx/data/plans/base/builtin_deferred.lua`（`plan base`：deferred 基图 + 无条件 shadow 基图）；
  - `kdx/data/plans/water_plan.lua`（`water`）、`vfx_plan.lua`（`vfx`）、
    `upscale_own_plan.lua`（`aa.fsr` 前向）、`upscale_train_plan.lua`（`upscale.train` loss+反向）。
  - `plan stylized` 角色与 `kdx/lua_roles.lua` 规范路径已就绪，当前无生产风格化图脚本。
- **C++ 仍是生产 owner 的内置特性图（26 个 feature id；经 `staticFeaturePlanFunction` /
  `computeChainPlanFunction` / `diagnosticFeaturePlanFunction` 查表，均走同一
  `applyFeaturePlan`，不是第二套图装配）**：

| 族 | feature id | 实现位置（kdx/scene） |
|---|---|---|
| 后处理 / 速度 | `aa.taa`、`ssr`、`ao_apply`、`velocity`、`velocity_skinned`、`hi_z` | `render_graph_feature_compiler_plans.cppm`（+ `_hi_z.cppm`） |
| AO / GI / DI | `ao.rtao`、`ao.gtao`、`gi.realtime`、`gi.ssgi`、`di.restir`、`di.raster` | `_plans.cppm`、`_gtao.cppm`、`_ssgi.cppm`、`_rtgi.cppm`（+ `_rtgi_attach` / `_rtgi_denoise` / `_rtgi_passes`）、`_di.cppm` |
| 阴影 / 点光 | `shadow.evssm`、`shadow.izb`、`contact_shadow.ss`、`contact_shadow.rt`、`point_shadows.rt`、`point_shadows.rt_ssp`、`point_shadows.evssm`、`point_shadows.hybrid` | `_plans.cppm`、`_izb.cppm`、`_point_shadows.cppm`（4 个点光档共享 `planPointShadow`/`appendPointEvssmGraph`） |
| 材质 / 调试 / 剔除 | `bloom`、`material.transmission`、`diagnostics.picking`、`diagnostics.highlight`、`diagnostics.material_debug`、`meshlet_cull` | `_bloom.cppm`、`_transmission.cppm`、`_picking.cppm`、`_highlight.cppm`、`_material_debug.cppm`、`_meshlet.cppm` |

- **C++ oracle / 对照 / 拒绝面（不算生产 owner）**：
  - `deferredRenderGraphDesc()`、`buildShadowBasePasses()`：生产基图已由 `builtin_deferred.lua`
    接管，C++ 仅测试/oracle（`render_graph_builtin.cppm`）；
  - `planWater`（对应 `water_plan.lua`）、`planUpscaleOwn`（对应 `upscale_own_plan.lua`）：
    测试 oracle，不在生产静态表；
  - `planUpscale`：vendor/对照黑盒 plan，只在测试/互斥拒绝面使用，不在默认生产路径；
  - `planUpscaleTrainProviderRequired`：`upscale.train` 未挂 Lua provider 时的结构化拒绝兜底，
    不产图；
  - `renderGraphSelfCheck` 内的 `RgGraphDesc{...}` 合成样本：内置自检夹具，不是内置图。
- **非图拓扑的 C++ 注入**：`finalizeBaseGraph` 仍由 `appendReservedAttachments` 按
  `builtinRuntimeResourcePlan()` 注入 reserved 附件占位（引擎资源策略，不是完整图/plan；
  base 的 pass 拓扑与 shadow 都在 base plan Lua 里）。
- **迁移口径（2027-01-01 用户确认方向）**：剩余 26 个 C++ 特性 plan **最终也都应由 Lua
  装配/拥有**，但不急，**慢慢按改动热点/消费者逐步迁**，不做 big-bang；每迁一个保持
  「一个特性一个 owner」与 `RgFeaturePlan`/`applyFeaturePlan` 既有通路，图摘要/截图锚不变
  （或按规程重锚），迁完一处就从 C++ 生产表移除对应项（测试 oracle 可保留）。阶段 4 聚焦
  训练/反向 recipe 收编；阶段 5 按高杠杆消费者逐 pass 迁；其余存量在后续改到该特性时顺手
  迁，不新造第三套图装配，也不阻止当前继续用 C++ plan。

### 3.6 落地结果（2027-01-01，P3：rcas 单 pass MathRecipe 反向生成试点）

- **声明层（kdxbase）**：新增 `kdx/base/math_recipe.cppm` / `_impl.cppm`（`MathRecipe` /
  `MathRecipeBinding` / `MathRecipeAdjoint` / `RecipeAdjointKind` / `decideRecipeMaterialize`
  与校验器：必填/唯一/枚举/边合法/相位成对/external 槽/adjoint manual⇔entry、auto⇔wrapperEntry）；
  `math_view` 增 `RecipeId` 门牌、导出 `isValidMathEdgeRef`，`BoundaryOpKind` 增
  `branchFallback` / `singularityGuard` / `fixedOrderReduction`。
- **rcas recipe 表与边界注册（kdxscene）**：新增 `math_recipe_catalog.cppm` / `_impl.cppm`：
  5 条 `BoundaryOpSpec`（output STE / bitCast / exposure 分支 / finiteOrZero 奇点 / dparams
  固定顺序归约）+ rcas recipe（7 个 mathOps 引用、7 个视图绑定含双相位 internal_upscaled_1/2
  与 external exposure 槽、6 条固定梯度 manifest 行 `grad_51..55/58`、参数 `sharpness`、
  autoBwdThinWrapper 入口 `trainingRcasFilter`）；数据只存 id/名字引用，不复制签名/数值/锚；
  `math_ops_schema.lua` 填 rcas 的 `boundaryOpIds` 并 `just reflect` 刷新生成物。
- **检查器**：`rules_math_view.py` 新增 `math_recipe_checks`（解析 catalog 的 `@recipe-data`
  标记区，与 mathOps JSON/源码锚/manifest 行/视图目录/参数注册表/反向完备性/边界注册表对账；
  25 条正反锚 + 规则失效 error + 覆盖率读数；`config.py`/`main.py` 接入；`docs/风格检查规则.md`
  增 §30）。
- **Lua 落图通路**：`GraphPlan:materialize_recipe_adjoint(RecipeId)`（builder `:recipe` 分区，
  FFI/生成绑定/stub/meta 刷新；`rg.recipe.*`）；只发普通 pass/边 op、走既有 `applyFeaturePlan`，
  幂等；未知 id=`invalidEdit`、缺前置/`backprop=false`=结构化拒绝且不落 op。
- **唯一 owner + 双轨**：`upscale_train_plan.lua` 增 `rcas_recipe` 节点参数（默认 false = 旧手写
  arm 原样不变；true 走 `materialize_recipe_adjoint(rg.recipe.rcas)`）；`upscale.train` nodeParams
  增该 boolean（graph 档）；无第二 provider。旧手写 `training_rcas_adjoint` 保留为参考臂。
- **实测读数**（worker 实跑；详见 `docs/近期实测数据.md §15`）：
  - 双轨图哈希逐位同：`activeGraphHash hand=1569fc17e1b16854 recipe=1569fc17e1b16854`、
    `attachmentTableHash hand=adaade30ccafc31f recipe=adaade30ccafc31f`；pass/附件数、名称序、
    rcas adjoint 输入/输出边序、usage/load/store、workgroup、sizeFrom、锚点全等；交付图零训练节点。
  - `just upscale-grad-check` 38/38 + chain 6/6；`training_rcas_grad_check.py` 解析
    `0.000105275767` vs rawFD `0.000104233623`（diff `1.04e-06`，rel 0.01，lim `2.21e-06`）
    `bitwise=True`；`just sensitivity-check` 6 参数/结构零 2/6 与 §14 一致且
    `bitwiseReadback=true`/`bitwiseReport=true`；`just smoke --aa fsr` PASS（errors=0）；
    `just fsr-own-oracle-gpu` rc=0（15 组 + 反向锚 17/17）；`just test` 2723 例 / 454554 断言
    两轮一致；`just reflect` 幂等；`lua-graph-api-check` / `lua-roles-check` rc=0。
  - `MathRecipe 对账` 读数：1 条 recipe / op 引用 7 / 视图 7 / 边界 5（锚 5） / 梯度行 6 / 参数 1；
    `tools/upscale_grad_check.py` 过期「近似倒数 stop-grad」注释按 kdx-doc-stale 修正。
  - 主 agent 收口时修复计划文档中一条不存在目录反引号指针与一处黑话命中后，复跑
    `just checks --strict` / `just gates` 六步全绿（见 `docs/近期实测数据.md §15` 收口记录）。

## 阶段 4：8 pass 全量 + 训练图收编

**切片（2027-01-01 拍板，三块分开做，不混着动）**：

- **P4-A（已落地 2027-01-01，纯数据/声明层，零行为变化）**：pass5/6/7 的 `[Differentiable]` 函数进
  `math_ops_schema.lua` + `just reflect` 刷新 `math_ops.json`；`MathRecipe` 声明层补多伴随/
  相位/前置依赖表达能力（保持 rcas 既有 arm 逐位不变）；新增 pass5 reactivity / pass6
  instability / pass7 accum（双伴随）recipe + 对应 `BoundaryOpSpec`；`rules_math_view.py`
  对账扩到全部 recipe；`upscale_train_plan.lua` 按 pass 增双轨节点参数（默认 false = 旧手写
  臂逐位不变）；图哈希双轨逐位一致 + 默认交付图零训练节点。**不动** C++ dispatch/runtime
  与 shader 数学。
- **P4-B（P4-B0 设计 / P4-B1 声明与编译器推导 / P4-B2 通用节点体与 Lua 收回均已落地）**：
  PyTorch 式 recipe 收敛（前向声明 + op 导数/边界 + C++ 编译器推反向图与执行契约）与反射
  驱动 push/binding；`training_pass_runtime` / `training_pass_impl` 的 5 条 recipe 反向 stage
  switch 已删除并由通用 `RecipeBackwardBody` 取代；Lua 收回高层语义，旧手写臂与开关全部删除，
  不留回落路径。
- **P4-C（C1 已落地 2027-01-02：声明收口；C2 finiteOrZero 去重可选未做）**：
  `training_*_adjoint.comp.slang` 薄包装/手写余量按 op 级 `adjointEntry` 如实登记；
  `training_loss` / `training_loss_reduce` / `training_dparams_reduce` 保留 loss/reduction op；
  TBPTT `historyDetach` 做成显式边策略；全套夹具与门禁验收。纯数学 shell 抽取（`finiteOrZero`
  4 份拷贝）不与 P4-C 绑定，另立独立评估。

- 其余 pass 迁入 recipe（含阶段 0 前已手写的 pass 6 反向迁移，不是首次补 pass 6）。
- `kdx/frame/training_pass_runtime.cppm` / `training_pass_impl.cppm` 的 stage switch 收缩成
  「按图 plan + recipe 录 dispatch」的通用节点体；手动收集的 shader/输入槽由图 plan 与 recipe
  派生（相位槽/常量快照等运行期绑定仍走共享 `UpscaleFrameParityState` 单源）。
- `training_*_adjoint.comp.slang` 中纯数学归到对应 op 的 adjoint_entry；
  `training_loss` / `training_loss_reduce` / `training_dparams_reduce` 保留为 loss/reduction op
  （固定顺序归约是它的语义，不重写）。
- TBPTT 的 historyDetach 做成显式边策略（为后续 K>1 训练切好口，不提前实现 K>1）。
- 验收：A0/A1/B oracle 与既有梯度对拍全绿；`just fsr-own-oracle-gpu`、`just fsr-own-fp16-check`、
  `just smoke --aa fsr`、`just upscale-grad-check`、四个 `training_*_grad_check.py`、`just gates`
  六步全绿；交付默认逐位不变；结构零清单/报告与阶段 2 一致。
- 估计：1–2 天（按量级看，真实工作量取决于阶段 3 recipe 边界适配是否顺）。

### P4-A 落地结果（2027-01-01）

- **声明层扩展**（`kdx/base/math_recipe*.cppm`）：`MathRecipeBinding::source`（`catalogView` /
  `chainColorInput` + 角色占位名 `kRecipeChainColorInputRole`）、
  `MathRecipe::prerequisitePassStates`；相位别名按视图族配对（`*_1`/`*_2` 同族紧邻，同族
  前缀唯一，取代计数相等）；集合级 `adjointPassState` 唯一 + 前置依赖图三色 DFS 无环。
- **mathOps 扩面**：`math_ops_schema.lua` 补被 recipe 引用的 16 个 `[Differentiable]` 叶子
  （reactivity 4 / instability 2 / accumulate_sharpen 新增 10）⇒ 27 条；`KdxReflection.cmake`
  mathops 编译名单加 `upscale_prepare_reactivity.comp.slang` / `upscale_luma_instability.comp.slang`；
  `just reflect` 二次运行 `kdx/generated` 逐字节一致。**未改 shader / C++ dispatch / runtime**。
- **catalog 分三份**：`math_recipe_catalog_impl.cppm`（rcas + 全表合并查表）、
  `math_recipe_catalog_training_mask.cppm`（pass5 reactivity / pass6 instability + 共享转置
  边界）、`math_recipe_catalog_training_accum.cppm`（pass7 accum / accum_lr 双伴随）；5 条
  recipe（门牌 1..5）+ 22 条 `BoundaryOpSpec`（rcas 5 + mask 11 + accum 6，每个 id 至少
  被一条 recipe 引用、sourceAnchor 在源码出现）。`accum` 动态色链头用 `source=chainColorInput`
  （materializer 取 `color_input(upscale_prepare_inputs)`，不硬编码附件名）；`accum_lr`
  前置 `accum`、`instability` 前置 `accum_lr`、`reactivity` 前置 `accum_lr` + `instability`；
  `adjoint` 政策与 shader 事实对齐（reactivity/instability/accum = `autoBwdThinWrapper`，
  accum_lr = `manualEntry` / `main`）。
- **materializer**：`lua_graph_plan_builder_recipe.cppm` 增缺前置（含 `prerequisitePassStates`）
  结构化拒绝、动态色链头解析、catalog 逻辑视图经 `spec.name` 映回物理图附件；rcas 行为不变。
- **双轨**：`upscale_train_plan.lua` 增 `accum_recipe` / `accum_lr_recipe` /
  `instability_recipe` / `reactivity_recipe` 节点参数（默认 false = 旧手写臂逐位不变；
  `upscale.train` nodeParams 同步 4 个 graph 档 boolean）；5 个单开关 + 全开共 6 臂与手写臂
  `activeGraphHash=1569fc17e1b16854` / `attachmentTableHash=adaade30ccafc31f` 逐位相同，
  pass/附件/边序/usage/load/store/sizeFrom/workgroup/anchor 逐项一致；默认交付图零训练节点。
- **检查器**：`rules_math_view.py` 多文件合并数据面 + `source`/角色名对账 + 相位族配对 +
  prereq 解析/唯一/无环 + 集合级唯一 + 正反锚 32 条；读数 `MathRecipe 对账: 5 条 recipe /
  op 引用 28 / 视图 43（动态 1） / 边界 24（锚 22） / 梯度行 42 / 参数 6`；`docs/风格检查规则.md §30`
  与 `docs/近期实测数据.md §16` 同步。
- **验收实跑**：`just reflect` 幂等；`just lua-graph-api(-check)` / `lua-roles-check` rc=0；
  `just test` 两轮一致 2725 例 / 461444 断言；`just checks --strict` rc=0；`just gates` 六步
  全绿；`just smoke --aa fsr` PASS；`just fsr-own-oracle-gpu` 15 组 + 反向锚 17/17；
  `just upscale-grad-check` 38/38 + chain 6/6；四个 `training_*_grad_check.py`
  （accum / instability / lowres / rcas）rc=0 且 `bitwise=True`。
- **未决**：`accum_lr` 的 `manualEntry` 入口取 compute 入口 `main`、`gradManifestIds` 引用共享行
  `grad_46` + `grad_56`（无专属 manifest 行）；`accum.history_detach` 边界 id 待 P4-C 提升为
  显式边策略；reactivity/accum 的 `gradManifestIds` 取该前向 pass 全部 manifest 行 + `grad_58`
  的全集口径（未逐行裁剪）。带 `inout` 的 `[Differentiable]` 函数未在 P4-A 收进 mathOps。

### P4-B0 设计（2027-01-01 拍板：PyTorch 式 recipe + 反射驱动的反向图与执行契约）

**总原则（2027-01-01 拍板）**

- **执行契约和反向图推导归 C++ 图编译器**，不是 Lua，也不是每个 pass 手写的 C++ 绑定表 /
  push 组装函数。recipe 只做 PyTorch 式的前向声明；反向 pass 图、边、排序、相位对、dispatch
  尺寸、binding 行、push 字节都由编译器从 recipe + 反射生成物 + 图事实 + `UpscaleFrameParityState`
  单源派生。
- **单一来源与硬拒绝**：shader binding 号/方向只信 `kdx/generated/compute_bindings_generated.cppm`；
  push 字段布局只信反射生成物（同一次 Slang 反射同时产 struct 与字段元数据）；缺 binding、
  多 binding、缺 push 字段来源、类型/布局不符、导数入口缺失、顺序成环 = 编译期/构造期直接
  报错，**不静默走驱动默认、不回落手写表、不留临时别名补丁**。
- **不运行期生成 shader（红线）**：PyTorch 映射是 `autograd.Function` + 编译图变换，不是
  运行期生成 Slang/SPIR-V。**recipe/编译器只能自由组合既有静态 operation**（已有 shader
  模块/入口与 `mathOps` 导数）；现有 operation 组合不出来的能力，要么结构化拒绝，要么另立
  静态 op 走正常反射/契约流程，不在编译器内拼接/合成 Slang 源。融合 shader 内部仍静态手写/
  薄包装，编译器负责图级反向与执行契约。
- **不碰**：RenderGraph 的 barrier/layout/usage 所有权、交付默认 `aa=*`、前向表达式与操作数序、
  P4-C 的 loss/reduction op 与 historyDetach 显式边策略（本切片只收 5 条 recipe 伴随 pass）。

**编译器边界（LSP / OCP，2027-01-01 用户约束）**

- **定位**：渲染图总是要编译的；本切片是把之前手糊的编译/Runtime 边界还债，不能再用临时特判
  补丁绕过。规模不大，**允许简单**：不做边裁剪/融合/优化 pass 框架，推导只做端口与依赖解析、
  逆拓扑排序、保守拒绝和描述符发射。
- **OCP（对扩展开放、对修改关闭）**：
  - 新增 recipe / op / 边界 / shader 只改**数据声明与注册表**（`mathOps` / `BoundaryOpSpec` /
    recipe 目录）以及反射生成物，不改编译器本体；编译器内**禁止按 recipe id / pass state /
    shader 名的 switch/if 特判**。
  - 编译契约按阶段纯数据化：输入 = 图事实 + recipe 目录 + 反射元数据 + 规范帧常量契约；
    输出 = `RgComputeExecutionDesc`。扩展点是统一描述符/注册表/接口，不是条件分支；`composed`
    与 `autogradFunction` 的差异由描述符字段/策略接口统一表达，核心只消费统一接口。
  - 一个 recipe 一个 owner；新增操作独立注册，不改既有 recipe 的声明。
- **LSP（实现可替换）**：
  - 所有 recipe/operation/provider/节点体实现统一契约：相同输入产生相同结果/失败语义
    （结构化拒绝、整份不落半份图、不静默跳过），不得要求调用方认识具体类型或 downcast。
  - 通用节点体与专用节点体都只经 `ComputePassBody` 契约被图/执行器消费（`ownsDispatch`、
    `record`、barrier 归属一致）；通用实现可替换专用实现，专用实现不得放宽通用契约。
  - 同一份执行描述无论来自哪条 recipe，都走同一套推导/校验/构造检查路径，失败面一致。
- **P4-B1 落实**：编译器纯推导、执行描述与 checker 按上述边界搭好；P4-B2 的通用节点体作为
  `ComputePassBody` 的一个标准实现接入，不把 recipe 知识塞回节点体或图执行器。

**1. PyTorch 映射（recipe 声明模型）**

| PyTorch | 本仓对应 |
|---|---|
| `nn.Module` / `forward()`：只写前向 op 组合 | `MathRecipe` = 前向模块/函数声明：命名端口（输入/输出/参数/buffer/外部槽）+ 有序 op 引用 + 边界语义 |
| op 自带 backward | `mathOps` 每条自带 `[Differentiable]` / `autoBwdThinWrapper` / `manualEntry` 静态伴随入口 |
| `autograd.Function` 自定义 `forward/backward` | `rcas`/`reactivity`/`instability`/`accum`/`accum_lr` 作为自定义 Function：声明前向端口 + 静态反向内核入口；编译器不拆融合 shader 内部 op 重新生成代码 |
| `detach()` / `no_grad` / STE | `historyDetach`、STE、`no_diff(round)`、`finiteOrZero` 作为 op/端口的显式边界标注（不再堆一份游离的 recipe 边界清单） |
| `saved_tensors` | 前向图附件本身；反向读哪些视图由前向端口/数据流自动推出 |
| `backward()` 一次调用，autograd 逆拓扑生成反向图 | 一个高层反向展开调用/编译器自动展开：按端口生产和消费关系建依赖边、逆拓扑排序、插成训练反向段 |
| `nn.Parameter` / `register_buffer` / `torch.optim` | 现有 `upscale_param_registry` + dParams 固定顺序归约/宿主优化器保持 |

**2. 声明形状（`kdx/base/math_recipe*.cppm` + `kdx/scene/math_recipe_catalog*.cppm` 改造）**

- **端口声明**（由现有 `MathRecipeBinding` 演化）：`kind + viewName/role + usage + direction +
  phase + phaseRole + external + source + shaderBinding`；`shaderBinding` 写 shader 里的
  binding 变量名（如 `g_dilatedReactiveMasks`，名字不是号，号由反射表解析）；不进图边的
  采样器/参数缓冲/外部固定槽用封闭角色词表标注（角色解析器唯一住在 kdxframe，不按 pass
  复制槽号）。`source` 保留 `catalogView` / `chainColorInput`。
- **op 声明**：有序 `MathRecipeOp`（引用 mathOps 名 + 输入/输出端口引用 + 边界标注），
  每个 op 的导数政策与边界引用进 op 注册表/哈希；支持两种模式：
  - `composed`：纯 op 数据流，编译器可按端口依赖推反向边；
  - `autogradFunction`：融合/手写反向内核（现有 5 条全属此模式），声明前向端口与静态反向
    内核身份（`adjoint.kind` / `entry` / `wrapperEntry` / `sourceModule` + pass state 契约
    常量），编译器推图级反向、边序与执行契约，不假装能对融合 shader 内部逐 op 重算导数。
- **保留为反向内核身份契约（单处常量）**：`adjointPassState`（pass_vocabulary 契约常量，
  保证图哈希/barrier/registry 身份不变）、`adjoint.sourceModule`/`kind`/`entry`/`wrapperEntry`。
- **退场字段（改由编译器派生，不再手写）**：
  - `bindings` 不再作为“反向 pass 的手写边表”；端口声明同时服务前向/反向契约，图边由
    编译器按 direction/phase/usage/source 推出（相位对展开为静态两相边）；
  - `workgroup` → 从 shader 入口反射元数据读取并校验；
  - `adjointSizeFrom` → 由主输出端口（primary output）的图附件 extent 派生；多输出尺寸不同
    时要求显式主输出标注，否则报错；
  - `adjointAnchorPass` → 由训练反向段所属模块的图位置（如训练段锚点 `tonemap`）统一决定，
    recipe 不再逐条写锚点；
  - `prerequisitePassStates` → 由端口生产/消费关系做逆拓扑排序自动得到，成环/缺生产者报错；
  - per-recipe `gradManifestIds` / `paramRefs` → 由 op/端口的边注册表并集派生（先补
    op→manifest 行归属，检查器强制全覆盖），recipe 不再手抄重复清单；
  - `BoundaryOpSpec` 游离列表 → 边界语义挂到 op/端口标注上，注册表只留语义与锚核对。
- **phaseRole**：端口相位对声明 `current` / `opposite` 语义（如 accum adjoint 读相反相位历史）；
  槽位选择统一走 `upscale_paritySlots`（`kdx/base/upscale_params.cppm` 单源），不再每 pass
  维护 `[p]`/`[1-p]` 数组。

**3. 反射生成物（`tools/reflection_tool` + `cmake/KdxReflection.cmake`）**

- **已有**：`kdx/generated/compute_bindings_generated.cppm`（binding 名→号+读写方向）、
  `kdx/generated/compute_push_types_generated.cppm`（push struct + `static_assert` 布局）。
- **补齐（彻底路线）**：同一次 `compute-push` / `compute-access` 反射遍历再产一份机器可读的
  执行元数据（拟新生成模块，名字落成时定）：
  - 每 shader 的入口名、thread group 尺寸（`numthreads` 三轴，当前反射未取，需扩 `slang_reflect`）；
  - push 字段表：`{name, offset, size, typeKind}`（padding 字段单独标记；布局仍由同源 struct
    `static_assert` 双锁）；
  - shader 源模块 → SPV 键/入口身份映射（与现有 `computeShaderKey` 规则同源）。
- **push 填充规则**：字段按名字从唯一运行期上下文取——dispatch 尺寸（`width`/`height`）+
  `UpscaleFrameParityState` 帧常量（`renderSize`/`upscaleSize`/`previousFrameUpscaleSize`/
  `maxRenderSize`/`jitterOffset`/`downscaleFactor`/`deltaPreExposure`/`frameIndex`/
  `jitterPhaseCount` 等，已有字段同名）；编译器按反射类型/偏移写字节。字段名不在规范上下文、
  类型不符或未覆盖 = 直接报错；**不建每 pass 字段别名表**——需要新常量就把它加进
  `kdx/base/upscale_types.cppm` 的帧常量契约（单处），shader push 字段随之用同名。
- **checker（`tools/checks/rules_math_view.py`）**：recipe 端口 `shaderBinding` 与
  `compute_bindings_generated` 双向覆盖（多/缺/重名/不在 shader 均红）；push 字段表与规范
  上下文双向覆盖（未知字段/未覆盖字段/类型不符/偏移漂移均红）；workgroup/entry/sourceModule
  对反射结果；边界锚/导数入口保留现有核对；新增正反锚（缺 binding、多余 binding、未知 push
  字段、类型不符、缺导数入口、端口依赖成环、缺主输出、workgroup 漂移）。

**4. C++ 图编译器推导（纯数据，零设备）**

输入 = 当前图（GraphPlan 视图/编译图）+ recipe 目录 + 反射执行元数据 + 参数注册表 +
`UpscaleFrameParityState` 约定；输出 = 每条反向 pass 的纯值 `RgComputeExecutionDesc`：

1. **选 recipe 与建反向依赖图**：按图里存在的前向 pass / 特征状态选活跃 recipe；端口生产/
   消费关系建 DAG（如 accum 的 `training_accum_dmask_local/dluma_local` 被 accum_lr 消费，
   accum_lr 的 `training_accum_dmask/dluma` 被 instability/reactivity 消费）；缺生产者或
   成环 = 结构化拒绝。
2. **逆拓扑排序与插段**：按 DAG 逆拓扑 + 稳定次序（同层按 recipe 门牌/前向逆序）排序；整段
   插入训练反向段锚点（由高层训练模块给，如 `tonemap` 前），不再逐 recipe 写
   `adjointAnchorPass`/`prerequisitePassStates`。
3. **边与相位推导**：每端口映射到 catalog 逻辑视图/动态色链头角色 → 物理图附件；相位对自动
   展开两相边，`phaseRole` 决定奇偶槽；external/param/sampler 不进图边但进 shader binding
   表；usage/load/store 由端口声明推导。
4. **dispatch 属性**：workgroup 取反射入口 `numthreads`；sizeFrom 取 primary output 端口附件
   extent（并校验所有输出尺寸规则）；相位变体（奇/偶）按 `frameParity` 选择绑定槽。
5. **执行描述内容**：pass state、shader 键/入口/SPV、按反射序的 binding 表
   （binding 号=反射查表、名字、来源角色：图附件 / 相位槽组 / 外部槽角色 / 参数缓冲 /
   采样器）、push 字段来源表（name/offset/type→规范上下文键）、workgroup、dispatch 尺寸
   来源、相位选择规则。**不含设备句柄**，可无 GPU 单测。
6. **分层**：纯推导住 `kdxscene`（可 import kdxbase 的纯反射生成物，不得 import kdxframe/
   device）；kdxframe 负责把执行描述解析成堆槽/采样器槽/图附件句柄并建 shader object。

**5. 通用执行节点体（kdxframe）**

- 新增一个通用 `ComputePassBody` 实现，按 `RgComputeExecutionDesc` 为每条 recipe 反向 pass
  录 dispatch：构造期按描述解析图附件/RT 缓存槽/buffer 句柄/sampler 槽并调
  `makeMappedCompute`（资源+采样器混合版，仍走按名解析与 compute hazard 对账；缺槽/缺角色/
  hazard 未覆盖 = 构造期抛）；逐帧按 `frameParity` 选奇偶 shader 变体、按反射字段表填 push
  字节、`vkCmdPushDataEXT` + dispatch。图属 barrier/layout 仍由图计划发，节点体只录自己的
  dispatch 与私有同步。
- 删除 5 条 recipe 反向 pass 的 `TrainingPassBody::Stage` 分支、`TrainingRuntime` 手抄槽字段、
  `buildTrainingShaders` 对应硬编码 binding 行与 push 组装函数；upload / loss / loss_reduce /
  dparams_reduce / temporal prev_out / commit 仍留专用节点体（P4-C 的 loss/reduction/自定义 op
  范围）。交付默认无训练 pass 时零构造红线不变。

**6. Lua 侧收敛（少暴露）**

- `upscale_train_plan.lua` 不再枚举 recipe id、不调逐条 `materialize_recipe_adjoint`、不暴露
  `rcas_recipe` / `accum_recipe` / `accum_lr_recipe` / `instability_recipe` / `reactivity_recipe`
  节点参数；只保留高层训练模块语义：loss 形态、训练段锚点/顺序、上传/loss/reduce/dParams
  节点拓扑。
- 反向段改由编译器一次展开（例如高层 `backward` 展开/自动按图前向 pass 选 recipe），
  排序、边、相位、dispatch 全在 C++ 编译器。`materialize_recipe_adjoint` 从 Lua API 词表退役
  （`tools/lua_graph_plan_api.hpp` + 生成绑定/stub/meta 随 `just lua-graph-api` 更新）；
  未知/不完整 recipe、缺前向、缺导数 = 结构化拒绝，整份 plan 拒绝不落半份图。
- 双轨验证期（P4-B1）保留测试内部旧手写臂对照开关（不进 `upscale.train` nodeParams、不进
  Lua 计划 API）；对拍绿后删旧手写臂、P4-A 开关与 `rg.recipe.*` 词表，不保留回落路径。

**7. 切片与验收闸门**

- **P4-B1（声明 + 推导，零行为变化）**：改 recipe 端口/op 声明形状（加 `shaderBinding`/
  `phaseRole`/角色词表，删派生字段）；扩反射生成 push 字段/入口/workgroup 元数据；编译器
  纯函数推导 `RgComputeExecutionDesc` + checker 双向覆盖与正反锚；用推导结果与 P4-A 手写臂
  对拍（pass 名称/序、附件、边序与 usage/load/store、workgroup、sizeFrom、anchor、相位槽、
  两枚图哈希逐位相同）。仍走旧运行期路径与旧手写臂，交付默认不变。
- **P4-B2（执行 + Lua 收回）**：通用节点体 + 自动 shader object/槽解析 + 反射 push 写入；
  与旧运行期双轨对拍（图哈希/附件表逐位、梯度夹具 `bitwise=True`、oracle/A0/A1 全绿）；
  绿后删旧手写反向代码、stage 分支、Lua recipe 调用与开关；复跑全套验收。
- **验收命令**：`just reflect` 幂等、`just lua-graph-api-check`/`lua-roles-check`、`just build`、
  `just test` 两轮一致、`just checks --strict`、`just gates` 六步、`just smoke --aa fsr`、
  `just fsr-own-oracle-gpu`、`just fsr-own-fp16-check`、`just upscale-grad-check`、四个
  `training_*_grad_check.py`、`just sensitivity-check`；交付默认逐位不变、零训练节点/附件。
- **风险闸门**：反射拿不到 `numthreads` 或 push 字段名不统一 → 先扩反射或收敛 shader push
  字段到规范契约，**不加临时 C++ 别名/槽表**；融合 shader 内部无法表达逐 op 数据流 → 明确走
  `autogradFunction` 模式，只推图级反向；双轨有任何哈希/数值不一致 → 停下归因，不放宽容差、
  不保留回落臂冒充完成。

### P4-B1 落地结果（2027-01-01）

- **反射执行元数据**（同一次 `compute-push` 遍历，`just reflect` 幂等）：新增
  `kdx/generated/compute_exec_metadata_generated.cppm` + `compute_exec_metadata.json` 与模板
  `tools/templates/compute_exec_metadata_cppm.inja`，覆盖 71 枚 shader（66 compute + 5
  raygeneration）的 `entry`/`stage`/`threadGroup` 三轴/`pushStruct`/push 字段表
  `{name,offset,size,typeKind,padding}`（402 字段，训练反向 5 枚共 35 字段）；扩
  `tools/slang_reflect.cppm` 的 `queryEntryPoint`（`getComputeThreadGroupSize`），compute
  stage 反射不到非零三轴直接 `[FAIL]`，raygeneration 显式 `hasThreadGroup=false`。
- **规范帧常量上下文**：新增 `kdx/base/upscale_push_context.cppm`（`@recipe-data` 标记区），
  字段名/typeKind 与 `UpscaleConstants` 经 `offsetof`/`decltype` 编译期绑死；
  `resolveUpscalePushFieldSource` 只认 `width`/`height` → dispatch 尺寸、其余精确同名+类型
  一致；无别名表，训练反向 35 字段全部落到规范上下文。
- **PyTorch 式声明形状**：`MathRecipeBinding` → `MathRecipePort`（`shaderBinding`/`role` 封闭
  词表/`externalSlot`/`samplerRole`/`phaseRole`/`phaseGroup`/`source`）+ `MathRecipeOp`
  归属；退场字段 = `workgroup` / `adjointSizeFrom` / `adjointAnchorPass` /
  `prerequisitePassStates` / 反向边表 / 游离边界/梯度/参数清单；新增 `mode` 与
  `primaryOutputBinding`，`adjointPassState` 归入 `MathRecipeAdjoint`。5 条 catalog 全部迁移，
  shader binding 与 `compute_bindings_generated` 双向恰好覆盖（相位对算覆盖一个 binding）。
- **kdxscene 纯值编译器**：新增 `kdx/scene/math_recipe_compiler.cppm` + `:impl` + `:graph` +
  `:plan`（零设备、无按 recipe id/pass state/shader 名特判）：端口生产/消费 DAG 逆拓扑
  （`rcas → accum → accum_lr → instability → reactivity`）、反射序 binding 表（号由
  `compute_bindings_generated` 解析、角色=图附件/相位对/外部槽/参数缓冲/采样器）、push 字段
  来源表、反射 workgroup、primary output → sizeFrom、`upscaleParitySlots` 单源相位奇偶选择、
  派生前置；失败返回结构化 `MathRecipeCompileRefusal` 并清空半成品。
  `lua_graph_plan_builder_recipe.cppm` 变薄为把 `RgComputeExecutionDesc` 翻成既有 builder 原语。
- **checker**：`rules_math_view.py` 解析新声明形状 + 反射执行元数据 + compute_bindings +
  push 规范上下文（41 条正反锚：缺 binding/多余 binding/重复覆盖/未知 push 字段/类型不符/
  缺主输出/workgroup 漂移/成环/反射或上下文读不到）；读数 `5 条 recipe / op 引用 28 / 视图 43
  （动态 1） / 边界 24（锚 22） / 梯度行 42 / 参数 6 / push 字段 35 / 入口 5 / workgroup 5`；
  `docs/风格检查规则.md §30` 与 `docs/近期实测数据.md §17` 同步。
- **双轨与验收**：缺省手写臂 + 5 单开关 + 全开共 6 臂均 `activeGraphHash=1569fc17e1b16854` /
  `attachmentTableHash=adaade30ccafc31f`，pass 名/顺序、附件、边序/usage/load/store、
  workgroup/sizeFrom/anchor 逐项一致；`just test` 两轮一致 2726 例 / 461646 断言；`just gates`
  六步全绿；`just smoke --aa fsr` PASS（errors=0）；`lua-graph-api-check`/`lua-roles-check` rc=0；
  `just reflect` 二次生成物逐字节一致。本轮零运行期/shader 数学改动，未重跑 GPU 梯度夹具。
- **未决**：`mode=composed` 枚举/校验已就位但真实 recipe 全为 `autogradFunction`（未演练逐 op
  数据流）；反向段锚点仍由 `mathRecipeAdjointAnchorPass()` 单处返回 `kTonemapState`（P4-B2 可
  收进训练段模块锚点）；5 枚 `rt_gt.*` raygeneration 在反射元数据里显式 `hasThreadGroup=false`。

### P4-B2 落地结果（2027-01-01）

- **通用执行节点体**（`kdx/frame/training_pass_shaders.cppm`）：新增 `RecipeBackwardBody`
  （实现 `ComputePassBody`，`ownsDispatch()==false`），纯按 `RgComputeExecutionDesc` 驱动：
  - 构造期按 binding 表逐条解析槽（graphAttachment → RT 缓存 sampled/storage；paramBuffer →
    runtime 参数缓冲读槽；phasePair → even/odd 两物理视图；externalSlot → exposure/
    reactivityMask 固定槽；sampler → linearClamp），按相位建 1~2 套混合 `makeMappedCompute`
    shader object；缺槽/缺角色/缺上下文 = 构造期点名 throw；
  - 逐帧按 `UpscaleFrameParityState::isOddFrame` 选相位 shader；按反射 `{name,offset,size,
    typeKind,sourceKind,sourceKey,frameOffset}` 把 push 字段写进零初始化对齐字节缓冲
    （`width`/`height` 取本次 dispatch `sizeExtent`，其余按 `frameOffset` 从
    `UpscaleFrameParityState::constants` 取规范字段字节），校验类型/边界硬拒绝；
    `vkCmdPushDataEXT` + 执行器算好的 `groups` dispatch；不发图属 barrier/layout；
  - 共享 extent 副作用改为描述字段驱动：`primaryExtentBase=swapchain` 更新
    `lastOutputExtent`、`render` 更新 `lastRenderExtent`，无 pass 名特判；
  - 构造期 `registerRecipeBackwardBodies` 从编译图构 `MathRecipeGraphView` →
    `compileMathRecipeBackwardPlanForGraphView` → 对图内存在反向 pass 登记通用体
    （条目名 = passState）；编译失败/缺槽缺 descriptor = 构造期抛。
- **纯值 push 计划/打包**：新增 `kdx/scene/math_recipe_compiler_push.cppm`
  （`validateRecipePushPlan` / `packRecipePushBytes`：类型不符/未知来源/越界/坏缓冲拒绝，
  先清零含 padding）；`RgComputeExecutionDesc` 补 `pushSize` / `primaryExtentBase` / 字段
  `frameOffset`。`math_view.cppm` 收拢 recipe 声明类型/角色与 push 类型档（`math_recipe` 与
  反射 metadata 复用同一份）；`shader.cppm` 把 `loadShaderSpv` 实现移入 `shader:compute`
  压 import 闭包（`training_pass_shaders` 58 / `training_pass_impl` 60，超预算 0）。
- **删旧手写路径（不留回落）**：`training_pass_impl.cppm` 删 5 条反向 pass 的
  `TrainingPassBody::Stage` 分支与手拼 push（保留 upload/loss/reduce/dparams/temporal dloss，
  时域 prev-out 三 pass 不动）；`training_pass_runtime.cppm` 删 5 条反向专属手抄槽/数组/5 条
  反向 shader object 字段（保留 buffer/采样器/参数缓冲读槽与专用 pass 槽，新增
  `paramBufferReady`）；`training_pass_shaders.cppm` 删 5 条反向硬编码 binding 行/数组。
- **Lua 收回 + API 退役**：`upscale_train_plan.lua` 删 5 个 `emit*Handwritten` 参考臂与 5 个
  `*_recipe` 开关，原位置改一次 `g:materialize_recipe_adjoints()`；`upscale.train` nodeParams
  删 5 个 boolean；Lua API 删 `materialize_recipe_adjoint(RecipeId)` / `RecipeId` /
  `rg.recipe.*` / `graphPlanRecipeIds` / `NamedRecipeId` / `mathRecipeIdVocabulary`，换
  `materialize_recipe_adjoints()`；`just lua-graph-api` 重生成绑定/stub/meta。
- **读数**：唯一生产路径图哈希 `activeGraphHash=1569fc17e1b16854` /
  `attachmentTableHash=adaade30ccafc31f`（与 P3/P4-A 手写臂逐位一致）；默认交付图零训练节点；
  `just test` 两轮一致 2725 例 / 455172 断言；`just gates` 六步全绿；`just smoke --aa fsr` PASS；
  `just upscale-grad-check` 38/38 + chain 6/6；`just fsr-own-oracle-gpu` 15 组 + 反向锚 17/17；
  `just fsr-own-fp16-check` 15 组（差异附件 18/711）；`training_rcas/accum/lowres/instability`
  四个梯度夹具 rc=0 且 `bitwise=True`；`sensitivity` / `loss` / `temporal_loss` / `optimizer` /
  `temporal_warp_adjoint` / `sequence` 夹具 rc=0；详情 `docs/近期实测数据.md §18`。
  注：GPU 夹具跑在最终清理（仅删未被运行期调用的旧词表 API/注释/补测试）前的同一运行期代码，
  最终树 `just gates` 与 smoke 复跑全绿。
- **未决**：`training_pass:shaders` 兼领保留 shader 烘焙与通用反向体（职责相邻合并，闭包 58）；
  `composed` 模式仍未真实演练（5 条均 `autogradFunction`）；P4-C（`training_*_adjoint` 纯数学
  归 op `adjoint_entry`、historyDetach 显式边策略、loss/reduction op 保留）未开工。

### P4-C1 落地结果（2027-01-02）

- **op 级 `adjointEntry` 登记**：`DiffMode` 追加 `autoBwdThinWrapper = 3`（保留
  autoBwd=0 / manualAdjoint=1 / nonDiff=2）；`autoBwdThinWrapper ⇔ adjointEntry 非空` 在
  C++ 校验器、反射工具与 Python checker 三处同口径；`math_ops_schema.lua` 4 条登记
  （`upscaleRcasFilterColors → trainingRcasFilter`、
  `upscaleLumaInstabilityWeightedFactor → trainingInstabilityWeightedReplay`、
  `upscaleReactiveShadingChange` / `upscaleUpdateAccumulationPure → trainingReactivityReplay`，
  多 op 共享薄包装合法）；accum 13 条 ops 保持 `autoBwd` 空（`trainingAccumReplay` 是 pass 级
  重放薄包装，归 recipe 级）；accum_lr 保持 recipe 级 `manualEntry` / `main`；`just reflect`
  重生成 `kdx/generated/math_ops.json`。未改 shader，薄包装仍住各自入口单元（Slang
  2026.16 imported `bwd_diff` 约束）。
- **`historyDetach` 显式边策略**：`RecipeEdgePolicy { normal, historyDetach }` +
  `MathRecipePort.edgePolicy`；`historyDetach` 只允许 graphView + input + sampleRead + image +
  catalogView 相位对、两端策略一致；3 对历史读端口共 6 条边标
  `historyDetach`（accum `g_historyInternal`、instability `g_lumaHistorySrv`、reactivity
  `g_accumulationSrv`），新增 `instability.history_detach` / `reactivity.history_detach` 两条
  BoundaryOpSpec（`accum.history_detach` 保留，注册表 24 条）；`RgRecipeEdgeDesc.edgePolicy`
  由编译器从端口拷贝，materializer/运行期不消费（K=1 行为不变；为后续 K>1 留切点，不实现
  K>1）。不标 rcas `g_rcasInput`（同帧可微）、instability `g_currentLuma`（当前帧 luma）、
  `new_locks`（无端口，注释标未来 K>1/alpha 挂载点）。7 枚历史资源的图级判定保留。
- **loss/reduction 声明保留**：新增 `MathReductionOpSpec` / role 封闭词表
  （loss/lossReduce/dparamsReduce）与校验器；catalog 增 `@recipe-data` 段 `lossReductionOps`
  登记 `training_loss` / `training_loss_reduce` / `training_dparams_reduce`（passState 取契约
  常量、sourceAnchor 逐字命中源码、note 写固定顺序归约语义）；不重写专用节点体/不新增 recipe。
- **checker 读数**：5 条 recipe / op 引用 28 / 视图 43（动态 1） / 边界 26（锚 24） / 梯度行
  42 / 参数 6 / push 字段 35 / 入口 5 / workgroup 5 / loss/reduction 3；`_MATH_OPS_ANCHORS`
  22、`_RECIPE_ANCHORS` 56（薄包装匹配/不匹配/孤儿、historyDetach 双向/两端/误用、
  lossReductionOps 未知 passState/锚漂/读不到/重复/空表/缺标记区）；`docs/风格检查规则.md
  §30` 与 `docs/近期实测数据.md §19` 同步。
- **验证**：零 shader/运行期/图结构变化；图哈希保持 `1569fc17e1b16854` / `adaade30ccafc31f`；
  `just reflect` 二次幂等；`just test` 两轮一致 2725 例 / 455348 断言；`just checks --strict`
  与 `just gates` 六步全绿；`just smoke --aa fsr` PASS；`just upscale-grad-check` 38/38 +
  chain 6/6；四个 `training_*_grad_check.py` rc=0 且 `bitwise=True`；`just fsr-own-oracle-gpu`
  15 组 + 反向锚 17/17；`just fsr-own-fp16-check` 15 组；`just sensitivity-check` PASS。
- **未决**：`finiteOrZero` 4 份拷贝抽取到共享数学（C2）未做（唯一碰 shader 源、需 SPIR-V 重编
  与全套 GPU 重证，独立评估）；`composed` 模式仍未真实演练；K>1 history adjoint 只留策略切点
  不实现。

## 阶段 5：复用边界（后续，别现在做）

- 候选消费者按阶段 2 报告的高杠杆排序：TAA/RTGI 降噪、GTAO/SSGI（现有 *_math.cppm 镜像）、
  PCSS/EVSSM 阈值、水/VFX 参数；每次只迁一个 pass，看收益再继续。
- 小 tensor/CNN 扩展只通过 op 注册表 + 边界适配器接入，不另造存储/张量层。
- 收口时按 kdx-doc-placement 把规范落成独立的数学视图规范文档（或并入现有规范），保留
  可微用途/固定梯度/边界口径；计划文档退场/转规范照生命周期规则执行。

### P5-1 落地结果（2027-01-02）

- **范围**：GTAO trace 非可导纯数学接入 math_view 声明/反射/checker + CPU↔shader 双源锚；
  零 shader 源改动、零运行期/图/Lua 改动、默认画面与图哈希不变。
- **mirror 双源锚字段**：`math_ops_schema.lua` 可选成对 `mirrorModule`/`mirrorAnchor`
  （要么都空、要么都非空；只填一半 = 反射工具/checker 双向 FAIL）；`mirrorModule` 仓库
  相对路径，`mirrorAnchor` 必须逐字唯一存在于 mirror 源（与 `sourceAnchor` 同口径）。
  JSON 产物只在非空时落地两键（既有 27 条逐字节不变）；非可导 op 复用 `diff="nonDiff"`、
  `adjointEntry=""`，不新增 DiffMode。
- **GTAO 登记**（27→29 条）：`gtaoIntegrateArc` / `gtaoFalloff`（passState `gtao_trace`，
  sourceModule `kdx/shaders/gtao_trace.comp.slang`，mirrorModule `kdx/base/gtao_math.cppm`；
  反射签名/源锚/镜像锚唯一）；`gtaoSliceDirection` 是 CPU-only（shader 内联 slice 角公式），
  不登记。

- **checker / 测试**：`rules_math_view.py` 增 mirror 成对约束/归一空串对账/镜像锚读不到
  =error、0 次或多次=warning、读数加「镜像锚」；`_MATH_OPS_ANCHORS` 22→28、`_RECIPE_ANCHORS`
  56→57（nonDiff 未进 recipe 不误报孤儿）；`tests/test_gtao.cppm` 增语义侧双源锚用例。
  读数 `mathOps 清单: 29 条 / 源码锚 29 / 镜像锚 2 / 字段对账 492`；`MathRecipe 对账` 不变。
- **验证**：`just reflect` 三次幂等（既有 27 条零改动，仅追加 2 条）；`just test` 两轮 2726 例 /
  455370 断言；`just checks --strict` rc=0；`just gates` 六步全绿；`lua-graph-api-check` /
  `lua-roles-check` rc=0；`just smoke --aa fsr` PASS；`just upscale-grad-check` 38/38 + chain 6/6；
  `just fsr-own-oracle-gpu` 15 组 + 反向锚 17/17。详见 `docs/近期实测数据.md §20`。
- **未决**：`gtaoSliceDirection` CPU-only 残留（shader 将来抽同名函数再登记）；GTAO 暂无
  MathRecipe；阶段 5 后续消费者（SSGI/PCSS/EVSSM/水/VFX）按收益逐 pass 迁；规范文档收口待定。

### P5-2 落地结果（2027-01-02）

- **范围**：SSGI 三枚 shader（`ssgi_trace` / `ssgi_temporal` / `ssgi_spatial`）与
  `kdx/base/ssgi_math.cppm` 的 CPU↔shader 双源纯数学接入 mathOps 声明/反射/checker +
  双源镜像锚；零 shader 源/运行期/图/Lua 改动，图哈希与默认画面不变。
- **7 条 `nonDiff` op（29→36）**：`ssgiCosineHemisphere`、`ssgiThicknessHit`、
  `ssgiMaxRayDistance`、`ssgiTemporalAzimuthOffset`（passState `ssgi_trace`）；
  `ssgiTemporalTapWeight`、`ssgiClampHistory`（`ssgi_temporal`）；`ssgiSpatialEdgeWeight`
  （`ssgi_spatial`）；全部 `adjointEntry=""`、`mirrorModule=kdx/base/ssgi_math.cppm`、
  sourceAnchor/mirrorAnchor 逐字唯一、反射签名/参数类型实测对齐（`uint`→`uint32_t`、
  CPU `glm::vec3` 参数与 shader `float3` 各自取实签名）。
- **不登记（不硬凑）**：CPU-only `ssgiThickness` / `ssgiTemporalPhase` /
  `ssgiTemporalAccumulate`；shader-only `ssgiSpatialTapKernel` / `ssgiHashU32` /
  `ssgiRaySeed` / `ssgiOrthonormalBasis` / `ssgiFallbackRadiance` / `ssgiMarchHiZ`。
- **checker / 测试**：P5-1 的逐 op mirror 规则天然通用（规则语义零改动）；读数
  `mathOps 清单: 36 条 / 源码锚 36 / 镜像锚 9 / 字段对账 608`；`tests/test_ssgi.cppm` /
  `tests/test_ssgi_temporal.cppm` 各加 1 例语义侧双源锚 + `math_ops.json` 结构断言（9 个残留
  不登记）；`just reflect` 三次幂等（既有 29 条逐字节不变）。
- **验证**：`just test` 两轮 2728 例 / 455625 断言；`just checks --strict` rc=0；`just gates`
  六步全绿；`lua-graph-api-check` / `lua-roles-check` rc=0；`just smoke --aa fsr` PASS；
  `just upscale-grad-check` 38/38 + chain 6/6；`just fsr-own-oracle-gpu` 15 组 + 反向锚 17/17。
  详见 `docs/近期实测数据.md §21`。
- **未决**：上述 CPU-only/shader-only 残留不登记，未来 shader 抽同名函数可再补；SSGI 暂无
  MathRecipe；阶段 5 后续消费者待选。

## 跨阶段红线与风险

**不碰**：RenderGraph 的 barrier/layout/usage 所有权、交付默认 `aa=*`、前向表达式与操作数序、
vcpkg/Slang 版本 pin、旁边 session 正在改的文件；dev-only 模式不进交付库（保持
EXCLUDE_FROM_ALL/门关零构造）。

**不做**：统一 tensor/存储、eager/动态图、任意 Python 控流、per-op dispatch、全仓纯数学镜像迁移。

| 风险 | 对策 / 闸门 |
|---|---|
| Slang 自由函数反射未知 | 阶段 1 先 spike；退路 = C++ 声明表 + sourceAnchor 对账 + `tools/upscale_grad_check.py` 编译/梯度门；限制写进规范 |
| 声明层与 Slang 源码双源漂移 | sourceAnchor + rules_reflection 风格正反锚 + 生成 manifest 强制对账（新增/变更硬门，存量只减基线）；规则失效必须出声 |
| 反向生成与手写不等价 | 阶段 3 双轨对拍：结构/确定性硬一致，浮点预算内 + raw FD 原预算内；旧实现留到证明后再删 |
| 生成节点绕开图所有权 / 债-240 | 已拍板（2027-01-01）：图源统一到 Lua plan（`plan base` / `plan stylized` / `plan render`）；recipe 只做数学/邻接声明，节点经 Lua `GraphPlan` materializer 产 `RgEditOp` 交 `applyFeaturePlan`，不新造图装配；运行期语义组合/重编译走既有 trial/commit/recompile 链 |
| 图源迁 Lua 后丢失运行期特效组合/重编译 | P1 硬约束：base/stylized/feature plan 每次 `assembleGraph` 安全点按当前状态重求值；失败保留旧图；新增特效开关/组合次序/场景切换/`backprop` 切换反锚；不要求脚本文件热替换（属 Lua 脚本/工具通道，不在本通道）；未过不推进 P3 |
| 结构性零梯度误判 | recipe/注册表显式语义声明 + 图可达性 + 夹具实测三方交叉；报告分原因，不猜 |
| 维护税上升（多一套 schema/checks） | 声明层只声明不复制数值；检查只给新增/变更上硬门；既有表只减基线（rules_layers 风格） |
| 收益不足 | 阶段 2 报告是决策门：归因读数不能证明阶段 3 值得做就停在声明层 + 报告 |
| 工期低估 | 每阶段先定可复现读数与退出闸门；不为赶进度放宽 raw FD 容差或跳过正反锚 |

## 开工前置（阶段 0 之前）

1. 完成 `docs/上采样可微训练_plan.md` 阶段 3B 收尾（pass6 adjoint、反向完备性、K=1 优化器闭环）
   与阶段 4（TBPTT、正式时域 loss、首次自动调参），按阶段 0 冻结基线。
2. 阶段 1 先跑 Slang 自由函数反射 spike，结果决定 schema 形态与退路。
3. ~~阶段 3 前做架构裁决：生成的反向节点走哪条现有 plan 通路（债-240）~~ —— **2027-01-01 已拍板**：
   图源统一到 Lua plan（含 `plan base` / `plan stylized` / `plan render`），生成节点经既有
   Lua `GraphPlan` 通路落图；运行期特效语义组合/图重编译（不要求脚本源热替换）与图级
   `backprop` 单开关为硬约束（见阶段 3）。
