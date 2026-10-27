module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <bit>

/**
 * test_procedural_presets —— `rgl/procedural_presets.cppm` 的闭式判据（**纯 CPU、零设备**，`just test` 就跑）
 *
 * ## 本文件的存在理由
 *
 * 预设是「转换 + 创作」里**创作**那一半，而创作最容易静默坏：几何参数少写一个 0.5、外观忘了上
 * （退回 glTF 缺省的**钝金属** metallic=1 / roughness=1）、类型名或去重键拼错一个字——三种都
 * **不报错、不崩**，只在画面上变成"一片黑"或"三枚球其实是三种东西"。而 `docs/rtgi_plan.md` §8.2
 * 的 GI 差分判据（球挪 ⟹ 暗斑跟着挪、暗斑外逐位不变）**整个建立在**「N 枚球 = 一份几何 + N 个
 * 实例」上；键一旦撞或分叉，先坏的是判据本身，而那时画面看着还挺满。
 *
 * ## 第二批（墙 + 地面）新增判据的存在理由：**画面必须肉眼可辨，否则判据载体不成立**
 *
 * 地面原先复用盒预设 ⟹ **同色**，而地面实测 p50 ≈ 216（近纯白）。后果不是"不好看"，是**误判**：
 * 盒子的顶面朝上、NdotL 与地面同为 0.80、albedo 又相同 ⟹ 顶面与地面**逐像素相同**，主 agent 把
 * "看不见顶面"读成"盒子缺面、渲染成开口壳"，白查一轮几何（几何侧另有闭式判据：三角形数 12 由
 * `tests/test_procedural_model.cppm` 钉死，36 顶点也逐位对账）。⟹ 本文件因此把"颜色分开"从
 * 审美升级成**判据**：四枚预设两两不同色（且分的是色度不是明度）+ 地面明显暗于其余三枚。
 * 这两条一旦漂回去，画面会**重新变成一张看不出边界的图**，而没有任何一行代码报错。
 *
 * ## 与上游两份判据的分工（三份各自独立，互不取数）
 *
 *   - `tests/test_procedural_geometry.cppm` = 生成器自己的三条光追依赖性质；
 *   - `tests/test_procedural_model.cppm`    = 转换器**搬运无损**（绕序 / UV 手性在产物上重跑）；
 *   - 本文件 = **预设的参数与外观**（哪枚几何、多大、什么键、什么颜色、能不能上传）。
 *   ⟹ 本文件**不重跑**绕序 / 手性（那是上面两份的活，重跑 = 同一判据三份副本，债-163 点名的病）。
 *
 * ## 期望值出处（全部独立闭式，**没有一条取被测码的输出**）
 *
 *   - 三角形数：盒 / 墙 / 地面 = 6 面 × 2 = **12**（`makeBox` 接口文档写明"顶点数 24（6 面 × 4）、
 *     三角形数 12"）；球 = `2·slices + (stacks−2)·slices·2`，代 32×48 手算 = 96 + 2880 = **2976**
 *     （公式出处 = `procedural_geometry::makeUVSphere` 接口文档写明的拓扑）。
 *     写成手算字面值而**不是**引用 `procPreset::kSphereTriangles`：那个常量自己也是公式算的，
 *     拿它当期望值就退化成"公式 == 公式"（恒真），公式与文档漂了看不出来。
 *   - 尺度：盒 / 地面顶点逐分量 min/max **逐位**等于 ±0.5；墙 = ±(4.0, 2.5, 0.05) 逐轴逐位
 *     （生成器只做 `面心 ± 半轴 × 单位轴` 的加减，`0 + h` 与 `0 - h` 都是**精确**的 float 加减
 *     ⟹ 0.05 虽不是二进制精确值，两侧仍是**同一个 float**，这里因此敢取等号）。
 *     保守包围球半径 = 盒对角线之半 `√3/2`（解析）；墙 = `√(4²+2.5²+0.05²)`（同一公式代数字）。
 *   - "不是钝金属"：`metallic` 必须**恰为** 0.0f——glTF 缺省 1.0 就是这条判据的反面，取等号才抓得住。
 *   - "看得清"：baseColor 的 Rec.709 亮度（线性域）≥ 0.10。
 *   - "分得开"：两两**色度距离** ≥ 0.10（色度 = 线性 RGB 除以自身和 ⟹ 与明度无关，见 `chromaOf`）。
 *     这条是"不是只靠明度"的机器化。当前实测最小两两距离 = 0.1349（地面 ↔ 盒），阈值留 35% 余量。
 *   - "地面压得住"：`luma(地面) × 2 ≤ 其余三枚各自`（**线性域数值比**，不用感知亮度——感知亮度是
 *     ACES + sRGB 之后的量，与 baseColor 之间没有比例关系）。当前实测最紧的一对比值 0.451
 *     （地面 0.1369 / 盒 0.3033），阈值 0.5 留 10% 余量。
 *
 * ## 🔴 变异红线声明（**全部实跑**，2026-10-28；工装 = `/tmp/opencode/mutate_presets.py`，
 * ## 读数落盘 = `/tmp/opencode/mutate_readings.txt` + 逐条失败原文 `/tmp/opencode/mut_<编号>.log`）
 *
 * 工装口径：进场**先重建再跑基线**（拿到构建 RC=0 之前不读任何测试输出）→ 逐条改坏 → 重建
 * `rgl_tests`（tests/ 是 EXCLUDE_FROM_ALL，`just build` 根本不编它）→ 跑
 * `--test-case="proc_presets*,scene_config：entities*"` → `cp` 还原 + `touch` + 核对 sha256 →
 * **重建 + 复跑基线**。基线 = **13 用例 / 18217 断言全绿**；11 条变异**每条还原后基线均 13/13 绿**。
 *
 *   变异（改哪一处）                  用例红  断言红在**哪一行**（本文件，除注明外）
 *   W1 墙外观 = 地面外观                 2     477 逐位不同 · 481 色度距离（配对 墙↔地面）· 504 地面≤墙/2
 *   W2 墙半轴三个相等（改**常量**）        3     334/336 常量对账 · 397/398 逐轴界 · 412-422 薄板全组
 *                                              · test_support:46（包围球 expectNear）
 *   W2b 墙半轴三个相等（改**调用点**）      1     397/398 + test_support:46 —— 常量没动 ⟹「薄板」不红，
 *                                              靠**几何级**判据兜住（与 W2 是两条腿，见下）
 *   W3 地面外观 = 盒外观（**原 bug**）     2     477/481（配对 盒↔地面）· 503/504/505 三条全红
 *   W4 地面抬亮到盒量级（**弱化**半边）      1     只红 503（色度仍够 ⟹ 与 W3 分工清楚，不是同一条）
 *   W5 墙几何写成单位盒                 2     427「墙 ≠ 盒的几何」· 397/398 + test_support:46
 *   W6 类型名 proc_wall → proc_wal        2     298「拼错不认领」的**反向**那条 · test_scene_config:471
 *   W7 墙键写成盒键                     1     286「四键两两不同」
 *   W8 查表删掉 ground 分支              2     269 正向锚点 REQUIRE · 562 确定性单例 REQUIRE
 *   P3 paintPreset 恒真早退（忘上外观）     3     442 metallic 退回 1.0 · 444 roughness · 477/481 颜色
 *                                              · 503-505 地面比 · 511/513/515 三枚互不相同
 *   P6 上传前对账改成恒放行               1     533 反向半边（畸形几何必须出消息）
 *
 * 🔴 **W2 与 W2b 是两条，不是同一条跑两遍**：「薄板」读的是**常量**，「尺度闭式」读的是**几何产物**。
 * 只跑 W2 会以为"改调用点没人管"，只跑 W2b 会以为"常量没人对账"——两条的读数集合**互不包含**
 * （W2 红 11 处、W2b 红 2 处）。对称判据的每一半边各要一条用例，同族的道理。
 *
 * 🔴 **P3 的第一版是等价变异，跑出来全绿**——这条比任何"红了"都值得记：条件我写成了
 *   `if (baseColor.a + metallic + roughness > 1e30f) return;`（**恒假** ⟹ 早退永不发生 ⟹ 外观照上
 *   ⟹ 与被测代码**逐位等价**），读数 13/13 全绿，看起来就像"外观判据无效"。真相是**变异本身没改
 *   行为**。⟹ 纪律：**"变异没红"有两种解释（判据无效 / 变异等价），必须先证明变异真的改了行为**
 *   ——这里把阈值换成 `-1e30f` 变成恒真，立刻 3 用例 / 10 断言红。把等价变异当成判据失效去"补
 *   判据"，就是在已经够用的防线上叠第三层，并且把真正的判据问题永久盖住。
 *
 * ⚠ P6 的第一版变异写成 `if (true) return {};` —— **编译不过**（`-Werror,-Wunused-parameter`：
 *   `model` 再也没被读过），拿到的是"构建红"而不是"判据红"。改成 `if (!model.primitives.empty()
 *   || true)` 才真正打出想打的那个性（恒放行）。记这条是为了别把"变异编不过"当成"判据抓住了它"。
 *
 * ⚠ W6 的读数值得单独读：它红的是**反向**用例（"拼错一个字母不认领"）而不是正向用例——因为
 *   `proceduralPresetOf(procPreset::kWallType)` 两侧都吃同一个常量，改名对它**结构性免疫**。
 *   ⟹ 一个只写正向用例的文件在 W6 下会全绿，而 scene.lua 里人写的那个字符串已经悄悄失效了。
 *   这就是 skill rgl-test-discipline 里"每条新逻辑要有阳性测试，而反向用例才是绊线的另一半"的实测样本。
 *
 * ⚠ 工装自己的两个坑（本轮实测各撞到一次）：① 解析失败点必须同时匹配 `ERROR:`（CHECK）**和**
 *   `FATAL ERROR:`（REQUIRE）——只匹配前者时，W8/P6 这类 REQUIRE 红会读成"红了但说不出红在哪行"；
 *   ② 备份/还原文件放**仓库外**（`/tmp/opencode/`），留在源码树里就是两个悬空的 `.mutbak`。
 *
 * ⚠ 本文件对"新增第五枚预设"的覆盖边界（如实记，别读成"全防"）：表 `allPresets()` 是**手写**的，
 *   新增预设却忘了进表 ⟹ 机器判据只有 `CHECK(presets.size() == 4u)` 这一条**枚数绊线**
 *   （它红的是"表长了但没更新这个字面值"，红不了"预设模块长了第五枚而表没长"）。真正的兜底是
 *   `tests/test_scene_config.cppm` 的白名单绊线按 `procPreset::k*Type` 常量拼配置——它同样要人
 *   加一行。写不出"枚举模块里的全部常量"这种断言（C++ 没有反射），这条缺口是**结构性的**。
 */
