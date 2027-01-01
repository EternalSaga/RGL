# 数学视图与反向生成计划（先遣方案 · 开工中）

> **状态**：2027-01-01 更新——`docs/上采样可微训练_plan.md` 阶段 4 已收口（TBPTT 离线验证/
> 序列训练器/首次自动调参/候选回灌）；**阶段 1（Math View 声明层）已落地**（见阶段 1
> 「落地结果」，`just reflect` + `just checks --strict` + `just gates` 六步绿）；**阶段 2
> （敏感度 / 归因报告 dev-only）已落地**（见阶段 2「落地结果」：真 GPU 夹具
> `just sensitivity-check` 绿、结构性零清单 + 正反锚 + 两跑确定性齐）；**下一阶段 = 阶段 3**
> （先解债-240 的 plan 通路裁决 + 扩充 mathOps schema 到 recipe 需要的 op 面，再动 recipe
> 反向生成试点）。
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
   `render_graph` 编译和执行，barrier/layout/usage 所有权不动；前向/训练图 plan 的 owner
   仍归现有 Lua plan 路线。**阶段 3 开工前必须拍板**「生成的反向节点经哪条现有 plan 通路落图」
   ——这正是台账 **债-240**（内置图 C++ vs Lua 所有权）的范围，不能绕过它新造第三套图装配。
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

## 阶段 3：反向图生成试点（单 pass，选 pass 7 或 rcas）

- 声明层加 **pass 级 MathRecipe**：每个 pass 的纯数学 op 序列 + 边界适配器（值绑定到
  附件/参数/常量），仍按现有 pass 为一个 dispatch 单元（op 是 pass 内 IR）。
- 反向由 recipe 反向拓扑生成图节点：
  - 自动 op 走 `bwd_diff` 薄包装（尊重系统/仓内 slang pin 约束；跨模块薄包装模式照
    `training_rcas_adjoint.comp.slang` / `training_accum_adjoint.comp.slang` 先例）；
  - 特殊 op 挂 `manual(adjointEntry)`（rcas 近似倒数导数、pass7 LR gather 转置、固定顺序
    归约、STE/stop-grad 边界）；
  - 生成的节点仍落 `render_graph`，barrier/布局/附件照旧由图发（不私发屏障）。
- **架构前置裁决**：生成节点经哪条现有 plan 通路落图（Lua plan owner 不变 / recipe 侧只提供
  数学与邻接声明，节点的 plan ops 由现有 Lua plan 或由 recipe 生成的显式 plan 数据供给）；
  先解债-240 再动工，不新造第三套图构造/执行路径。
- 双轨对拍：先保留旧手写 adjoint：
  - 结构/边/附件/两跑确定性硬一致；
  - 新旧逐附件/梯度按 §0.4 预算比对（能逐位处逐位，其余在 abs/rel 预算内）；
  - 对 raw GPU FD 误差在原夹具预算内；梯度报告一致；
  - 通过后再移除该 pass 的手写反向。
- 风险闸门：若 manual 挂钩或边界适配不顺/成本超预期，**停在这一步 re-align**，不回退声明层
  与报告成果。
- 估计：1–2 天（试点风险最大；实际可能更长）。

## 阶段 4：8 pass 全量 + 训练图收编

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

## 阶段 5：复用边界（后续，别现在做）

- 候选消费者按阶段 2 报告的高杠杆排序：TAA/RTGI 降噪、GTAO/SSGI（现有 *_math.cppm 镜像）、
  PCSS/EVSSM 阈值、水/VFX 参数；每次只迁一个 pass，看收益再继续。
- 小 tensor/CNN 扩展只通过 op 注册表 + 边界适配器接入，不另造存储/张量层。
- 收口时按 kdx-doc-placement 把规范落成独立的数学视图规范文档（或并入现有规范），保留
  可微用途/固定梯度/边界口径；计划文档退场/转规范照生命周期规则执行。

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
| 生成节点绕开图所有权 / 债-240 | 阶段 3 前先拍板 plan 通路；Math View 只做数学声明与生成源，图仍由现有 plan/render_graph 装配 |
| 结构性零梯度误判 | recipe/注册表显式语义声明 + 图可达性 + 夹具实测三方交叉；报告分原因，不猜 |
| 维护税上升（多一套 schema/checks） | 声明层只声明不复制数值；检查只给新增/变更上硬门；既有表只减基线（rules_layers 风格） |
| 收益不足 | 阶段 2 报告是决策门：归因读数不能证明阶段 3 值得做就停在声明层 + 报告 |
| 工期低估 | 每阶段先定可复现读数与退出闸门；不为赶进度放宽 raw FD 容差或跳过正反锚 |

## 开工前置（阶段 0 之前）

1. 完成 `docs/上采样可微训练_plan.md` 阶段 3B 收尾（pass6 adjoint、反向完备性、K=1 优化器闭环）
   与阶段 4（TBPTT、正式时域 loss、首次自动调参），按阶段 0 冻结基线。
2. 阶段 1 先跑 Slang 自由函数反射 spike，结果决定 schema 形态与退路。
3. 阶段 3 前做架构裁决：生成的反向节点走哪条现有 plan 通路（债-240），拍板后再动 recipe
   生成，不先写两套。
