module;
#include <doctest/doctest.h>

/**
 * test_math_view —— 阶段 1 第 1 小步数学视图声明层契约（kdxbase，零设备；`just test`）。
 *
 * ## 被测契约
 *  1. `ExtentSpec` 必须是 16B 平凡可复制（lua_cpp FFI Aggregate 值类型契约）+ 默认成员值；
 *  2. `formatNameFor` 正例全表（21 项编码×通道组合，Vulkan 风格名字）+ 不支持组合反例
 *     （srgb8 非 4 通道 / 深度格式多通道 / 3 通道 / 越界编码 / 越界通道数）；
 *  3. 六个校验器正反锚：
 *     - `isValidExtentSpec`：fixed 档宽高>0 且 scale==1；render/swapchain 档宽高 0 且 scale>0 有限；
 *     - `isValidChannelSlice`：laneOffset<4 / laneCount<=4 / 越界范围 / 空槽语义 /
 *       auxiliary·discreteId·unused 标 differentiable=true 必须拒；
 *     - `isValidImageViewSpec`：name/通道数/extent/mip/格式名/切片有序无重叠无空洞完整覆盖
 *       （空槽只能尾部）/adjoint 值域；differentiable 与 adjoint 两条轴独立（梯度侧终端资源
 *       可有连续语义通道但 adjoint==nonDiff）；
 *     - `isValidBufferViewSpec`：reflectStruct 无 schema 拒、reflectStruct 带定点拒、
 *       linearGrid 需合法 gridExtent、staticScale/perFrameDynamic/none 三档定点规则；
 *     - `isValidBoundaryOpSpec`：五个非空字段 + kind 值域；
 *     - `isValidMathOpSpec`：五非空字段、manualAdjoint / autoBwdThinWrapper 无 adjointEntry 拒、
 *       autoBwd / nonDiff 带 adjointEntry 拒、inputs/outputs 非空、image 边 sliceMask!=0、
 *       boundaryOpIds 每项非空。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1. 改 `ExtentSpec` 尺寸/加非平凡成员 → 静态断言 + 用例 1 红；
 *   M2. 改格式映射表任一名字或通道数 → 用例 2 全表对账红；
 *   M3. 放过不支持格式组合（srgb8 1/2 通道、d32f 4 通道、通道 3）→ 用例 2 反例红；
 *   M4. `isValidExtentSpec` 放过 fixed scale!=1 / render 非零宽高 / 非有限 scale → 用例 3 红；
 *   M5. `isValidChannelSlice` 放过越界语义脏值、或给 auxiliary/discreteId/unused 标
 *       differentiable=true、或空槽非 unused/可微 / 越界 lane → 用例 4 红；
 *   M6. `isValidImageViewSpec` 放过切片空洞/重叠/覆盖不足/空槽不在尾部 → 用例 5 红；
 *   M7. `isValidImageViewSpec` 放过越界 adjoint 枚举值 → 用例 5 红（可微切片 + adjoint==nonDiff
 *       是合法组合，不再是反锚）；
 *   M8. `isValidBufferViewSpec` 放过越界 elementEncoding / 无 schema 的 reflectStruct / reflectStruct 带定点 /
 *       perFrameDynamic 无 anchor / staticScale 非正或非有限 / none 带 scale 或 anchor → 用例 6 红；
 *   M9. `isValidBoundaryOpSpec` 放过五字段任一为空或 kind 越界 → 用例 7 红；
 *   M10. `isValidMathOpSpec` 放过 manualAdjoint / autoBwdThinWrapper 无 adjointEntry、
 *        autoBwd / nonDiff 带 adjointEntry、image 边 sliceMask==0、空 boundaryOpId、
 *        空 inputs/outputs 或越界 kind → 用例 7 红。
 */
export module test_math_view;

import kdxstd;
import math_view;

