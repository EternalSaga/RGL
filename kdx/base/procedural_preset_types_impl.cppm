module;
#include <glm/glm.hpp>
#include <fmt/format.h>
#include <fmt/ranges.h>  // fmt::join（可用性违例清单拼成一行）
module procedural_preset_types:impl;

import procedural_preset_types;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;

namespace Knodax {
namespace {

/** 一个"键名 + 实得值"（值域判据的逐条检查共用同一条出声格式，别抄四份消息模板）。 */
struct FieldValue {
	std::string_view field;
	float value;
};

/** 全部半轴/半径都须 > 0（≤ 0 会让生成器返回**空网格**，那是"摆出一面隐形的墙"的形态）。 */
std::string firstNonPositive(const ProceduralPreset& p, std::span<const FieldValue> fields) {
	for (const auto& f : fields)
		if (!(f.value > 0.0f))
			return fmt::format("预设 '{}' 的 geometry.{} 须 > 0（实得 {}）：半轴/半径 ≤ 0 会让生成器返回**空网格**",
				p.type, f.field, f.value);
	return {};
}

/** 球的分段数下界（与生成器的既定值域同源）。 */
std::string firstTinySegment(const ProceduralPreset& p, std::string_view field, uint32_t value) {
	if (value < kProcMinSphereSegments)
		return fmt::format("预设 '{}' 的 geometry.{} 须 ≥ {}（实得 {}）", p.type, field,
			kProcMinSphereSegments, value);
	return {};
}

/** 按 shape 取该形态**实际用到**的半轴/半径（未用到的字段不参与判据）。 */
std::string checkGeometryValues(const ProceduralPreset& p) {
	// ⚠ 用 C 数组而不是 `f({a, b})` 的临时 initializer_list：后者要 `std::initializer_list`
	//   在本 TU 可见（modules 下不随 import 带进来，skill kdx-test-discipline §modules 环境坑）。
	const FieldValue boxFields[]{FieldValue{"halfExtent", p.halfExtent}};
	const FieldValue box3Fields[]{FieldValue{"halfWidth", p.halfWidth},
		FieldValue{"halfHeight", p.halfHeight}, FieldValue{"halfThickness", p.halfThickness}};
	if (p.shape == ProcShapeKind::box)
		return firstNonPositive(p, boxFields);
	if (p.shape == ProcShapeKind::box3)
		return firstNonPositive(p, box3Fields);
	const FieldValue sphereRadius[]{FieldValue{"radius", p.radius}};
	if (auto why = firstNonPositive(p, sphereRadius); !why.empty())
		return why;
	if (auto why = firstTinySegment(p, "stacks", p.stacks); !why.empty())
		return why;
	return firstTinySegment(p, "slices", p.slices);
}

/** baseColor：三分量 ∈ (0,1]（0 会让色度距离的分母退化）、alpha 恰 1（混合模式不归这层）。 */
std::string checkColorValues(const ProceduralPreset& p) {
	const glm::vec4& c = p.appearance.baseColor;
	for (uint32_t k = 0; k < 3u; ++k)
		if (!(c[k] > 0.0f && c[k] <= 1.0f))
			return fmt::format("预设 '{}' 的 appearance.baseColor[{}] 须 ∈ (0, 1]（实得 {}）", p.type, k,
				c[k]);
	if (c.a != 1.0f)
		return fmt::format("预设 '{}' 的 appearance.baseColor alpha 必须恰为 1（实得 {}）", p.type, c.a);
	return {};
}

/** metallic / roughness ∈ [0,1]（越界 = 登记错误，不钳制：钳制就是把笔误藏起来）。 */
std::string checkMaterialValues(const ProceduralPreset& p) {
	const FieldValue fields[]{
		FieldValue{"metallic", p.appearance.metallic},
		FieldValue{"roughness", p.appearance.roughness},
	};
	for (const auto& f : fields)
		if (!(f.value >= 0.0f && f.value <= 1.0f))
			return fmt::format("预设 '{}' 的 appearance.{} 须 ∈ [0, 1]（实得 {}）", p.type, f.field,
				f.value);
	return {};
}

/**
 * 亮度下界：值域合法但接近黑的预设摆出来看不见，而"地面暗于其余每枚"会由"其余每枚全黑"达成
 * （同 tests 的「前提守卫」）。与「地面压暗」那条是一对：地面压到 0.137，再往下压就撞这条。
 */
std::string checkLumaFloor(const ProceduralPreset& p) {
	if (const double luma = procLuma(p.appearance.baseColor); luma < kProcMinLuma)
		return fmt::format("预设 '{}' 的 baseColor 线性亮度 {} 低于下界 {}（接近黑）", p.type, luma,
			kProcMinLuma);
	return {};
}

/** 两色是否**逐位**不同（RGB 三分量；同色同参 ⟹ `AssetTable::addMaterial` 会归并成一条材质）。 */
bool differsBitwise(const glm::vec4& a, const glm::vec4& b) {
	for (uint32_t k = 0; k < 3u; ++k)
		if (std::bit_cast<uint32_t>(a[k]) != std::bit_cast<uint32_t>(b[k]))
			return true;
	return false;
}

/** 色度坐标（线性 RGB 除以自身和之后的前两个分量；和 ≤ 0 的退化色没有色度可言）。 */
struct Chroma {
	double x = 0.0;
	double y = 0.0;
};
/**
 * 色度坐标（线性 RGB 除以自身和之后的前两个分量）。
 * @return 和 ≤ 0 的退化色（全黑）没有色度可言 ⟹ nullopt，由调用方决定怎么出声
 */
std::optional<Chroma> chromaOf(const glm::vec4& c) {
	const double s = static_cast<double>(c.r) + c.g + c.b;
	if (s <= 0.0)
		return {};
	return Chroma{static_cast<double>(c.r) / s, static_cast<double>(c.g) / s};
}

/** 一枚 role = wall 的预设的薄板违例（无违例 = 空串）。 */
std::string thinnessViolation(const ProceduralPreset& wall) {
	if (procWallIsThin(wall))
		return {};
	return fmt::format(
		"墙 '{}' 不是薄板（三半轴须互不相等、半厚 ×{} 须 < 另两轴、且 宽 > 高 > 厚；实得 "
		"({}, {}, {})）——厚砖在画面里没有凹角，判据载体失效",
		wall.type, kProcWallThinFactor, wall.halfWidth, wall.halfHeight, wall.halfThickness);
}

}  // namespace

std::optional<ProcShapeKind> procShapeKindOf(std::string_view name) {
	if (name == "box")
		return ProcShapeKind::box;
	if (name == "box3")
		return ProcShapeKind::box3;
	if (name == "uv_sphere")
		return ProcShapeKind::uvSphere;
	return {};
}

std::string_view shapeNameOf(ProcShapeKind shape) {
	// 与 `procShapeKindOf` 同一张映射（拼写只有一份：新增形态时两处一起改，
	// 而 tests 的往返用例「拼写 → 枚举 → 拼写逐字相同」钉住它们不漂）。
	if (shape == ProcShapeKind::box3)
		return "box3";
	if (shape == ProcShapeKind::uvSphere)
		return "uv_sphere";
	return "box";
}

const ProceduralPreset* findPresetByRole(const ProceduralPresetTable& table, std::string_view role) {
	const auto it = std::ranges::find_if(table.presets,
		[&](const ProceduralPreset& p) { return p.role == role; });
	return it == table.presets.end() ? nullptr : &*it;
}

double procLuma(const glm::vec4& color) {
	return 0.2126 * color.r + 0.7152 * color.g + 0.0722 * color.b;
}

double procChromaDistance(const glm::vec4& a, const glm::vec4& b) {
	const std::optional<Chroma> p = chromaOf(a);
	const std::optional<Chroma> q = chromaOf(b);
	// 退化色（和 ≤ 0，即全黑）没有色度可言。返回**极大值**而不是 nan：
	// nan 会让"距离 ≥ 下限"恒假、红得查不出原因，而"两枚都黑"本来就该判成"不同色"，
	// 由亮度下界那条判据去管它（同 tests 里 chromaOf 的 REQUIRE 口径）。
	if (!p || !q)
		return std::numeric_limits<double>::max();
	return std::hypot(p->x - q->x, p->y - q->y);
}

bool procWallIsThin(const ProceduralPreset& wall) {
	const float w = wall.halfWidth;
	const float h = wall.halfHeight;
	const float t = wall.halfThickness;
	// 三个半轴互不相等（"墙"不是正方体的最低要求）
	if (w == h || w == t || h == t)
		return false;
	// 🔴 厚度方向 ≪ 另两个（1/10 档：0.05 对 4.0 / 2.5 差 80× / 50×）。只钉"互不相等"会放过
	// (4.0, 2.5, 2.0) 那种"厚砖"，而厚砖在画面里就是一块摆着的方木：既没有"两面正交"的凹角，
	// 也没有凹角该有的两面互相遮挡与互相反弹。
	if (!(t * kProcWallThinFactor < w) || !(t * kProcWallThinFactor < h))
		return false;
	// 竖直板的次序：宽 > 高 ≫ 厚（高若小于厚就不是"立着的墙"，而是躺在地上的一块板）
	return h < w && h > t;
}

bool procColorsAreSeparable(const ProceduralPresetTable& table) {
	for (size_t i = 0; i < table.presets.size(); ++i)
		for (size_t j = i + 1; j < table.presets.size(); ++j) {
			const glm::vec4& ca = table.presets[i].appearance.baseColor;
			const glm::vec4& cb = table.presets[j].appearance.baseColor;
			// 半边 ①：逐位不同（同色同参 = 两枚预设归并成一条材质资产，肉眼判据当场失效）
			if (!differsBitwise(ca, cb))
				return false;
			// 🔴 半边 ②：**色度**距离。只钉①会放过"同色相只差一档明暗"（把地面从 0.55 改成 0.50
			// 就绿了，而画面照样是一坨灰）。
			if (procChromaDistance(ca, cb) < kProcMinChromaDistance)
				return false;
		}
	return true;
}

bool procGroundIsDarkened(const ProceduralPresetTable& table) {
	const ProceduralPreset* ground = findPresetByRole(table, kProcRoleGround);
	// 没有地面 = 这条判据无从谈起，**不静默放行**（结构前提另由装载器与 usable 报）
	if (!ground)
		return false;
	const double g = procLuma(ground->appearance.baseColor);
	if (!(g >= kProcMinLuma))
		return false;  // 不许靠"把地面压黑"来通过"地面暗于其余每枚"
	for (const auto& p : table.presets) {
		if (&p == ground)
			continue;
		if (!(g * kProcGroundDarknessFactor <= procLuma(p.appearance.baseColor)))
			return false;
	}
	return true;
}

std::string checkProceduralPresetValues(const ProceduralPreset& p) {
	// 顺序 = 先几何后外观：几何违例（半轴 ≤ 0）会让产物是空网格，比颜色不合法更致命，
	// 且消息只报**第一条**违例（一次改一处，归因才不歧义）。
	// ⚠ C 数组而不是 `for (x : {...})`：后者要 `std::initializer_list`（modules 环境坑，同上）。
	using Check = std::string (*)(const ProceduralPreset&);
	const Check checks[]{checkGeometryValues, checkColorValues, checkMaterialValues, checkLumaFloor};
	for (const Check check : checks)
		if (const std::string why = check(p); !why.empty())
			return why;
	return {};
}

std::vector<std::string> checkProceduralPresetsUsable(const ProceduralPresetTable& table) {
	std::vector<std::string> why;
	// 前提守卫：对空 / 单元素集合的"两两"判据恒真 = 假绿（skill kdx-test-discipline 点名的病）
	if (table.presets.size() < 2u) {
		why.push_back(fmt::format("预设表只有 {} 枚，两两判据无从谈起（前提守卫，不放行）",
			table.presets.size()));
		return why;
	}
	if (!procColorsAreSeparable(table))
		why.push_back(fmt::format(
			"预设的颜色两两不可辨（逐位不同 **或** 色度距离 ≥ {} 至少一条不成立）——"
			"地面与盒同色会让盒顶面融进地面，判据载体失效",
			kProcMinChromaDistance));
	if (!procGroundIsDarkened(table))
		why.push_back(fmt::format(
			"地面没有明显暗于其余每枚（线性亮度须 ≤ 各自的 1/{}，且自身 ≥ {}）——"
			"地面贴白就没有可分辨的暗斑余量了",
			kProcGroundDarknessFactor, kProcMinLuma));
	for (const auto& p : table.presets)
		if (p.role == kProcRoleWall)
			if (const std::string one = thinnessViolation(p); !one.empty())
				why.push_back(one);
	return why;
}

}  // namespace Knodax
