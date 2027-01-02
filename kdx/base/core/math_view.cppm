module;
// This file is part of the Knodax math view declaration layer.
//
// math_view —— 数学视图声明层的**纯类型 + 校验器**（kdxbase，零设备、零 Vulkan/Slang 依赖）。
//
// ## 为什么单独一个模块（拆的判据 = 职责边界，不是文件余量）
//
// Image 与 Buffer 在 Vulkan 第一性上是两种物理资源：Image 有硬件不透明 tiling、固定
// HWC（1/2/4 通道）、编码格式、mip、sampler 与 history；Buffer 只有反射 struct / 标量 /
// 2D 展平定点累加三种形态。本模块把「谁是一条可微计算图的边、它的通道语义与伴随策略
// 是什么、哪些非可导点必须显式声明为 BoundaryOp」收成单一声明来源，不造伪统一的
// Strided Tensor 存储层，也不复制运行期 VkImage / 描述符槽。前向/反向节点仍经
// render_graph 编译与执行（本模块不是第二个图 owner）。
//
// ## 分层
//
// 本文件（接口 BMI）只留纯值类型 + 校验器声明；校验器实现与格式名推导住实现分区
// `math_view:impl`（math_view_impl.cppm，与接口同登记 FILE_SET；接口瘦身判据 = 函数体
// 不让每个 importer 重新付 BMI 成本）。`ExtentSpec` 住 kdxbase 供 kdxscene 向下消费。
//
// ## 契约
//
// 判据 = tests/test_math_view.cppm（ExtentSpec 16B 平凡可复制 static_assert + formatNameFor
// 正反例 + 六个校验器正反锚 + 变异红线 M1..M10）。阶段 1 第 1 小步落本类型层；gbuffer /
// upscale / training 声明表已落 kdx/scene/math/math_view_catalog.cppm（training 表在实现分区
// math_view_catalog_training.cppm）；Slang 自由函数反射 spike 是后续步骤，见
// docs/数学视图_规范.md §2 与 §3。

export module math_view;

import kdxstd;