namespace Knodax {
namespace {

/** 合法 render 档 extent（宽高 0、可调 scale）。 */
ExtentSpec renderExtent(float scale = 1.0f) {
	return ExtentSpec{.scale = scale, .kind = ExtentKind::render};
}

/** 合法 fixed 档 extent（宽高 >0、scale 恒 1）。 */
ExtentSpec fixedExtent(uint32_t width, uint32_t height) {
	return ExtentSpec{.width = width, .height = height, .kind = ExtentKind::fixed};
}

/** 构造一条通道切片（字段序：laneOffset, laneCount, semantic, differentiable）。 */
ChannelSlice makeSlice(uint8_t offset, uint8_t count, ChannelSemantic semantic, bool diff) {
	return ChannelSlice{offset, count, semantic, diff};
}

/** 合法可微 Image 视图：4×f16，position3d(.xyz 可微) + discreteId(.w 不可微)，adjoint=same。 */
ImageViewSpec validImage() {
	ImageViewSpec spec{};
	spec.name = "gbuffer_position";
	spec.extent = renderExtent();
	spec.encoding = StorageEncoding::f16;
	spec.physicalChannels = 4u;
	spec.slices[0] = makeSlice(0u, 3u, ChannelSemantic::position3d, true);
	spec.slices[1] = makeSlice(3u, 1u, ChannelSemantic::discreteId, false);
	spec.adjoint = AdjointPolicy::same;
	return spec;
}

/** 合法 reflectStruct Buffer 视图（挂反射结构体、非定点）。 */
BufferViewSpec reflectBuffer() {
	return BufferViewSpec{.name = "training_dparams",
		.kind = BufferViewKind::reflectStruct,
		.reflectSchema = "UpscaleTrainableParamGrads",
		.adjoint = AdjointPolicy::same};
}

/** 合法 linearGrid 定点 Buffer 视图（静态尺度 S=2.0）。 */
BufferViewSpec linearGridStatic() {
	return BufferViewSpec{.name = "linear_grid_static",
		.kind = BufferViewKind::linearGrid,
		.gridExtent = fixedExtent(1920u, 1080u),
		.fixedPoint = FixedPointMode::staticScale,
		.fixedPointScale = 2.0,
		.adjoint = AdjointPolicy::fixedPointBuffer};
}

/** 合法 linearGrid 每帧动态定点 Buffer 视图（scale==0，anchor 指向 shader 公式）。 */
BufferViewSpec linearGridDynamic() {
	return BufferViewSpec{.name = "training_prev_out_dgrad_accum",
		.kind = BufferViewKind::linearGrid,
		.gridExtent = fixedExtent(1920u, 1080u),
		.fixedPoint = FixedPointMode::perFrameDynamic,
		.fixedPointAnchor = "S = 2^30 * B / n",
		.adjoint = AdjointPolicy::fixedPointBuffer};
}

/** 合法 BoundaryOp 声明。 */
BoundaryOpSpec validBoundaryOp() {
	return BoundaryOpSpec{.id = "gbuffer_position.store",
		.kind = BoundaryOpKind::imageStoreQuant,
		.forwardBehavior = "store .xyz + objectIndex",
		.backwardProxy = "STE",
		.sourceFile = "kdx/shaders/deferred_geometry.frag",
		.sourceAnchor = "gbuffer_position"};
}

/** 合法 manualAdjoint MathOp 声明（inputs/outputs/ids 由调用方给，便于变异）。 */
MathOpSpec opSpec(std::span<const MathEdgeRef> inputs, std::span<const MathEdgeRef> outputs,
	std::span<const std::string_view> boundaryIds = {}) {
	MathOpSpec spec{};
	spec.name = "upscale_accumulate";
	spec.passState = "upscale_accumulate_sharpen";
	spec.sourceModule = "kdx/shaders/upscale_accumulate_sharpen.comp.slang";
	spec.entry = "main";
	spec.inputs = inputs;
	spec.outputs = outputs;
	spec.diff = DiffMode::manualAdjoint;
	spec.adjointEntry = "main_bwd";
	spec.boundaryOpIds = boundaryIds;
	spec.sourceAnchor = "void main(";
	return spec;
}

/** 独立期望表：编码 × 通道数 → 格式名（21 项，不从实现反推）。 */
struct FormatExpectation {
	StorageEncoding encoding;
	uint8_t channels;
	std::string_view name;
};
constexpr std::array<FormatExpectation, 21> kFormatExpectations{{
	{StorageEncoding::f16, 1u, "r16_sfloat"},
	{StorageEncoding::f16, 2u, "rg16_sfloat"},
	{StorageEncoding::f16, 4u, "rgba16_sfloat"},
	{StorageEncoding::f32, 1u, "r32_sfloat"},
	{StorageEncoding::f32, 2u, "rg32_sfloat"},
	{StorageEncoding::f32, 4u, "rgba32_sfloat"},
	{StorageEncoding::unorm8, 1u, "r8_unorm"},
	{StorageEncoding::unorm8, 2u, "rg8_unorm"},
	{StorageEncoding::unorm8, 4u, "rgba8_unorm"},
	{StorageEncoding::snorm16, 1u, "r16_snorm"},
	{StorageEncoding::snorm16, 2u, "rg16_snorm"},
	{StorageEncoding::snorm16, 4u, "rgba16_snorm"},
	{StorageEncoding::unorm16, 1u, "r16_unorm"},
	{StorageEncoding::unorm16, 2u, "rg16_unorm"},
	{StorageEncoding::unorm16, 4u, "rgba16_unorm"},
	{StorageEncoding::srgb8, 4u, "rgba8_srgb"},
	{StorageEncoding::u32, 1u, "r32_uint"},
	{StorageEncoding::u32, 2u, "rg32_uint"},
	{StorageEncoding::u32, 4u, "rgba32_uint"},
	{StorageEncoding::d32f, 1u, "d32_sfloat"},
	{StorageEncoding::d16unorm, 1u, "d16_unorm"},
}};

}  // namespace

TEST_CASE("math_view：ExtentSpec 16B 平凡可复制契约与默认成员值") {
	static_assert(sizeof(ExtentSpec) == 16u, "ExtentSpec 必须是 16B（lua_cpp Aggregate 契约）");
	static_assert(std::is_trivially_copyable_v<ExtentSpec>,
		"ExtentSpec 必须平凡可复制（lua_cpp Aggregate 契约）");
	CHECK(sizeof(ExtentSpec) == 16u);
	CHECK(std::is_trivially_copyable_v<ExtentSpec>);
	const ExtentSpec def{};
	CHECK(def.width == 0u);
	CHECK(def.height == 0u);
	CHECK(def.scale == 1.0f);
	CHECK(def.kind == ExtentKind::render);
	CHECK(def.padding[0] == 0u);
	CHECK(def.padding[1] == 0u);
	CHECK(def.padding[2] == 0u);
	ExtentSpec copy = def;
	copy.width = 7u;
	CHECK(def.width == 0u);  // 值语义（拷贝不别名）
}

TEST_CASE("math_view：formatNameFor 正例全表 + 不支持组合反例") {
	CHECK(kFormatExpectations.size() == 21u);
	for (const auto& e : kFormatExpectations) {
		CHECK_MESSAGE(formatNameFor(e.encoding, e.channels) == e.name,
			"encoding=" << static_cast<int>(e.encoding) << " channels="
				<< static_cast<int>(e.channels) << " 期望 " << e.name);
	}
	// 任务点名的锚（不在全表里点名则全表坏了只剩模糊失败）。
	CHECK(formatNameFor(StorageEncoding::f16, 4u) == "rgba16_sfloat");
	CHECK(formatNameFor(StorageEncoding::snorm16, 2u) == "rg16_snorm");
	CHECK(formatNameFor(StorageEncoding::u32, 1u) == "r32_uint");
	CHECK(formatNameFor(StorageEncoding::d32f, 1u) == "d32_sfloat");
	CHECK(formatNameFor(StorageEncoding::d16unorm, 1u) == "d16_unorm");
	// 不支持组合反例：必须返回空串。
	CHECK(formatNameFor(StorageEncoding::srgb8, 1u).empty());
	CHECK(formatNameFor(StorageEncoding::srgb8, 2u).empty());
	CHECK(formatNameFor(StorageEncoding::srgb8, 0u).empty());
	CHECK(formatNameFor(StorageEncoding::d32f, 2u).empty());
	CHECK(formatNameFor(StorageEncoding::d32f, 4u).empty());
	CHECK(formatNameFor(StorageEncoding::d16unorm, 2u).empty());
	CHECK(formatNameFor(StorageEncoding::d16unorm, 4u).empty());
	// s32 是 Buffer 档元素编码，不是图像格式：任何通道数都返回空串。
	CHECK(formatNameFor(StorageEncoding::s32, 1u).empty());
	CHECK(formatNameFor(StorageEncoding::s32, 2u).empty());
	CHECK(formatNameFor(StorageEncoding::s32, 4u).empty());
	CHECK(formatNameFor(StorageEncoding::f16, 0u).empty());
	CHECK(formatNameFor(StorageEncoding::f16, 3u).empty());
	CHECK(formatNameFor(StorageEncoding::f32, 3u).empty());
	CHECK(formatNameFor(StorageEncoding::unorm8, 3u).empty());
	CHECK(formatNameFor(StorageEncoding::f32, 8u).empty());
	CHECK(formatNameFor(static_cast<StorageEncoding>(200), 4u).empty());
}

TEST_CASE("math_view：ExtentSpec 校验器正反锚") {
	// 正例：三档各取合法形态。
	CHECK(isValidExtentSpec(fixedExtent(1920u, 1080u)));
	CHECK(isValidExtentSpec(fixedExtent(1u, 1u)));
	CHECK(isValidExtentSpec(renderExtent(0.5f)));
	CHECK(isValidExtentSpec(renderExtent(1.0f)));
	CHECK(isValidExtentSpec(ExtentSpec{.scale = 0.25f, .kind = ExtentKind::swapchain}));
	// fixed 档反例：宽高必须 >0、scale 必须恰为 1。
	CHECK_FALSE(isValidExtentSpec(fixedExtent(0u, 1080u)));
	CHECK_FALSE(isValidExtentSpec(fixedExtent(1920u, 0u)));
	CHECK_FALSE(isValidExtentSpec(ExtentSpec{.width = 8u, .height = 8u, .scale = 0.5f,
		.kind = ExtentKind::fixed}));
	CHECK_FALSE(isValidExtentSpec(ExtentSpec{.width = 8u, .height = 8u,
		.scale = std::numeric_limits<float>::quiet_NaN(), .kind = ExtentKind::fixed}));
	// render/swapchain 档反例：宽高必须 0、scale 必须 >0 且有限。
	CHECK_FALSE(isValidExtentSpec(ExtentSpec{.width = 1u, .scale = 0.5f}));
	CHECK_FALSE(isValidExtentSpec(ExtentSpec{.height = 1u, .scale = 0.5f}));
	CHECK_FALSE(isValidExtentSpec(renderExtent(0.0f)));
	CHECK_FALSE(isValidExtentSpec(renderExtent(-0.5f)));
	CHECK_FALSE(isValidExtentSpec(renderExtent(std::numeric_limits<float>::quiet_NaN())));
	CHECK_FALSE(isValidExtentSpec(renderExtent(std::numeric_limits<float>::infinity())));
	CHECK_FALSE(isValidExtentSpec(
		ExtentSpec{.scale = 0.0f, .kind = ExtentKind::swapchain}));
	CHECK_FALSE(isValidExtentSpec(
		ExtentSpec{.width = 2u, .scale = 0.5f, .kind = ExtentKind::swapchain}));
	// 越界脏枚举值必须拒。
	CHECK_FALSE(isValidExtentSpec(ExtentSpec{.scale = 1.0f,
		.kind = static_cast<ExtentKind>(200)}));
}

TEST_CASE("math_view：ChannelSlice 校验器正反锚（空槽/强制不可微/越界）") {
	// 正例：连续可微切片 + 非可微离散槽 + 空槽。
	CHECK(isValidChannelSlice(makeSlice(0u, 3u, ChannelSemantic::position3d, true), 4u));
	CHECK(isValidChannelSlice(makeSlice(3u, 1u, ChannelSemantic::scalarUnit, true), 4u));
	CHECK(isValidChannelSlice(makeSlice(0u, 1u, ChannelSemantic::depth, true), 1u));
	CHECK(isValidChannelSlice(makeSlice(1u, 1u, ChannelSemantic::radianceRgb, false), 2u));
	CHECK(isValidChannelSlice(makeSlice(0u, 0u, ChannelSemantic::unused, false), 1u));
	CHECK(isValidChannelSlice(makeSlice(0u, 0u, ChannelSemantic::unused, false), 4u));
	CHECK(isValidChannelSlice(makeSlice(0u, 4u, ChannelSemantic::auxiliary, false), 4u));
	CHECK(isValidChannelSlice(makeSlice(0u, 1u, ChannelSemantic::unused, false), 4u));
	// 空槽反例：必须 unused 且不可微。
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 0u, ChannelSemantic::unused, true), 4u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 0u, ChannelSemantic::radianceRgb, false), 4u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 0u, ChannelSemantic::auxiliary, false), 4u));
	// 强制不可微语义标 differentiable=true 必须拒。
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 1u, ChannelSemantic::auxiliary, true), 4u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 1u, ChannelSemantic::discreteId, true), 4u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 1u, ChannelSemantic::unused, true), 4u));
	// 越界语义脏值必须拒。
	CHECK_FALSE(isValidChannelSlice(
		makeSlice(0u, 1u, static_cast<ChannelSemantic>(200), false), 4u));
	// 越界 lane / 通道数反例。
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 5u, ChannelSemantic::scalarUnit, true), 4u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(4u, 1u, ChannelSemantic::scalarUnit, true), 4u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(2u, 3u, ChannelSemantic::scalarUnit, true), 4u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(1u, 2u, ChannelSemantic::scalarUnit, true), 2u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 2u, ChannelSemantic::scalarUnit, true), 1u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 1u, ChannelSemantic::scalarUnit, true), 3u));
	CHECK_FALSE(isValidChannelSlice(makeSlice(0u, 1u, ChannelSemantic::scalarUnit, true), 0u));
}