export module test_procedural_presets;

import rlstd;
import test_support;
import gltf_loader;             // GltfModel / GltfPrimitive（预设的产物类型）
import model_types_generated;   // ModelVertex（顶点字段读取）
import procedural_geometry;     // makeBox / makeUVSphere（反向用例与墙的闭式自己造一遍）
import procedural_model;        // makeProceduralModel + diagnoseUploadableModel（上传前对账）
import procedural_presets;

namespace RGL {
namespace {

using testing::expectNear;

/** 独立闭式期望值（**不引用被测常量**，理由见文件头「期望值出处」）。 */
constexpr uint32_t kWantBoxTriangles = 12u;
constexpr uint32_t kWantSphereTriangles = 2976u;  ///< 2·48 + (32−2)·48·2 = 96 + 2880
constexpr uint32_t kWantWallTriangles = 12u;      ///< 墙与盒同拓扑：6 面 × 2
constexpr uint32_t kWantGroundTriangles = 12u;    ///< 地面是单位盒：6 面 × 2
constexpr uint32_t kWantBoxMeshVertices = 24u;    ///< 生成器侧（未去索引）：6 面 × 4 顶点
constexpr float kWantHalfExtent = 0.5f;
constexpr double kWantBoxRadius = 0.86602540378443865;  ///< √3/2 = 单位盒对角线之半

/** 墙的三个半轴（手写字面值；`0.05f` 不是二进制精确值，但与被测常量是**同一个 float**）。 */
constexpr float kWantWallHalfWidth = 4.0f;
constexpr float kWantWallHalfHeight = 2.5f;
constexpr float kWantWallHalfThickness = 0.05f;
constexpr double kWantWallRadius = 4.7172555580549167;  ///< √(4² + 2.5² + 0.05²) = √22.2525

/** 预设枚数绊线（新增第五枚预设时这条**必须**跟着改，见文件头「覆盖边界」）。 */
constexpr size_t kPresetCount = 4u;

/** "分得开"的色度距离下限（线性 RGB 归一化平面上的欧氏距离，出处见文件头）。 */
constexpr double kMinChromaDistance = 0.10;

/** 一条预设用例（表驱动，四枚预设共用同一组断言，少写一份"忘了加第二条"的余地）。 */
struct PresetCase {
	std::string_view tag;      ///< 类型名（scene.lua 里人写的那个）
	std::string_view key;      ///< 期望的去重键
	const GltfModel* model;    ///< 预设模型本体
	uint32_t wantTriangles;    ///< 手算闭式三角形数（**不取被测常量**）
};

/** 色度坐标（线性 RGB 归一化后的前两个分量；见 `chromaOf`）。 */
struct Chromaticity {
	double x = 0.0;
	double y = 0.0;
};

/** 一个"标签 + 颜色"对（两两比较用；**按值**持有，避免引用到临时数组的元素）。 */
struct ColorCase {
	std::string_view tag;
	glm::vec4 color{0.0f, 0.0f, 0.0f, 1.0f};
};

/**
 * 全部预设（新增第五枚时本表**必须**加一条，否则新预设零判据；枚数绊线见「清单自洽」）。
 *
 * ⚠ 返回**值**而不是引用：表中 `model` 是指向静态存储期单例的指针，值拷贝安全；
 *   而"返回临时数组的元素引用"是悬空（生命周期延长只在**直接绑定**处生效，不随 return 传播）。
 */
std::array<PresetCase, kPresetCount> allPresets() {
	return {PresetCase{procPreset::kBoxType, procPreset::kBoxKey, &procBoxModel(), kWantBoxTriangles},
		PresetCase{procPreset::kSphereType, procPreset::kSphereKey, &procSphereModel(),
			kWantSphereTriangles},
		PresetCase{procPreset::kWallType, procPreset::kWallKey, &procWallModel(), kWantWallTriangles},
		PresetCase{procPreset::kGroundType, procPreset::kGroundKey, &procGroundModel(),
			kWantGroundTriangles}};
}

/** 取预设的唯一 primitive（单 primitive 是转换器的产物契约；越界即红而不是 UB）。 */
const GltfPrimitive& onlyPrim(const GltfModel& m, std::string_view tag) {
	INFO("预设 " << tag);
	REQUIRE(m.primitives.size() == 1u);
	return m.primitives[0];
}

/** 取预设唯一的 baseColor（`onlyPrim` 的便捷面；返回引用指向静态单例 ⟹ 不悬空）。 */
const glm::vec4& onlyBaseColor(const GltfModel& m, std::string_view tag) {
	return onlyPrim(m, tag).baseColor;
}

/** 顶点位置的逐分量 min/max（尺度判据用；盒 / 球 / 墙 / 地面共用）。 */
struct PosBounds {
	glm::vec3 lo{std::numeric_limits<float>::max()};
	glm::vec3 hi{std::numeric_limits<float>::lowest()};
};
PosBounds boundsOf(const std::vector<ModelVertex>& v) {
	PosBounds b;
	for (const auto& p : v)
		for (uint32_t a = 0; a < 3u; ++a) {
			b.lo[a] = std::min(b.lo[a], p.position[a]);
			b.hi[a] = std::max(b.hi[a], p.position[a]);
		}
	return b;
}

/** Rec.709 亮度（**线性域**：baseColorFactor 是线性量，不经 sRGB 解码）。 */
double luma(const glm::vec4& c) {
	return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
}

/**
 * 色度坐标 = 线性 RGB 除以自身三分量之和（取前两分量即够，和恒为 1 ⟹ 第三分量冗余）。
 *
 * 🔴 为什么"分得开"要钉**色度**而不是钉亮度差：除以自身和之后，颜色整体乘 2 或乘 0.25 都
 * **逐位不变** ⟹ 这个量里**没有明度**，剩下的正是"这是墙这是盒"所依赖的色相 + 饱和度。
 * 反过来，只钉"亮度差 ≥ 0.05"（第一批的写法）会放过"同色相只差一档明暗"，而**地面与盒原先
 * 坏掉的方式恰好是那个**：同色相同明度，逐像素相同。第一批那条断言已被本条替换——它与新调色板
 * 也冲突（盒与球的亮度差只有 0.060，色度距离却有 0.456：亮度差是更弱的判据，却会先红）。
 *
 * 分母恒 > 0：「外观在预设这一层」那条已先钉住三分量各自 > 0；这里再 REQUIRE 一次，免得判据
 * 自己退化成 0/0 = nan，而"距离 ≥ 0.10"对 nan 恒假、红得查不出原因。
 */
Chromaticity chromaOf(const glm::vec4& c) {
	const double s = static_cast<double>(c.r) + c.g + c.b;
	REQUIRE(s > 0.0);
	return Chromaticity{static_cast<double>(c.r) / s, static_cast<double>(c.g) / s};
}

/** 两色的色度距离（与明度无关的"看起来是不是同一种颜色"，见 `chromaOf`）。 */
double chromaDistance(const glm::vec4& a, const glm::vec4& b) {
	const Chromaticity p = chromaOf(a);
	const Chromaticity q = chromaOf(b);
	return std::hypot(p.x - q.x, p.y - q.y);
}

/**
 * 两个颜色的 RGB 三分量里**至少有一个**不同（逐位）。
 *
 * 为什么单独成函数而不是在 CHECK 里写 `a[0] != b[0] || a[1] != b[1] || ...`：doctest 的表达式
 * 分解器只吃**单个**二元比较，链式 `||` 会撞编译期 static_assert
 * 「Expression Too Complex Please Rewrite As Binary Comparison!」（实测踩过）。
 */
bool anyComponentDiffers(const glm::vec4& a, const glm::vec4& b) {
	for (uint32_t k = 0; k < 3u; ++k)
		if (std::bit_cast<uint32_t>(a[k]) != std::bit_cast<uint32_t>(b[k]))
			return true;
	return false;
}

/** 逐 float 位相同（"同一份数据"的判据，不是近似比较）。 */
bool bitwiseEqual(const std::vector<ModelVertex>& a, const std::vector<ModelVertex>& b) {
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		for (uint32_t k = 0; k < 3u; ++k) {
			if (std::bit_cast<uint32_t>(a[i].position[k]) != std::bit_cast<uint32_t>(b[i].position[k]))
				return false;
			if (std::bit_cast<uint32_t>(a[i].normal[k]) != std::bit_cast<uint32_t>(b[i].normal[k]))
				return false;
		}
	return true;
}

/**
 * 四枚预设的 baseColor（**按值**收集；颜色判据的唯一入口，四枚各一次调用，不经索引表）。
 *
 * ⚠ 定义位置必须在 `onlyBaseColor` 之后：匿名 namespace 内先声明后使用（顺序错了是编译错误，
 *   不是"能过但行为不同"，所以这里不需要额外判据钉它）。
 */
std::array<ColorCase, kPresetCount> allColors() {
	std::array<ColorCase, kPresetCount> out;
	out[0] = ColorCase{procPreset::kBoxType, onlyBaseColor(procBoxModel(), procPreset::kBoxType)};
	out[1] = ColorCase{procPreset::kSphereType,
		onlyBaseColor(procSphereModel(), procPreset::kSphereType)};
	out[2] = ColorCase{procPreset::kWallType, onlyBaseColor(procWallModel(), procPreset::kWallType)};
	out[3] = ColorCase{procPreset::kGroundType,
		onlyBaseColor(procGroundModel(), procPreset::kGroundType)};
	return out;
}

}  // namespace

TEST_CASE("proc_presets：清单自洽（类型名 → 键 → 模型 成对；四键两两不同；未知类型不认领）") {
	const auto presets = allPresets();
	// 枚数绊线：表长了 / 预设模块长了而这里没改 ⟹ 红（详见文件头「覆盖边界」）
	CHECK(presets.size() == 4u);
	std::array<std::string_view, kPresetCount> keys;
	for (size_t i = 0; i < presets.size(); ++i) {
		const PresetCase& c = presets[i];
		INFO("预设 " << c.tag);
		// 阳性锚点：表里每一枚都被查表认领，且键与模型本体**成对**（键错 = 两份几何 / 抢同一份）
		const auto got = proceduralPresetOf(c.tag);
		REQUIRE(got.has_value());
		CHECK(got->key == c.key);
		REQUIRE(got->model != nullptr);
		CHECK(got->model == c.model);
		// 键带 `builtin:` 前缀（与 `aaTarget::kModelKey` 同族约定）：去重表里"合成模型"与
		// "文件路径"两类键必须在**字面上**不可能相撞——真实模型路径永远不以 builtin: 开头。
		CHECK(got->key.substr(0, 8) == "builtin:");
		// 类型名 ≠ 键（两者进的地方不同：scene.lua 里人写的那个 vs UploadedAssets::modelOf）
		CHECK(c.tag != got->key);
		keys[i] = got->key;
	}
	// 🔴 **四键必须两两互不相同**：撞键 = 后一枚预设复用前一枚的几何与材质（"球摆三个位置"会
	// 变成"三个位置的盒"，而"地面换个颜色"直接失效），上传与注册两侧都不报错。
	// §8.2 的差分判据与"每个物体肉眼可辨"整个前提在这条上。
	for (size_t i = 0; i < keys.size(); ++i)
		for (size_t j = i + 1; j < keys.size(); ++j) {
			INFO("键下标 " << i << " vs " << j << "（表序 = allPresets：0=盒 1=球 2=墙 3=地面）");
			CHECK(keys[i] != keys[j]);
		}
	// 反向：非预设类型一律不认领（调用方据此回落 model / cube 分支）
	CHECK_FALSE(proceduralPresetOf("model").has_value());
	CHECK_FALSE(proceduralPresetOf("cube").has_value());
	CHECK_FALSE(proceduralPresetOf("aa_target").has_value());
	CHECK_FALSE(proceduralPresetOf("").has_value());
	// 反向：拼错一个字母不认领（W6 的常驻判据；另一半在 test_scene_config 的白名单绊线里）。
	// 四枚预设各配"少一笔 / 多一笔 / 换大小写"，形态照第一批。
	CHECK_FALSE(proceduralPresetOf("proc_spher").has_value());
	CHECK_FALSE(proceduralPresetOf("procbox").has_value());
	CHECK_FALSE(proceduralPresetOf("PROC_BOX").has_value());
	CHECK_FALSE(proceduralPresetOf("proc_wal").has_value());     // 墙：少一个 l
	CHECK_FALSE(proceduralPresetOf("proc_waall").has_value());   // 墙：多一个 a
	CHECK_FALSE(proceduralPresetOf("proc_walll").has_value());   // 墙：多一个 l
	CHECK_FALSE(proceduralPresetOf("PROC_WALL").has_value());    // 墙：大小写
	CHECK_FALSE(proceduralPresetOf("proc_groun").has_value());   // 地面：少一个 d
	CHECK_FALSE(proceduralPresetOf("proc_groundd").has_value()); // 地面：多一个 d
	CHECK_FALSE(proceduralPresetOf("proc_ground ").has_value()); // 地面：尾随空格（配置里最难看的错）
	// 表 ↔ 查表 双向自洽：表里每一枚都能被认领，且拿到的就是表里那个模型本体
	for (const auto& c : presets) {
		INFO("表项 " << c.tag);
		const auto again = proceduralPresetOf(c.tag);
		REQUIRE(again.has_value());
		CHECK(again->model == c.model);
	}
}

TEST_CASE("proc_presets：拓扑闭式（盒 / 墙 / 地面 12、球 2976 三角形；顶点数 = 三角形数 × 3）") {
	for (const auto& c : allPresets()) {
		INFO("预设 " << c.tag);
		const auto& prim = onlyPrim(*c.model, c.tag);
		CHECK(prim.triangleCount == c.wantTriangles);
		// 引擎的闭式契约：去索引展开 ⟹ 顶点数恰为三角形数 × 3（转换器与 loader 同口径）
		CHECK(prim.vertices.size() == static_cast<size_t>(c.wantTriangles) * 3u);
		CHECK(c.model->primitives.size() == 1u);
	}
	// 常量与独立闭式对账：常量写成公式/字面值，本断言写成**手算字面值** ⟹ 漂了就红（P2）
	CHECK(procPreset::kBoxTriangles == kWantBoxTriangles);
	CHECK(procPreset::kSphereTriangles == kWantSphereTriangles);
	CHECK(procPreset::kWallTriangles == kWantWallTriangles);
	CHECK(procPreset::kGroundTriangles == kWantGroundTriangles);
	CHECK(procPreset::kSphereStacks == 32u);
	CHECK(procPreset::kSphereSlices == 48u);
	// 墙的三个半轴：常量与手写字面值逐位对账（改半轴 = 改对外契约，必须在这里出声）
	CHECK(std::bit_cast<uint32_t>(procPreset::kWallHalfWidth)
		== std::bit_cast<uint32_t>(kWantWallHalfWidth));
	CHECK(std::bit_cast<uint32_t>(procPreset::kWallHalfHeight)
		== std::bit_cast<uint32_t>(kWantWallHalfHeight));
	CHECK(std::bit_cast<uint32_t>(procPreset::kWallHalfThickness)
		== std::bit_cast<uint32_t>(kWantWallHalfThickness));
	// 🔴 墙的数量闭式**直接对生成器本身**再算一遍（不经过预设）：makeBox 恒 6 面 × 2 = 12 三角形、
	// 6 面 × 4 = 24 顶点、索引 36。上面那三条常量对账只钉了"预设用的确实是这三个半轴"，
	// 本条钉"这三个半轴出来的确实是 12/24"——两条都在，"墙是 12 三角形"才有两条腿。
	const ProceduralMesh wallMesh
		= makeBox(kWantWallHalfWidth, kWantWallHalfHeight, kWantWallHalfThickness);
	CHECK(wallMesh.triangleCount() == kWantWallTriangles);
	CHECK(wallMesh.vertexCount() == kWantBoxMeshVertices);
	CHECK(wallMesh.indices.size() == static_cast<size_t>(kWantWallTriangles) * 3u);
}

TEST_CASE("proc_presets：尺度闭式（盒/地面张成 ±0.5³ / 球半径恒 0.5 / 墙张成 8×5×0.1）") {
	{
		INFO("盒");
		const auto& prim = onlyPrim(procBoxModel(), procPreset::kBoxType);
		const auto b = boundsOf(prim.vertices);
		for (uint32_t a = 0; a < 3u; ++a) {
			// 逐位取等：0.5 是二进制精确值，生成器只做加减 ⟹ 写成近似比较会放过"半轴算成 0.25"
			CHECK(std::bit_cast<uint32_t>(b.lo[a]) == std::bit_cast<uint32_t>(-kWantHalfExtent));
			CHECK(std::bit_cast<uint32_t>(b.hi[a]) == std::bit_cast<uint32_t>(kWantHalfExtent));
		}
		// 保守包围球 = 盒对角线之半（"装得下"与"不比闭式大"由 expectNear 的等式同时钉住）
		expectNear(procBoxModel().bounds.radius, kWantBoxRadius, 1e-6, 0.0);
		for (uint32_t a = 0; a < 3u; ++a)
			expectNear(procBoxModel().bounds.center[a], 0.0, 0.0, 1e-7);
	}
	{
		INFO("地面（与盒同为单位盒 ⟹ 同一条尺度闭式；形状靠实体 scale，见预设模块注释）");
		const auto& prim = onlyPrim(procGroundModel(), procPreset::kGroundType);
		const auto b = boundsOf(prim.vertices);
		for (uint32_t a = 0; a < 3u; ++a) {
			CHECK(std::bit_cast<uint32_t>(b.lo[a]) == std::bit_cast<uint32_t>(-kWantHalfExtent));
			CHECK(std::bit_cast<uint32_t>(b.hi[a]) == std::bit_cast<uint32_t>(kWantHalfExtent));
		}
		expectNear(procGroundModel().bounds.radius, kWantBoxRadius, 1e-6, 0.0);
	}
	{
		INFO("球");
		const auto& prim = onlyPrim(procSphereModel(), procPreset::kSphereType);
		// 球心在原点（生成器以原点为中心）⟹ 顶点到原点距离恒 = 半径
		for (const auto& v : prim.vertices) {
			const double d = std::sqrt(static_cast<double>(glm::dot(v.position, v.position)));
			// 容差 1e-7：生成器是 `r · 单位方向`，float 乘除的相对误差在 1e-8 量级；再大会放过
			// "半径少写一个 0"（0.5 → 0.05 差 10 倍），再小会把正常舍入判红。
			INFO("position = " << v.position[0] << ", " << v.position[1] << ", " << v.position[2]);
			CHECK(d <= 0.5 + 1e-7);
			CHECK(d >= 0.5 - 1e-7);
		}
		expectNear(procSphereModel().bounds.radius, 0.5, 1e-6, 0.0);
		for (uint32_t a = 0; a < 3u; ++a)
			expectNear(procSphereModel().bounds.center[a], 0.0, 0.0, 1e-7);
	}
	{
		INFO("墙（三个半轴逐轴对账：8m 宽 × 5m 高 × 10cm 厚）");
		const auto& prim = onlyPrim(procWallModel(), procPreset::kWallType);
		const auto b = boundsOf(prim.vertices);
		// 逐轴**不同**的期望值 ⟹ 顺带钉住"哪个半轴进哪个轴"（写成同一个 ±0.5 的循环就抓不到换轴，
		// 而换轴正是"墙躺平变成地板"的形态）
		const std::array<float, 3> want{
			{kWantWallHalfWidth, kWantWallHalfHeight, kWantWallHalfThickness}};
		for (uint32_t a = 0; a < 3u; ++a) {
			CHECK(std::bit_cast<uint32_t>(b.lo[a]) == std::bit_cast<uint32_t>(-want[a]));
			CHECK(std::bit_cast<uint32_t>(b.hi[a]) == std::bit_cast<uint32_t>(want[a]));
		}
		// 保守包围球 = 半轴平方和之根（盒对角线公式代数字）；球心仍在原点
		expectNear(procWallModel().bounds.radius, kWantWallRadius, 1e-6, 0.0);
		for (uint32_t a = 0; a < 3u; ++a)
			expectNear(procWallModel().bounds.center[a], 0.0, 0.0, 1e-7);
	}
}

TEST_CASE("proc_presets：墙是薄板（三半轴互不相等 + 厚度 ≪ 另两轴）且几何 ≠ 盒") {
	const float w = procPreset::kWallHalfWidth;
	const float h = procPreset::kWallHalfHeight;
	const float t = procPreset::kWallHalfThickness;
	// 三个半轴互不相等（"墙"不是正方体的最低要求）
	CHECK(w != h);
	CHECK(w != t);
	CHECK(h != t);
	// 🔴 厚度方向 ≪ 另两个（这里取 1/10 档：0.05 对 4.0 / 2.5 差 80× / 50×）——这条才是"它是墙
	// 不是盒"的判据。只钉"互不相等"会放过 (4.0, 2.5, 2.0) 那种"厚砖"，而厚砖在画面里就是一块
	// 摆着的方木：既没有"两面正交"的凹角，也没有凹角该有的两面互相遮挡与互相反弹。
	CHECK(t * 10.0f < w);
	CHECK(t * 10.0f < h);
	// 竖直板的形状次序：宽 > 高 ≫ 厚（高若小于厚就不是"立着的墙"，而是躺在地上的一块板）
	CHECK(h < w);
	CHECK(h > t);
	// 🔴 墙 ≠ 盒的几何（逐位比较顶点）：撞成同一份 ⟹ "墙"这枚预设白加，而**画面照样满**
	//（盒拉大成墙那么宽，看着也像一面墙），只有逐位比较抓得住。
	const auto& boxPrim = onlyPrim(procBoxModel(), procPreset::kBoxType);
	const auto& wallPrim = onlyPrim(procWallModel(), procPreset::kWallType);
	CHECK_FALSE(bitwiseEqual(boxPrim.vertices, wallPrim.vertices));
	// 🔴 上面那条的**反向对照**（阳性锚点）：地面**故意**与盒同几何（形状靠实体 scale，见
	// `procGroundModel` 的注释），所以同一条比较对地面必须为**真**。没有这一条，"墙 ≠ 盒"红与
	// "bitwiseEqual 恒真"长得一模一样，判据就失去了意义（skill rgl-test-discipline：辅助函数
	// 也要有独立判据）。两条一起把 helper 钉死在"真能分辨同与不同"。
	const auto& groundPrim = onlyPrim(procGroundModel(), procPreset::kGroundType);
	CHECK(bitwiseEqual(boxPrim.vertices, groundPrim.vertices));
}

TEST_CASE("proc_presets：外观在预设这一层（四枚都不是钝金属缺省）") {
	for (const auto& c : allPresets()) {
		INFO("预设 " << c.tag);
		const auto& prim = onlyPrim(*c.model, c.tag);
		// 🔴 **恰为 0.0f**：glTF 的 metallic 缺省是 1.0（钝金属），预设忘了上外观就退回它。
		// 取等号而不是"小于某个阈值"：这条抓的是"忘了改"，不是"改得不够亮"。
		CHECK(prim.metallic == 0.0f);
		CHECK(prim.roughness > 0.0f);
		CHECK(prim.roughness < 1.0f);
		// 看得清：线性 baseColor 的 Rec.709 亮度不许接近黑（0.10 ≈ sRGB 0.35，肉眼可辨的深灰）。
		// ⚠ 这条下界与「地面明显暗于其余三枚」是一对：地面压到 0.137，再往下压就撞这条。
		CHECK(luma(prim.baseColor) >= 0.10);
		CHECK(prim.baseColor.a == 1.0f);
		for (uint32_t a = 0; a < 3u; ++a) {
			CHECK(prim.baseColor[a] > 0.0f);
			CHECK(prim.baseColor[a] <= 1.0f);
		}
		// 走 PBR 路（unlit = 本色直出，摆出来看不出光照方向，而本场景要的正是明暗与影子）
		CHECK(prim.unlit == false);
		CHECK(prim.alphaModeBlend == false);
		CHECK(prim.alphaModeMask == false);
		// 封闭实体：双面 = 背面也画，而盒/球/墙/地面都是**朝外**的封闭体，双面只会浪费并掩盖绕序错
		CHECK(prim.doubleSided == false);
		// 无贴图 ⟹ 回落白纹理，baseColor 才是屏幕上真正看到的颜色（上面那组外观判据的前提）
		CHECK(prim.hasUv == true);
		CHECK(prim.baseColorTextureIndex == -1);
		CHECK(prim.emissive == glm::vec3(0.0f));
	}
}

TEST_CASE("proc_presets：四枚预设颜色两两不同（分的是色度不是明度——「又同色了」的绊线）") {
	// 前提守卫：四枚都在（对空集合的两两循环恒真 = 假绿，skill rgl-test-discipline 点名的病）
	const auto colors = allColors();
	REQUIRE(colors.size() == 4u);
	for (size_t i = 0; i < colors.size(); ++i)
		for (size_t j = i + 1; j < colors.size(); ++j) {
			// INFO 只打**下标**：本构建的 doctest 把 string_view / std::string 都渲染成字节数组
			// （实测：`{112,114,111,99,95,119,97,108,108}`），归因要人手解 ASCII；下标 + 图例直接可读。
			INFO("预设下标 " << i << " ↔ " << j << "（表序 = allPresets：0=盒 1=球 2=墙 3=地面）");
			// 半边 ①：逐位不同。`AssetTable::addMaterial` 是 find-or-add（字段全等 = 同一条材质
			// 资产），同色同参 ⟹ 两枚预设归并成一条材质，"这是墙这是盒"这个肉眼判据当场失效。
			CHECK(anyComponentDiffers(colors[i].color, colors[j].color));
			// 🔴 半边 ②：**色度**距离。只钉①会放过"同色相只差一档明暗"（把地面从 0.55 改成 0.50
			// 就绿了，而画面照样是一坨灰）；只钉亮度差又会反过来把"同色相不同明度"判成合格。
			// 色度距离与明度无关 ⟹ 它抓的正是"墙/盒/球靠色相分开"这句话。
			CHECK(chromaDistance(colors[i].color, colors[j].color) >= kMinChromaDistance);
		}
	// 阳性对照（反向的反向）：同一枚预设与自己比，色度距离**恰为 0**、三分量**不**逐位不同。
	// 没有这两条，上面那组判据在"chromaDistance 恒返回 9"或"anyComponentDiffers 恒返回 true"
	// 这种坏 helper 下会全绿。
	CHECK(chromaDistance(colors[0].color, colors[0].color) == 0.0);
	CHECK_FALSE(anyComponentDiffers(colors[0].color, colors[0].color));
}

TEST_CASE("proc_presets：地面明显暗于其余三枚（线性域数值比，不用感知亮度）") {
	const double ground = luma(onlyBaseColor(procGroundModel(), procPreset::kGroundType));
	const double box = luma(onlyBaseColor(procBoxModel(), procPreset::kBoxType));
	const double wall = luma(onlyBaseColor(procWallModel(), procPreset::kWallType));
	const double sphere = luma(onlyBaseColor(procSphereModel(), procPreset::kSphereType));
	// 前提守卫：三枚参照物都不是黑的（否则"地面暗于其余三枚"可以由"其余三枚全黑"达成）
	CHECK(box > 0.10);
	CHECK(wall > 0.10);
	CHECK(sphere > 0.10);
	// 🔴 地面必须**明显**暗，不是"略暗"：本场景的观测量是"球投在地面上的暗斑"，而地面原先实测
	// p50 ≈ 216（近纯白）⟹ 暗斑没有可分辨的下行余量，盒顶面也融了进去。取 1/2 档 = 一档曝光。
	// ⚠ 用线性域数值比而不是感知亮度：感知亮度是 ACES + sRGB 之后的量，与 baseColor 之间没有
	// 比例关系（闭式解探针因此把比较域定在观测域，见 tools/imgqa）。
	CHECK(ground * 2.0 <= box);
	CHECK(ground * 2.0 <= wall);
	CHECK(ground * 2.0 <= sphere);
	// 但地面不许暗到"看不见"：下界与上面的比值上界同时成立 ⟹ 地面落在"中灰偏暗"这条带里，
	// 而不是靠压黑地面来通过"暗于其余三枚"。
	CHECK(ground >= 0.10);
	// 三枚参照物彼此**不许**同色（否则"地面暗于其余三枚"可以由"其余三枚其实是一枚"达成）
	CHECK(anyComponentDiffers(onlyBaseColor(procBoxModel(), procPreset::kBoxType),
		onlyBaseColor(procSphereModel(), procPreset::kSphereType)));
	CHECK(anyComponentDiffers(onlyBaseColor(procBoxModel(), procPreset::kBoxType),
		onlyBaseColor(procWallModel(), procPreset::kWallType)));
	CHECK(anyComponentDiffers(onlyBaseColor(procSphereModel(), procPreset::kSphereType),
		onlyBaseColor(procWallModel(), procPreset::kWallType)));
}

TEST_CASE("proc_presets：上传前对账两半边（预设非空 = 阳性；畸形几何的空模型必须出消息）") {
	// 半边 ①（阳性锚点）：**四枚预设都可上传**。这条就是"空模型不会走到 uploadModelMeshes"的
	// 机器判据——预设参数是编译期常量，只要它非空，接线层那道闸在正常路径上永不触发。
	for (const auto& c : allPresets()) {
		INFO("预设 " << c.tag);
		CHECK_FALSE(diagnoseUploadableModel(*c.model, c.key).has_value());
	}
	// 半边 ②（反向）：判据**不是恒 nullopt**。畸形几何 → 转换器返回空模型 → 对账必须出声，
	// 且消息点名是哪个键（否则启动日志里只有一句"空模型"，归因要人猜）。
	// 造法：makeBox 任一半轴 ≤ 0 → 空网格（procedural_geometry 的既定出口）→ 空模型。
	const ProceduralMesh degenerate = makeBox(0.0f, 0.5f, 0.5f);
	REQUIRE(degenerate.indices.empty());
	const GltfModel empty = makeProceduralModel(degenerate);
	REQUIRE(empty.primitives.empty());
	const auto why = diagnoseUploadableModel(empty, "builtin:proc_box");
	REQUIRE(why.has_value());
	CHECK(why->find("builtin:proc_box") != std::string::npos);
	CHECK(why->find("空模型") != std::string::npos);
	// 另一条畸形出口（球：半径 ≤ 0）走同一条对账 ⟹ 证明判据吃的是"模型空不空"，不是"哪个预设"
	const GltfModel emptySphere = makeProceduralModel(makeUVSphere(0.0f, 32u, 48u));
	REQUIRE(emptySphere.primitives.empty());
	CHECK(diagnoseUploadableModel(emptySphere, "builtin:proc_sphere").has_value());
	// 墙的畸形出口：三个半轴里**任一个** ≤ 0 都是空网格 ⟹ 薄板的"薄"若被写成 0，会在上传前被
	// 拦下，而不是摆出一面隐形的墙（这条也是"厚度不许取 0"的常驻判据，见 kWallHalfThickness）。
	const ProceduralMesh zeroThickness = makeBox(kWantWallHalfWidth, kWantWallHalfHeight, 0.0f);
	REQUIRE(zeroThickness.indices.empty());
	const GltfModel emptyWall = makeProceduralModel(zeroThickness);
	REQUIRE(emptyWall.primitives.empty());
	CHECK(diagnoseUploadableModel(emptyWall, "builtin:proc_wall").has_value());
	// 反向的反向：非空模型（哪怕键是空串）一律放行——
	// 判据不许顺手扩大射程去管"三角形太少"之类它不负责的事
	CHECK_FALSE(diagnoseUploadableModel(procBoxModel(), "").has_value());
}

TEST_CASE("proc_presets：确定性单例（同预设两次取到同一份数据；四枚是四个不同对象）") {
	// 首调合成 + 函数内 static ⟹ 同一地址；"同地址"是"只上传一份几何"的**进程内**证据
	CHECK(&procBoxModel() == &procBoxModel());
	CHECK(&procSphereModel() == &procSphereModel());
	CHECK(&procWallModel() == &procWallModel());
	CHECK(&procGroundModel() == &procGroundModel());
	const auto presets = allPresets();
	for (const auto& c : presets) {
		INFO("预设 " << c.tag);
		const auto again = proceduralPresetOf(c.tag);
		REQUIRE(again.has_value());
		CHECK(again->model == c.model);
		// 内容逐位相同（防"每次重新合成"的改法：地址不同但内容相同也照样是两份几何）
		CHECK(bitwiseEqual(c.model->primitives[0].vertices, again->model->primitives[0].vertices));
		CHECK(c.model->primitives.size() == 1u);
	}
	// 四枚预设是**四个不同地址**（两两不同 ⟹ "四枚"不是四个别名；这条与"四键两两不同"是
	// 两个独立的失效面：键不同而地址相同 = 查表把两型指到同一个模型）
	for (size_t i = 0; i < presets.size(); ++i)
		for (size_t j = i + 1; j < presets.size(); ++j) {
			INFO("预设下标 " << i << " vs " << j << "（表序 = allPresets：0=盒 1=球 2=墙 3=地面）");
			CHECK(presets[i].model != presets[j].model);
		}
}

}  // namespace RGL