namespace Knodax {

/** 逻辑空间尺寸的类型档（render / swapchain / fixed）。 */
export enum class ExtentKind : uint8_t { render = 0, swapchain = 1, fixed = 2 };

/**
 * 逻辑空间尺寸（16B 平凡可复制；同时作为 lua_cpp FFI Aggregate 值类型）。
 * fixed 档用 width/height 且 scale 恒 1.0f；render/swapchain 档 width/height 恒 0
 * 且 scale>0 且有限（如 0.5f）。
 */
export struct ExtentSpec {
	uint32_t width = 0;  ///< fixed 档有效；render/swapchain 档为 0
	uint32_t height = 0;  ///< fixed 档有效；render/swapchain 档为 0
	float scale = 1.0f;  ///< render/swapchain 档缩放系数；fixed 档恒 1.0f
	ExtentKind kind = ExtentKind::render;  ///< 尺寸来源档
	uint8_t padding[3]{};  ///< 对齐填充（16B 布局；不进任何语义）
};

static_assert(sizeof(ExtentSpec) == 16 && std::is_trivially_copyable_v<ExtentSpec>,
	"ExtentSpec 必须是 16B 平凡可复制（lua_cpp Aggregate 值类型契约）");

/**
 * 数学视图逻辑视图的强类型句柄（阶段 3 P2；`Scalar<ViewSpecId>`）。
 * 数值 = `math_view_catalog` 单源表的门牌（Image 与 Buffer 两段不重叠；非法值由
 * materializer 拒绝），不在这里重复视图名字符串（词表由 catalog 现取派生到 Lua prelude）。
 */
export enum class ViewSpecId : uint32_t {};

/**
 * pass 级数学 recipe 的目录门牌（`math_recipe_catalog` 单源表；`Scalar<RecipeId>`）。
 * 与 `ViewSpecId` 同型但数值空间独立（1 起编号；非法值由 materializer 结构化拒绝）。
 * 住 math_view 而不住 math_recipe：`lua_graph_plan_builder` 主接口只 import math_view，
 * 把 recipe 类型模块留在实现分区，避免主接口 import 闭包增长。
 */
export enum class RecipeId : uint32_t {};

/** 物理标量编码（直接决定硬件量化/编解码 BoundaryOp，并单源推导格式名）。 */
export enum class StorageEncoding : uint8_t {
	f32 = 0,
	f16 = 1,
	unorm8 = 2,
	snorm16 = 3,
	unorm16 = 4,
	srgb8 = 5,
	u32 = 6,
	d32f = 7,
	d16unorm = 8,
	s32 = 9,  ///< 有符号 int32（Buffer scalar/linearGrid 档，如 TrainingAccumCell；非图像格式）
};

/** 逻辑通道语义（区分连续可微向量/流形与强制不可微通道）。 */
export enum class ChannelSemantic : uint8_t {
	radianceRgb = 0,  ///< 线性 HDR 辐射度（连续可微）
	albedo = 1,  ///< [0,1] 反射率（sRGB 存时带编解码导数）
	position3d = 2,  ///< 空间坐标（连续可微）
	normalOct2d = 3,  ///< 2 通道八面体编码的 3D 单位法向（流形约束）
	velocity2d = 4,  ///< 屏幕/UV 运动矢量（参与 warp 采样坐标导数）
	depth = 5,  ///< 深度标量
	scalarUnit = 6,  ///< [0,1] 遮罩/权重/粗糙度/金属度/luma（写回带 clamp STE）
	auxiliary = 7,  ///< 帧信息/LUT/曝光/loss 读数等控制/常量辅助数据（强制 nonDiff）
	discreteId = 8,  ///< objectIndex / bitmask / reservoir（强制 nonDiff）
	unused = 9,  ///< 硬件对齐空槽（如 rgba16f 的 .a；强制 nonDiff）
};

/** 伴随（梯度）视图派生策略（解决 primal=fp16/unorm8 而 grad=fp32/定点缓冲的不对称）。 */
export enum class AdjointPolicy : uint8_t {
	nonDiff = 0,  ///< 不派生梯度视图（含不可微或已是梯度/读数终端）
	same = 1,  ///< 与 primal 同精度同形态（可用于 Image 或 Buffer）
	promoteF32 = 2,  ///< 升格为同逻辑域 f32 Image
	fixedPointBuffer = 3,  ///< 确定性 scatter 累加缓冲（如 prev_out_dgrad_accum）
};

/**
 * HWC 物理容器内的一段连续通道切片（如 position 的 .xyz 与 .w 分槽声明）。
 * differentiable 默认 false（避免默认构造出「空槽 + 可微」的非法组合）；仅连续可微
 * 语义可为 true，auxiliary / discreteId / unused 恒 false（校验器与单测均判）。
 */
export struct ChannelSlice {
	uint8_t laneOffset = 0;  ///< 起始分量 0..3
	uint8_t laneCount = 0;  ///< 0 = 未用槽；1..4
	ChannelSemantic semantic = ChannelSemantic::unused;  ///< 通道语义
	bool differentiable = false;  ///< 该切片是否参与自动微分（非连续/辅助语义恒 false）
};

/** Image 视图声明（只服务 Image；不复制运行期 VkImage / 描述符槽）。 */
export struct ImageViewSpec {
	std::string_view name;  ///< 与图附件名同源
	ExtentSpec extent{};  ///< 符号尺寸
	uint8_t mipLevels = 1;  ///< mip 层数（≥1）
	bool history = false;  ///< 跨帧历史（对接 TBPTT 边）
	StorageEncoding encoding = StorageEncoding::f16;  ///< 物理编码
	uint8_t physicalChannels = 4;  ///< 1 / 2 / 4（HWC；与 encoding 单源推导格式）
	std::array<ChannelSlice, 4> slices{};  ///< 通道切片（按偏移有序，空槽只在尾部）
	AdjointPolicy adjoint = AdjointPolicy::promoteF32;  ///< 伴随视图派生策略
};

/** Buffer 视图声明（只服务 Buffer；不硬套 ChannelSlice）。 */
export enum class BufferViewKind : uint8_t {
	reflectStruct = 0,  ///< `just reflect` 反射结构体（如 UpscaleTrainableParams）
	scalar = 1,  ///< 单标量（如 training_loss_scalar）
	linearGrid = 2,  ///< 2D 展平中转/定点累加（仅经 BoundaryOp 与 Image 桥接）
};

/** 定点累加尺度来源（静态 double 装不下每帧动态尺度 S=2^30·B/n）。 */
export enum class FixedPointMode : uint8_t {
	none = 0,  ///< 非定点累加器
	staticScale = 1,  ///< 固定尺度：fixedPointScale>0 有限，anchor 空
	perFrameDynamic = 2,  ///< 每帧动态尺度：fixedPointScale==0，anchor 指向 shader 公式/源码锚
};

/** Buffer 视图声明（只服务 Buffer；不硬套 ChannelSlice）。 */
export struct BufferViewSpec {
	std::string_view name;  ///< 与图附件名同源
	BufferViewKind kind = BufferViewKind::reflectStruct;  ///< 三种物理形态
	std::string_view reflectSchema;  ///< reflectStruct 必填；linearGrid 逐单元为 struct 时也填；标量档可填 schema 名
	StorageEncoding elementEncoding = StorageEncoding::f32;  ///< scalar/linearGrid 档
	ExtentSpec gridExtent{};  ///< linearGrid 档逻辑尺寸
	FixedPointMode fixedPoint = FixedPointMode::none;  ///< 定点尺度来源
	double fixedPointScale = 0.0;  ///< staticScale 档 >0 且有限；其余档恒 0
	std::string_view fixedPointAnchor;  ///< perFrameDynamic 档必填（shader 公式/源码锚）
	bool resident = false;  ///< 是否常驻缓冲
	AdjointPolicy adjoint = AdjointPolicy::same;  ///< 伴随视图派生策略
};

/** 计算图边引用：在 Op 级别统一连 Image / Buffer / Param，不合并底层存储结构。 */
export enum class MathResourceKind : uint8_t { image = 0, buffer = 1, param = 2 };

/** 一条计算图边引用（kind 区分底层存储；viewName 指向声明表键）。 */
export struct MathEdgeRef {
	MathResourceKind kind = MathResourceKind::image;  ///< 资源种类
	std::string_view viewName;  ///< 指向 ImageViewSpec / BufferViewSpec / Param 声明
	uint8_t sliceMask = 0x0fu;  ///< image 档消费的子通道掩码（默认全切片）
};

/** 非可导点 / 硬件边界 / Buffer↔Image 桥接声明的种类。 */
export enum class BoundaryOpKind : uint8_t {
	imageSampleBilinear = 0,
	imageStoreQuant = 1,
	bufferToImageUnpack = 2,
	fixedPointScatterAccum = 3,
	historyDetach = 4,
	steClamp = 5,
	roundFloor = 6,
	bitCast = 7,
	branchFallback = 8,        ///< 离散分支回落（如 exposure 0 → 1.0）
	singularityGuard = 9,      ///< 定义域奇点导数归零（如 finiteOrZero）
	fixedOrderReduction = 10,  ///< 固定顺序归约（确定性语义；非可导）
};

/** 非可导点 / 硬件边界 / Buffer↔Image 桥接声明（唯一允许放 STE/stop-grad 的位置）。 */
export struct BoundaryOpSpec {
	std::string_view id;  ///< 边界 op 唯一名
	BoundaryOpKind kind = BoundaryOpKind::imageSampleBilinear;  ///< 边界种类
	std::string_view forwardBehavior;  ///< 前向行为（对账用）
	std::string_view backwardProxy;  ///< stopGrad / STE / bilinearTranspose / custom
	std::string_view sourceFile;  ///< 源码文件（仓库相对路径）
	std::string_view sourceAnchor;  ///< 源码中必须出现的唯一锚片段
};

/**
 * op 级求导方式（自动反向 / 手写伴随入口 / 不可微 / 薄包装入口）。
 *  · autoBwd：无独立入口，`bwd_diff` 直接调叶子；`adjointEntry` 必须空；
 *  · manualAdjoint：手写伴随入口；`adjointEntry` 必填；
 *  · nonDiff：不可微；`adjointEntry` 必须空；
 *  · autoBwdThinWrapper：该 op 的 `bwd_diff` 目标薄包装在伴随入口单元（静态薄包装
 *    `adjointEntry` 必填；同一薄包装可服务多个 op）。区别于 autoBwd（无独立入口）与
 *    manualAdjoint（手写伴随入口）。pass 级重放薄包装（如 trainingAccumReplay）归
 *    recipe 级，不登记为 op 入口。
 */
export enum class DiffMode : uint8_t {
	autoBwd = 0,
	manualAdjoint = 1,
	nonDiff = 2,
	autoBwdThinWrapper = 3,
};

/** 一条计算图 op 声明（保持 per-pass 一个 dispatch；op 只是 pass 内 IR）。 */
export struct MathOpSpec {
	std::string_view name;  ///< op 唯一名
	std::string_view passState;  ///< 归属 pass（保持 per-pass 一个 dispatch）
	std::string_view sourceModule;  ///< 源码模块（仓库相对路径）
	std::string_view entry;  ///< 入口函数名
	std::span<const MathEdgeRef> inputs;  ///< 输入边（非空）
	std::span<const MathEdgeRef> outputs;  ///< 输出边（非空）
	DiffMode diff = DiffMode::autoBwd;  ///< 求导方式
	std::string_view adjointEntry;  ///< manualAdjoint / autoBwdThinWrapper 档必填，其余档必须空
	std::span<const std::string_view> boundaryOpIds;  ///< 引用的 BoundaryOpSpec::id 清单
	std::string_view sourceAnchor;  ///< 源码中必须出现的唯一锚片段
};

/**
 * ExtentSpec 合法性：枚举值域合法；fixed 档 width/height>0 且 scale==1.0f；
 * render/swapchain 档 width==height==0 且 scale>0 且有限。
 * @param spec 待判尺寸
 * @return true = 合法
 */
export bool isValidExtentSpec(const ExtentSpec& spec);

/**
 * ChannelSlice 合法性：枚举值域合法；laneOffset<4、laneCount<=4；空槽（laneCount==0）
 * 必须 semantic==unused 且 differentiable==false；非空槽 laneOffset+laneCount<=physicalChannels；
 * auxiliary / discreteId / unused 恒 differentiable==false。
 * @param slice 待判切片
 * @param physicalChannels 物理容器通道数（1/2/4）
 * @return true = 合法
 */
export bool isValidChannelSlice(const ChannelSlice& slice, uint8_t physicalChannels);

/**
 * ImageViewSpec 合法性：name 非空、physicalChannels ∈ {1,2,4}、extent 合法、mipLevels>=1、
 * formatNameFor 非空、adjoint 枚举值域合法、slices 按偏移有序无重叠无空洞完整覆盖
 * [0, physicalChannels) 且空槽只在尾部、每片合法。`differentiable` 与 `adjoint` 两条轴独立
 * （梯度侧终端资源可有连续语义通道但不再派生二阶伴随，adjoint==nonDiff）。
 * @param spec 待判 Image 视图声明
 * @return true = 合法
 */
export bool isValidImageViewSpec(const ImageViewSpec& spec);

/**
 * BufferViewSpec 合法性：name 非空、枚举值域合法；reflectStruct 档 reflectSchema 非空且
 * fixedPoint==none/scale==0/anchor 空；linearGrid 档 gridExtent 合法且 fixedPoint 规则
 * （staticScale 需 scale>0 有限、anchor 空；perFrameDynamic 需 scale==0、anchor 非空；
 * none 需 scale==0、anchor 空）；scalar 档不要求 gridExtent。
 * @param spec 待判 Buffer 视图声明
 * @return true = 合法
 */
export bool isValidBufferViewSpec(const BufferViewSpec& spec);

/**
 * 单条 MathEdgeRef 合法性：kind 值域合法、viewName 非空、image 档 sliceMask!=0。
 * 供 MathOpSpec 与 MathRecipeBinding 校验器共用（单一判据面）。
 * @param edge 待判边引用
 * @return true = 合法
 */
export bool isValidMathEdgeRef(const MathEdgeRef& edge);

/**
 * BoundaryOpSpec 合法性：id/forwardBehavior/backwardProxy/sourceFile/sourceAnchor 均非空，
 * 且 kind 值域合法。
 * @param spec 待判边界 op 声明
 * @return true = 合法
 */
export bool isValidBoundaryOpSpec(const BoundaryOpSpec& spec);

/**
 * MathOpSpec 合法性：name/passState/sourceModule/entry/sourceAnchor 非空；diff==manualAdjoint
 * 或 diff==autoBwdThinWrapper ⇒ adjointEntry 非空、autoBwd/nonDiff 档 adjointEntry 必须空；
 * inputs 与 outputs 非空；每个 MathEdgeRef viewName 非空、kind 值域合法、kind==image 时
 * sliceMask!=0；boundaryOpIds 每项非空。
 * @param spec 待判 op 声明
 * @return true = 合法
 */
export bool isValidMathOpSpec(const MathOpSpec& spec);

/**
 * 由物理编码 + 通道数单源推导 Vulkan 风格格式名（如 rgba16_sfloat；与
 * kdx/scene/render_graph/render_graph_formats.cppm 词表命名对齐）。
 * @param encoding 物理标量编码
 * @param physicalChannels 物理通道数（1/2/4）
 * @return 格式名；不支持的组合返回空串
 */
export std::string_view formatNameFor(StorageEncoding encoding, uint8_t physicalChannels);

/** recipe 图边的使用档（materializer 映射到图 usage）。 */
export enum class RecipeEdgeUsage : uint8_t {
	sampleRead = 0,        ///< image sampleRead（load/store）
	storageRead = 1,       ///< buffer storageRead
	storageImageWrite = 2, ///< image storageImageWrite（load/store）
};

/** 图边方向（输入 / 输出；顺序 = materializer 画边顺序）。 */
export enum class RecipeEdgeDirection : uint8_t { input = 0, output = 1 };

/**
 * 相位别名成员标记：single = 非相位边；phaseA / phaseB 按**视图族**成对（`*_1` = phaseA、
 * `*_2` = phaseB），且同族的一对在绑定序里紧邻、同族前缀不得重复。静态图两相都画边，
 * 不允许只画单相；相位对共享同一个 `shaderBinding`（由编译器按相位选槽）。
 */
export enum class RecipeEdgePhase : uint8_t { single = 0, phaseA = 1, phaseB = 2 };

/**
 * 图边策略（显式边界标注，不是又一堆游离 recipe 清单）：
 *  · normal = 普通可微/普通读边；
 *  · historyDetach = 跨帧历史读（K=1 stop-grad；只用于 graphView + input + sampleRead +
 *    image 的相位对，相位对两端必须一致）。接口为后续 K>1 切好口，当前不实现 K>1。
 */
export enum class RecipeEdgePolicy : uint8_t { normal = 0, historyDetach = 1 };

/**
 * 端口的相位角色（相对 forward upscaler 的 ping-pong 相位槽）：
 *  · none = 非相位端口；
 *  · current = 读/写当前相位（如 rcas adjoint 读前向 rcas 实际输入相位）；
 *  · opposite = 读相反相位（如 accum adjoint 读上一帧 internal_upscaled 历史）。
 * 槽位选择统一走 `kdx/base/upscale_training/upscale_params.cppm` 的 `upscaleParitySlots`（单源），不在
 * 每 pass 手写 `[p]` / `[1-p]`。
 */
export enum class RecipePhaseRole : uint8_t { none = 0, current = 1, opposite = 2 };

/** 相位端口族（映射到 upscaleParitySlots 的槽位组；不是槽号表）。 */
export enum class RecipePhaseGroup : uint8_t {
	none = 0,
	internalUpscaled = 1,
	accumulation = 2,
	lumaHistory = 3,
	currentLuma = 4,
};

/**
 * 端口角色：区分「画图边的 view 端口」与「同 shader binding 但非图边的角色端口」。
 * 角色解析器（槽/采样器/参数缓冲的物理解析）唯一留在编译器/运行期一侧。
 */
export enum class RecipePortRole : uint8_t {
	graphView = 0,     ///< 画图边的 view 端口（`catalogView` / `chainColorInput`）
	paramBuffer = 1,   ///< 画图边的参数缓冲端口（trainable params buffer）
	externalSlot = 2,  ///< 非图边外部固定槽（exposure / default_reactivity_mask）
	sampler = 3,       ///< 非图边采样器端口（closed sampler role）
};

/** 外部固定槽的封闭角色词表（exposure / default_reactivity_mask；不画图边）。 */
export enum class RecipeExternalSlot : uint8_t { none = 0, exposure = 1, reactivityMask = 2 };

/** 采样器端口封闭角色词表。 */
export enum class RecipeSamplerRole : uint8_t { none = 0, linearClamp = 1 };

/**
 * 绑定的视图解析方式：
 *  · catalogView = 直接用 `math_view_catalog` 的视图名（`edge.viewName` 是 catalog 键）；
 *  · chainColorInput = 图事实解析：取上采样前向链头 `upscale_prepare_inputs` 的 sampleRead
 *    色输入边（不硬编码场景附件名；`edge.viewName` 存角色占位名
 *    `kRecipeChainColorInputRole`，materializer 落图时解析成当前图的色链头）。
 */
export enum class RecipeBindingSource : uint8_t { catalogView = 0, chainColorInput = 1 };

/** `chainColorInput` 绑定的角色占位名（不是图附件真实名；校验器 + 目录共同引用）。 */
export inline constexpr std::string_view kRecipeChainColorInputRole = "chain_color_input";

/** 采样器端口的角色占位名（不是图附件名；校验器 + 目录共同引用）。 */
export inline constexpr std::string_view kRecipeSamplerRoleName = "sampler_linear_clamp";

/** 一条 recipe 端口声明：服务前向/反向契约（图边视图 + shader binding 变量名 + 角色）。 */
export struct MathRecipePort {
	MathEdgeRef edge{};  ///< kind + catalog viewName（或角色占位名）+ sliceMask
	RecipeEdgeUsage usage = RecipeEdgeUsage::sampleRead;  ///< 图 usage 档
	RecipeEdgeDirection direction = RecipeEdgeDirection::input;  ///< 输入 / 输出
	RecipeEdgePhase phase = RecipeEdgePhase::single;  ///< 相位别名成员
	RecipeEdgePolicy edgePolicy = RecipeEdgePolicy::normal;  ///< 显式边策略（historyDetach）
	RecipePhaseRole phaseRole = RecipePhaseRole::none;  ///< 相位角色（current/opposite）
	RecipePhaseGroup phaseGroup = RecipePhaseGroup::none;  ///< 相位槽组
	RecipeBindingSource source = RecipeBindingSource::catalogView;  ///< 视图解析方式
	RecipePortRole role = RecipePortRole::graphView;  ///< 端口角色（图边 / 非图边）
	RecipeExternalSlot externalSlot = RecipeExternalSlot::none;  ///< 外部槽封闭角色
	RecipeSamplerRole samplerRole = RecipeSamplerRole::none;  ///< 采样器封闭角色
	std::string_view shaderBinding;  ///< shader 里的 binding 变量名（由反射表解析号）
	std::span<const std::string_view> boundaryOpIds;  ///< 该端口归属的边界适配器 id
	std::span<const std::string_view> gradManifestIds;  ///< 该端口归属的固定梯度行 id
};

/** recipe 的有序 op 声明（引用 mathOps 名 + 归属边界/梯度行/参数）。 */
export struct MathRecipeOp {
	std::string_view name;  ///< math_ops 名
	std::span<const std::string_view> boundaryOpIds;  ///< 该 op 归属的边界适配器 id
	std::span<const std::string_view> gradManifestIds;  ///< 该 op 归属的固定梯度行 id
	std::span<const std::string_view> paramRefs;  ///< 该 op 归属的可训练参数名
};

/** recipe 声明模式（PyTorch 映射）。 */
export enum class MathRecipeMode : uint8_t {
	composed = 0,         ///< 纯 op 数据流（编译器按端口依赖推反向边）
	autogradFunction = 1, ///< 融合/手写反向内核：前向端口 + 静态反向内核身份 + 有序 op
};

/** adjoint 政策档（不运行期生成 shader/SPV）。 */
export enum class RecipeAdjointKind : uint8_t {
	autoBwdThinWrapper = 0,  ///< `[Differentiable]` 叶子 + 静态薄包装 `bwd_diff` 入口
	manualEntry = 1,         ///< 手写伴随入口（`entry` 必填）
	nonDiff = 2,             ///< 不可微（无伴随入口）
};

/** recipe 的 adjoint 内核身份契约（单处常量；保证图 pass name/state/registry 身份不变）。 */
export struct MathRecipeAdjoint {
	RecipeAdjointKind kind = RecipeAdjointKind::autoBwdThinWrapper;  ///< 政策档
	std::string_view adjointPassState;  ///< 伴随 pass state 名（图 pass name/state 同源）
	std::string_view entry;         ///< manualEntry 档必填；其余档必须空
	std::string_view wrapperEntry;  ///< autoBwdThinWrapper 档必填（静态薄包装入口名）；其余档必须空
	std::string_view sourceModule;  ///< 伴随 shader 模块（仓库相对路径；非空；basename = shader 键）
	std::string_view note;          ///< 口径说明（非空；不运行期生成 shader）
};

/**
 * 一个 pass 的 MathRecipe：PyTorch 式前向端口声明 + 有序 op 归属 + adjoint 内核身份。
 * 退场字段（改由编译器从图视图 + 反射元数据 + 队列单源派生）：
 *   workgroup / adjointSizeFrom / adjointAnchorPass / prerequisitePassStates /
 *   反向边表 / 游离边界清单 / gradManifestIds / paramRefs。
 */
export struct MathRecipe {
	std::string_view id;  ///< recipe 唯一 id（catalog 查找键）
	std::string_view forwardPassState;  ///< 前向 pass state 名（契约常量）
	MathRecipeMode mode = MathRecipeMode::autogradFunction;  ///< 声明模式
	std::string_view primaryOutputBinding;  ///< 主输出端口的 shaderBinding（sizeFrom 来源）
	std::span<const MathRecipePort> ports;  ///< 端口声明（顺序 = 图边顺序）
	std::span<const MathRecipeOp> ops;  ///< 有序 op 引用 + 归属（边界/梯度/参数）
	MathRecipeAdjoint adjoint{};  ///< adjoint 内核身份契约
};

/** compute push 字段的类型档（同一次 Slang 反射的结构字段词表；跨编译/运行期单一来源）。 */
export enum class ComputePushFieldKind : uint8_t {
	Int32 = 0,
	Uint32 = 1,
	Float = 2,
	Bool = 3,
	Ivec2 = 4,
	Ivec3 = 5,
	Ivec4 = 6,
	Vec2 = 7,
	Vec3 = 8,
	Vec4 = 9,
	Mat4 = 10,
	Other = 11,
};

/** push 字段的来源档：dispatch 尺寸 or 规范帧常量。 */
export enum class UpscalePushSourceKind : uint8_t {
	dispatchWidth = 0,
	dispatchHeight = 1,
	frameConstant = 2,
};

}  // namespace Knodax