TEST_CASE("math_view：ImageViewSpec 校验器正反锚（覆盖/空洞/重叠/两轴独立）") {
	// 正例。
	CHECK(isValidImageViewSpec(validImage()));
	ImageViewSpec tailEmpty{};
	tailEmpty.name = "tail_empty";
	tailEmpty.encoding = StorageEncoding::f16;
	tailEmpty.physicalChannels = 2u;
	tailEmpty.slices[0] = makeSlice(0u, 2u, ChannelSemantic::radianceRgb, true);
	tailEmpty.adjoint = AdjointPolicy::same;
	CHECK(isValidImageViewSpec(tailEmpty));  // 空槽在尾部允许
	ImageViewSpec nonDiff{};
	nonDiff.name = "frame_info";
	nonDiff.encoding = StorageEncoding::unorm8;
	nonDiff.physicalChannels = 4u;
	nonDiff.slices[0] = makeSlice(0u, 4u, ChannelSemantic::auxiliary, false);
	nonDiff.adjoint = AdjointPolicy::nonDiff;
	CHECK(isValidImageViewSpec(nonDiff));
	ImageViewSpec depthImage{};
	depthImage.name = "depth";
	depthImage.encoding = StorageEncoding::d32f;
	depthImage.physicalChannels = 1u;
	depthImage.mipLevels = 4u;
	depthImage.history = true;
	depthImage.slices[0] = makeSlice(0u, 1u, ChannelSemantic::depth, true);
	depthImage.adjoint = AdjointPolicy::promoteF32;
	CHECK(isValidImageViewSpec(depthImage));

	// name / 通道数 / extent / mip / 格式名反例。
	CHECK_FALSE(isValidImageViewSpec([&] {
		ImageViewSpec s = validImage();
		s.name = {};
		return s;
	}()));
	for (uint8_t ch : {uint8_t{0}, uint8_t{3}, uint8_t{5}}) {
		ImageViewSpec s = validImage();
		s.physicalChannels = ch;
		CHECK_FALSE(isValidImageViewSpec(s));
	}
	{
		ImageViewSpec s = validImage();
		s.extent = ExtentSpec{.kind = ExtentKind::fixed};  // fixed 宽高 0 非法
		CHECK_FALSE(isValidImageViewSpec(s));
	}
	{
		ImageViewSpec s = validImage();
		s.mipLevels = 0u;
		CHECK_FALSE(isValidImageViewSpec(s));
	}
	{
		ImageViewSpec s = validImage();
		s.encoding = StorageEncoding::srgb8;  // srgb8 仅 4 通道，此处被单通道声明拒
		s.physicalChannels = 1u;
		s.slices[0] = makeSlice(0u, 1u, ChannelSemantic::radianceRgb, true);
		s.slices[1] = {};
		CHECK_FALSE(isValidImageViewSpec(s));
	}
	{
		ImageViewSpec s = validImage();
		s.encoding = StorageEncoding::d32f;  // 深度格式不支持 4 通道
		CHECK_FALSE(isValidImageViewSpec(s));
	}

	// 切片空洞 / 重叠 / 覆盖不足 / 空槽不在尾部 / 片本身非法。
	{
		ImageViewSpec s = validImage();
		s.slices[0] = makeSlice(1u, 3u, ChannelSemantic::scalarUnit, true);
		s.slices[1] = {};
		CHECK_FALSE(isValidImageViewSpec(s));  // 起点空洞
	}
	{
		ImageViewSpec s = validImage();
		s.slices[0] = makeSlice(0u, 2u, ChannelSemantic::scalarUnit, true);
		s.slices[1] = makeSlice(3u, 1u, ChannelSemantic::auxiliary, false);
		CHECK_FALSE(isValidImageViewSpec(s));  // 中间空洞且覆盖不足
	}
	{
		ImageViewSpec s = validImage();
		s.slices[0] = makeSlice(0u, 2u, ChannelSemantic::scalarUnit, true);
		s.slices[1] = makeSlice(1u, 2u, ChannelSemantic::auxiliary, false);
		CHECK_FALSE(isValidImageViewSpec(s));  // 重叠
	}
	{
		ImageViewSpec s = validImage();
		s.slices[0] = makeSlice(0u, 2u, ChannelSemantic::scalarUnit, true);
		s.slices[1] = makeSlice(0u, 2u, ChannelSemantic::auxiliary, false);
		CHECK_FALSE(isValidImageViewSpec(s));  // 重叠（同起点）
	}
	{
		ImageViewSpec s = validImage();
		s.slices[0] = makeSlice(0u, 3u, ChannelSemantic::scalarUnit, true);
		s.slices[1] = {};
		CHECK_FALSE(isValidImageViewSpec(s));  // 覆盖不足（缺 .w）
	}
	{
		ImageViewSpec s = validImage();
		s.slices[0] = {};
		s.slices[1] = makeSlice(0u, 4u, ChannelSemantic::radianceRgb, true);
		s.slices[2] = {};
		s.slices[3] = {};
		CHECK_FALSE(isValidImageViewSpec(s));  // 空槽排在了非空槽之前
	}
	{
		ImageViewSpec s = validImage();
		s.slices[0] = makeSlice(0u, 3u, ChannelSemantic::discreteId, true);  // 片本身非法
		CHECK_FALSE(isValidImageViewSpec(s));
	}

	// differentiable 与 adjoint 两条轴独立：可微切片 + adjoint==nonDiff 合法（梯度侧终端
	// 资源如 training_dloss 有连续语义通道但不再派生二阶伴随）。
	{
		ImageViewSpec s = validImage();
		s.adjoint = AdjointPolicy::nonDiff;
		CHECK(isValidImageViewSpec(s));
	}
	// 无任何可微分片时，adjoint 显式设为 same / promoteF32 同样合法（无强制关系）。
	{
		ImageViewSpec s = nonDiff;
		s.adjoint = AdjointPolicy::same;
		CHECK(isValidImageViewSpec(s));
	}
	{
		ImageViewSpec s = nonDiff;
		s.adjoint = AdjointPolicy::promoteF32;
		CHECK(isValidImageViewSpec(s));
	}
	// 越界 adjoint 枚举值仍必须拒。
	{
		ImageViewSpec s = validImage();
		s.adjoint = static_cast<AdjointPolicy>(200);
		CHECK_FALSE(isValidImageViewSpec(s));
	}
}

TEST_CASE("math_view：BufferViewSpec 校验器正反锚（三形态 + 定点尺度规则）") {
	// 正例：三种形态。
	CHECK(isValidBufferViewSpec(reflectBuffer()));
	CHECK(isValidBufferViewSpec(BufferViewSpec{.name = "training_loss_scalar",
		.kind = BufferViewKind::scalar}));
	CHECK(isValidBufferViewSpec(linearGridStatic()));
	CHECK(isValidBufferViewSpec(linearGridDynamic()));
	CHECK(isValidBufferViewSpec(BufferViewSpec{.name = "gt_buffer",
		.kind = BufferViewKind::linearGrid,
		.gridExtent = fixedExtent(1920u, 1080u),
		.adjoint = AdjointPolicy::same}));  // fixedPoint=none 合法
	// s32 元素编码（TrainingAccumCell 6×int32 的 linearGrid 缓冲）合法。
	CHECK(isValidBufferViewSpec(BufferViewSpec{.name = "training_prev_out_dgrad_accum",
		.kind = BufferViewKind::linearGrid,
		.elementEncoding = StorageEncoding::s32,
		.gridExtent = fixedExtent(1920u, 1080u),
		.adjoint = AdjointPolicy::fixedPointBuffer}));

	// name / 枚举值域反例。
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.name = {};
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.kind = static_cast<BufferViewKind>(200);
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.elementEncoding = static_cast<StorageEncoding>(200);
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.adjoint = static_cast<AdjointPolicy>(200);
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.fixedPoint = static_cast<FixedPointMode>(200);
		return s;
	}()));

	// reflectStruct 档：必须有 schema 且不得带定点。
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.reflectSchema = {};
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.fixedPoint = FixedPointMode::staticScale;
		s.fixedPointScale = 2.0;
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.fixedPointScale = 0.5;  // none 档 scale 必须 0
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = reflectBuffer();
		s.fixedPointAnchor = "S = 2^30 * B / n";  // none 档 anchor 必须空
		return s;
	}()));

	// staticScale 档：scale>0 且有限、anchor 空。
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.fixedPointScale = 0.0;
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.fixedPointScale = -1.0;
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.fixedPointScale = std::numeric_limits<double>::quiet_NaN();
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.fixedPointScale = std::numeric_limits<double>::infinity();
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.fixedPointAnchor = "unexpected";
		return s;
	}()));

	// perFrameDynamic 档：scale==0、anchor 非空。
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridDynamic();
		s.fixedPointAnchor = {};
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridDynamic();
		s.fixedPointScale = 2.0;
		return s;
	}()));

	// none 档：anchor 空。
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.fixedPoint = FixedPointMode::none;
		s.fixedPointScale = 0.0;
		s.fixedPointAnchor = "unexpected";
		return s;
	}()));

	// linearGrid 必须有合法 gridExtent（fixed 宽高 >0）。
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridStatic();
		s.gridExtent = ExtentSpec{.kind = ExtentKind::fixed};  // 宽高 0 非法
		return s;
	}()));
	CHECK_FALSE(isValidBufferViewSpec([&] {
		BufferViewSpec s = linearGridDynamic();
		s.gridExtent = ExtentSpec{.scale = 0.0f, .kind = ExtentKind::render};
		return s;
	}()));
}

TEST_CASE("math_view：BoundaryOpSpec 与 MathOpSpec 校验器正反锚") {
	CHECK(isValidBoundaryOpSpec(validBoundaryOp()));
	for (uint8_t k = 0u; k <= static_cast<uint8_t>(BoundaryOpKind::bitCast); ++k) {
		BoundaryOpSpec s = validBoundaryOp();
		s.kind = static_cast<BoundaryOpKind>(k);
		CHECK(isValidBoundaryOpSpec(s));
	}
	{
		BoundaryOpSpec s = validBoundaryOp();
		s.id = {};
		CHECK_FALSE(isValidBoundaryOpSpec(s));
	}
	{
		BoundaryOpSpec s = validBoundaryOp();
		s.forwardBehavior = {};
		CHECK_FALSE(isValidBoundaryOpSpec(s));
	}
	{
		BoundaryOpSpec s = validBoundaryOp();
		s.backwardProxy = {};
		CHECK_FALSE(isValidBoundaryOpSpec(s));
	}
	{
		BoundaryOpSpec s = validBoundaryOp();
		s.sourceFile = {};
		CHECK_FALSE(isValidBoundaryOpSpec(s));
	}
	{
		BoundaryOpSpec s = validBoundaryOp();
		s.sourceAnchor = {};
		CHECK_FALSE(isValidBoundaryOpSpec(s));
	}
	{
		BoundaryOpSpec s = validBoundaryOp();
		s.kind = static_cast<BoundaryOpKind>(200);
		CHECK_FALSE(isValidBoundaryOpSpec(s));
	}

	// MathOp 正例：image/buffer/param 边混用；buffer 与 param 边 sliceMask 可为 0。
	const std::array<MathEdgeRef, 2> inputs{{
		MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = "gbuffer_position",
			.sliceMask = 0x07u},
		MathEdgeRef{.kind = MathResourceKind::buffer,
			.viewName = "training_dparams",
			.sliceMask = 0u},
	}};
	const std::array<MathEdgeRef, 2> outputs{{
		MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = "upscale_out",
			.sliceMask = 0x0fu},
		MathEdgeRef{.kind = MathResourceKind::param,
			.viewName = "velocity_factor",
			.sliceMask = 0u},
	}};
	const std::array<std::string_view, 2> boundaryIds{{
		"imageSampleBilinear", "imageStoreQuant"}};
	CHECK(isValidMathOpSpec(opSpec(inputs, outputs, boundaryIds)));
	{
		MathOpSpec s = opSpec(inputs, outputs);
		CHECK(isValidMathOpSpec(s));  // 空 boundaryOpIds 合法
	}
	{
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = DiffMode::autoBwd;
		s.adjointEntry = {};
		CHECK(isValidMathOpSpec(s));
	}
	{
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = DiffMode::nonDiff;
		s.adjointEntry = {};
		CHECK(isValidMathOpSpec(s));
	}
	{
		// 新阳性锚：autoBwdThinWrapper = 静态薄包装入口（adjointEntry 必填）。
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = DiffMode::autoBwdThinWrapper;
		s.adjointEntry = "trainingRcasFilter";
		CHECK(isValidMathOpSpec(s));
		CHECK(static_cast<uint8_t>(DiffMode::autoBwdThinWrapper) == 3u);
	}

	// 五非空字段反例。
	for (int which = 0; which < 5; ++which) {
		MathOpSpec s = opSpec(inputs, outputs, boundaryIds);
		if (which == 0) s.name = {};
		if (which == 1) s.passState = {};
		if (which == 2) s.sourceModule = {};
		if (which == 3) s.entry = {};
		if (which == 4) s.sourceAnchor = {};
		CHECK_FALSE(isValidMathOpSpec(s));
	}
	// diff ⇔ adjointEntry 一致性。
	{
		MathOpSpec s = opSpec(inputs, outputs);
		s.adjointEntry = {};
		CHECK_FALSE(isValidMathOpSpec(s));  // manualAdjoint 缺 adjointEntry
	}
	{
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = DiffMode::autoBwd;
		CHECK_FALSE(isValidMathOpSpec(s));  // 非 manual 档 adjointEntry 必须空
	}
	{
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = DiffMode::nonDiff;
		CHECK_FALSE(isValidMathOpSpec(s));
	}
	{
		// autoBwdThinWrapper 缺 adjointEntry → 拒。
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = DiffMode::autoBwdThinWrapper;
		s.adjointEntry = {};
		CHECK_FALSE(isValidMathOpSpec(s));
	}
	{
		// 非该档带 adjointEntry → 拒（autoBwd / nonDiff 都必须空）。
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = DiffMode::autoBwd;
		CHECK_FALSE(isValidMathOpSpec(s));
		s = opSpec(inputs, outputs);
		s.diff = DiffMode::nonDiff;
		CHECK_FALSE(isValidMathOpSpec(s));
	}
	{
		MathOpSpec s = opSpec(inputs, outputs);
		s.diff = static_cast<DiffMode>(200);
		CHECK_FALSE(isValidMathOpSpec(s));
	}
	// inputs / outputs 非空。
	{
		MathOpSpec s = opSpec(std::span<const MathEdgeRef>{}, outputs);
		CHECK_FALSE(isValidMathOpSpec(s));
	}
	{
		MathOpSpec s = opSpec(inputs, std::span<const MathEdgeRef>{});
		CHECK_FALSE(isValidMathOpSpec(s));
	}
	// 边反例：空 viewName / 越界 kind / image 边 sliceMask==0。
	{
		const std::array<MathEdgeRef, 1> badInput{{
			MathEdgeRef{.kind = MathResourceKind::image, .viewName = {}, .sliceMask = 0x0fu}}};
		CHECK_FALSE(isValidMathOpSpec(opSpec(badInput, outputs)));
	}
	{
		const std::array<MathEdgeRef, 1> badOutput{{
			MathEdgeRef{.kind = static_cast<MathResourceKind>(200),
				.viewName = "upscale_out",
				.sliceMask = 0x0fu}}};
		CHECK_FALSE(isValidMathOpSpec(opSpec(inputs, badOutput)));
	}
	{
		const std::array<MathEdgeRef, 1> noMaskOutput{{
			MathEdgeRef{.kind = MathResourceKind::image,
				.viewName = "upscale_out",
				.sliceMask = 0u}}};
		CHECK_FALSE(isValidMathOpSpec(opSpec(inputs, noMaskOutput)));
	}
	{
		const std::array<MathEdgeRef, 1> noMaskInput{{
			MathEdgeRef{.kind = MathResourceKind::image,
				.viewName = "gbuffer_position",
				.sliceMask = 0u}}};
		CHECK_FALSE(isValidMathOpSpec(opSpec(noMaskInput, outputs)));
	}
	// boundaryOpIds 每项非空。
	{
		const std::array<std::string_view, 2> badIds{{"imageSampleBilinear", ""}};
		CHECK_FALSE(isValidMathOpSpec(opSpec(inputs, outputs, badIds)));
	}
}

}  // namespace Knodax
