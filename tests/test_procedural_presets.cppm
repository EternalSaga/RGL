module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <bit>

/**
 * test_procedural_presets —— `kdx/procedural_presets.cppm` 的闭式判据（**纯 CPU、零设备**，`just test` 就跑）
 *
 * ## 本文件的存在理由
 *
 * 预设是「转换 + 创作」里**创作**那一半，而创作最容易静默坏：几何参数少写一个 0.5、外观忘了上
 * （退回 glTF 缺省的**钝金属** metallic=1 / roughness=1）、类型名或去重键拼错一个字——三种都
 * **不报错、不崩**，只在画面上变成"一片黑"或"三枚球其实是三种东西"。而 `docs/rtgi_plan.md` §8.2
 * 的 GI 差分判据（球挪 ⟹ 暗斑跟着挪、暗斑外逐位不变）**整个建立在**「N 枚球 = 一份几何 + N 个
 * 实例」上；键一旦撞或分叉，先坏的是判据本身，而那时画面看着还挺满。
 *
 * ## 🔴 刀 4b-0 之后：判据的**输入**换成了加载值，判据本身一条没少
 *
 * 参数从 C++ constexpr 搬进 `kdx/data/presets/procedural_presets.lua` 之后，本文件原先读常量的那几条
 * （「四枚颜色两两不同（色度距离）」、「地面明显暗于其余三枚」、「墙是薄板」）**必须改成对实际
 * 加载进来的值跑同一条检查**。这不是收尾工作，是本刀的全部风险：值一旦来自档而判据还读常量，
 * 改档把地面调回纯白 ⟹ 测试照样绿 ⟹ **那等于把判据删了**，比不做更糟。
 * ⟹ 现在每条判据都吃 `procPresets()`（装载值）或**装载值的产物**（模型顶点 / 材质字段），
 * 本文件里**没有任何一个几何或外观的字面常量**——只有闭式期望值（下面「期望值出处」）。
 *
 * 与启动期校验的分工：`checkProceduralPresetsUsable`（同一个 `procedural_preset_data` 模块）
 * 跑在真实加载值上、违反即抛 ⟹ "档被人改坏"在**启动日志**里出声，而不只在测试里。
 * 本文件另钉一条「内置档过可用性判据」（= 那条启动校验今天确实不会响），两半边都在。
 *
 * ## 与上游三份判据的分工（四份各自独立，互不取数）
 *
 *   - `tests/test_procedural_geometry.cppm`      = 生成器自己的三条光追依赖性质；
 *   - `tests/test_procedural_model.cppm`         = 转换器**搬运无损**（绕序 / UV 手性在产物上重跑）；
 *   - `tests/test_procedural_preset_data.cppm`   = **装载器本身**（三态出口、非法输入必须炸、判据 helper）；
 *   - 本文件 = **预设的参数与外观**（哪枚几何、多大、什么键、什么颜色、能不能上传）。
 *   ⟹ 本文件**不重跑**绕序 / 手性（那是上面两份的活，重跑 = 同一判据三份副本，债-163 点名的病）。
 *
 * ## 期望值出处（全部独立闭式，**没有一条取被测码的输出**）
 *
 *   - 三角形数：盒 / 墙 / 地面 = 6 面 × 2 = **12**（`makeBox` 接口文档写明"顶点数 24（6 面 × 4）、
 *     三角形数 12"）；球 = `2·slices + (stacks−2)·slices·2`，代 32×48 手算 = 96 + 2880 = **2976**
 *     （公式出处 = `procedural_geometry::makeUVSphere` 接口文档写明的拓扑）。
 *     写成手算字面值而**不是**引用加载值：加载值自己也是档里抄来的，拿它当期望值就退化成
 *     "档 == 档"（恒真），档与文档漂了看不出来。
 *   - 尺度：盒 / 地面顶点逐分量 min/max **逐位**等于 ±0.5；墙 = ±(4.0, 2.5, 0.05) 逐轴逐位
 *     （生成器只做 `面心 ± 半轴 × 单位轴` 的加减，`0 + h` 与 `0 - h` 都是**精确**的 float 加减
 *     ⟹ 0.05 虽不是二进制精确值，两侧仍是**同一个 float**，这里因此敢取等号）。
 *     保守包围球半径 = 盒对角线之半 `√3/2`（解析）；墙 = `√(4²+2.5²+0.05²)`（同一公式代数字）。
 *     ⚠ 这些手写字面值**同时**与加载值对账（`CHECK(加载值 == 手写字面值)`）⟹ 改档会红在这里，
 *     而不是只有"薄板"那条结构性判据红。
 *   - "不是钝金属"：`metallic` 必须**恰为** 0.0f——glTF 缺省 1.0 就是这条判据的反面，取等号才抓得住。
 *   - "看得清"：baseColor 的 Rec.709 亮度（线性域）≥ 0.10。
 *   - "分得开"：两两**色度距离** ≥ 0.10（色度 = 线性 RGB 除以自身和 ⟹ 与明度无关，见 `chromaOf`）。
 *     这条是"不是只靠明度"的机器化。当前实测最小两两距离 = 0.1349（地面 ↔ 盒），阈值留 35% 余量。
 *   - "地面压得住"：`luma(地面) × 2 ≤ 其余每枚各自`（**线性域数值比**，不用感知亮度——感知亮度是
 *     ACES + sRGB 之后的量，与 baseColor 之间没有比例关系）。当前实测最紧的一对比值 0.451
 *     （地面 0.1369 / 盒 0.3033），阈值 0.5 留 10% 余量。
 *
 * ## 🔴 变异红线声明（**全部实跑**，2026-10-28；工装 = `/tmp/opencode/mutate_4b0.py`，
 * ## 读数落盘 = `/tmp/opencode/mut4b0_readings.txt`，逐条失败原文 `/tmp/opencode/mut4b0_last_test.log`
 * ## 与启动侧原文 `/tmp/opencode/mut4b0_last_engine.log`）
 *
 * 工装口径：进场**先重建再跑基线**（拿到构建 RC=0 之前不读任何测试输出）→ 逐条改**数据档** →
 * 跑 `--test-case="proc_presets*,proc_preset_data*,scene_config：entities*"` → `cp` 还原 + `touch`
 * + 核对 sha256 → **重建 + 复跑基线**。⚠ 本刀的变异对象是**数据档**（不是 C++ 源），而数据档是
 * **运行期**读的 ⟹ 改档**不需要重编**就生效；M-U1 改 C++ 侧，那条（及其还原）要重建。
 * 基线 = **28 用例 / 18751 断言全绿**（本刀子集，`just test` 的 `--test-suite-exclude=gpu` 下跑
 * `--test-case="proc_presets*,proc_preset_data*,scene_config：entities*"`）；
 * **5 条变异每条还原后基线均 rc=0 红行数=0**。
 *
 *   变异（改哪一处）                     测试红在**哪条断言**                启动侧（引擎冒烟）
 *   M-A1 地面外观 = 盒外观（**原 bug**）  本文件「预设颜色两两不同」的        `smoke rc=1` +
 *                                        `anyComponentDiffers(盒, 地面)` 与   `错误: … 可用性判据失败
 *                                        `chromaDistance(盒, 地面) ≥ 0.10` ·  …两两不可辨…地面没有
 *                                        `procColorsAreSeparable(loaded())` · 明显暗于其余每枚…`
 *                                        「地面明显暗」的三条
 *                                        `ground × 2 ≤ box/wall/sphere` ·
 *                                        `procGroundIsDarkened(loaded())` ·
 *                                        「内置档过启动期判据」的 `why.empty()` ·
 *                                        preset_data 的内置档逐位对账两条
 *   M-A2 墙 halfHeight ← halfWidth        「墙是薄板」的 `w != h` 与 `h < w` ·  `smoke rc=1` +
 *                                        `procWallIsThin(wantRole("wall"))` ·  `错误: … 墙 'proc_wall'
 *                                        「内置档过启动期判据」·               不是薄板…实得 (4, 4, 0.05)`
 *                                        preset_data 的 `halfHeight == 2.5f`
 *   M-A3 删掉档里地面一枚                 preset_data 五条"装载必须成功"的     `smoke rc=1` +
 *                                        REQUIRE 红 + 本文件「清单自洽」的     `错误: [ConfigLoadFailed] …
 *                                        查表 REQUIRE ×9                       必须**恰好一枚** role =
 *                                                                               "ground"…实得 0 枚`
 *   M-A4 把档路径改错（改名数据档）        preset_data 的"文件在场"探针 +       `smoke rc=1` +
 *                                        同上五条装载红 + 查表 ×9              `错误: … 数据档打不开
 *                                                                               （缺失 / 路径错 / 无读权限）`
 *   M-U1 可用性判据恒放行（C++ 侧）        preset_data 六条**反半** ·            （不测：本条判的是
 *                                        本文件 broken 副本那条反半             "判据是不是空壳"）
 *                                        （`CHECK_FALSE(usable(...).empty())`）
 *
 * ⚠ **本文件故意不抄行号**：上一批在这里抄了行号，本刀改了文件头注释 ⟹ 那些号**当场全漂**
 *   （实测漂了一次）。断言文本 + 用例名同样能定位"红在哪一行"，而它不会随每次编辑失效。
 *   逐条带行号的原文在 `/tmp/opencode/mut4b0_readings.txt`（本轮读数的原始落盘物）。
 *
 * 🔴 **M-A1 的第一版读数是"测试红了但红得没道理"，值得记**：那三条颜色判据当时吃的是
 *   `procPresets()`，而它**先抛**（启动校验）⟹ 用例"因异常而红"，本文件那条两两比较**根本没跑到**。
 *   这恰好是 brief 命门的**镜像形态**：不是"只有启动响、测试不响"，而是"测试被启动带着响"——
 *   两种都证明不了判据搬到了加载值上。⟹ 判据改吃 `loadProceduralPresetData()`（装载值、**不跑**
 *   可用性判据），两侧各自独立出声；改完 M-A1 才出现上面那 12 行**断言级**的读数。
 *   纪律：**"测试红了"不是终点，要读"红在哪一条断言"**（skill kdx-test-discipline）。
 *
 * 🔴 **M-U1 的正半刻意不红**（内置档过判据那条在"恒放行"下当然通过）——红的是六条反半。
 *   这正是"判据不是空壳"的机器化：把判据删掉 ⟹ 只有反半会红；若正反都不红，那条判据就是摆设。
 *
 * ⚠ 工装自己的两条：① 构建失败必须**重试**（旧 build 2 的 #170099 随机崩溃；2026-11-12 的
 *   build 3 已修，但工装仍保留 4 次重试 + "真编译错误不重试"的区分，供未打补丁的机器）；
 *   ② 还原一律 `cp` + `touch` + sha256 核对
 *   （`mv` 会保留备份自己的旧 mtime ⟹ ninja 判定无需重编，是"回滚了仍红"的经典假红）。
 */
export module test_procedural_presets;

import kdxstd;
import test_support;
import gltf_loader;             // GltfModel / GltfPrimitive（预设的产物类型）
import model_types_generated;   // ModelVertex（顶点字段读取）
import procedural_geometry;     // makeBox / makeUVSphere（反向用例与墙的闭式自己造一遍）
import procedural_model;        // makeProceduralModel + diagnoseUploadableModel（上传前对账）
import procedural_preset_data;  // 刀 4b-0：加载值 + 判据阈值（与启动校验同一组数）
import procedural_presets;
import physics_presets;       // physicsShapeOfPreset（2026-11-20 起住物理侧；与渲染几何同一份加载值）
import physics_types;           // physicsShapeOfPreset 的产物（PhysicsShape / PhysicsShapeKind）

namespace Knodax {
namespace {

using testing::expectNear;


/**
 * 内置数据档路径（**测试侧**）：kdx_tests 的 CWD 不是 `build/kdx/`，所以引擎那条
 * CWD 相对路径在这里必然打不开 ⟹ 用编译期宏（源树绝对路径，定义在 tests/CMakeLists.txt，
 * 形态照 KDX_GATE_LINT_GOLDEN_DIR）**并在首次装载之前**把它送进装载器。
 *
 * 🔴 每个用到内置档的用例**第一行**都要调它（幂等）。忘记调的用例会在第一次装载时报
 * "数据档打不开（data/presets/procedural_presets.lua）"——红得清楚，不会假绿。
 * @return 源树绝对路径；宏没注入 = 直接 FAIL（构建配置漂了，不是"测试环境问题"）
 */
std::string_view builtinDataPath() {
#ifndef KDX_PROCEDURAL_PRESET_DATA
	FAIL("KDX_PROCEDURAL_PRESET_DATA 编译期宏没传（应由 tests/CMakeLists.txt 指向源树 kdx/data/）"
		"——引擎侧没有这个宏是**有意的**（它按 CWD 相对路径读），别去 kdxbase 里加");
#else
	setProceduralPresetDataPathForTest(KDX_PROCEDURAL_PRESET_DATA);
	return proceduralPresetDataPath();
#endif
}

/** 独立闭式期望值（**不引用被测常量、也不引用加载值**，理由见文件头「期望值出处」）。 */
constexpr uint32_t kWantBoxTriangles = 12u;
constexpr uint32_t kWantSphereTriangles = 2976u;  ///< 2·48 + (32−2)·48·2 = 96 + 2880
constexpr uint32_t kWantWallTriangles = 12u;      ///< 墙与盒同拓扑：6 面 × 2
constexpr uint32_t kWantBoxMeshVertices = 24u;    ///< 生成器侧（未去索引）：6 面 × 4 顶点
constexpr float kWantHalfExtent = 0.5f;
constexpr double kWantBoxRadius = 0.86602540378443865;  ///< √3/2 = 单位盒对角线之半
constexpr uint32_t kWantSphereStacks = 32u;
constexpr uint32_t kWantSphereSlices = 48u;
constexpr float kWantSphereRadius = 0.5f;

/** 墙的三个半轴（手写字面值；`0.05f` 不是二进制精确值，但与生成器算出的是**同一个 float**）。 */
constexpr float kWantWallHalfWidth = 4.0f;
constexpr float kWantWallHalfHeight = 2.5f;
constexpr float kWantWallHalfThickness = 0.05f;
constexpr double kWantWallRadius = 4.7172555580549167;  ///< √(4² + 2.5² + 0.05²) = √22.2525

/** 预设枚数绊线（新增第五枚预设时这条**必须**跟着改，见「清单自洽」里的说明）。 */
constexpr size_t kPresetCount = 4u;

/** 表下标语义（数据档登记序 = 加载序；只用于 INFO 归因，不用于取数）。 */
constexpr std::string_view kTableLegend = "0=盒 1=球 2=墙 3=地面";

/** 一条预设用例（表驱动，全部预设共用同一组断言，少写一份"忘了加第二条"的余地）。 */
struct PresetCase {
	std::string_view tag;        ///< 类型名（scene.lua 里人写的那个）= **加载值**
	std::string_view key;        ///< 期望的去重键 = **加载值**
	const GltfModel* model;      ///< 预设模型本体
	uint32_t wantTriangles;      ///< 手算闭式三角形数（**不取加载值**）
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
 * 装载值（**不经** `procPresets()` 的可用性校验）。
 *
 * 🔴 为什么不用 `procPresets()`：它在装载失败/判据失败时**抛**。若本文件的颜色判据吃它，
 * 变异 M-A1（地面 = 盒同色）下这些用例会"因抛异常而红"——**看起来红了，但红的是启动校验，
 * 不是本文件那条两两比较**（brief 的命门正是"如果只有启动响、测试不响，说明判据还留在常量侧"；
 * 反过来"测试只是被启动校验带着红"同样证明不了判据搬过来了）。
 * ⟹ 判据吃 `loadProceduralPresetData()`（装载值、不跑可用性判据），
 * 与启动校验（`procPresets()` 抛）**各自独立**地对同一份档出声。
 */
const ProceduralPresetTable& loaded() {
	static const ProceduralPresetTable table = [] {
		auto got = loadProceduralPresetData();
		// 装载本身失败（文件缺失 / 语法错 / 结构错）才是这里该报的形态；值不合法**不该**红在这条
		REQUIRE(got.has_value());
		return std::move(*got);
	}();
	return table;
}

/**
 * 取一枚预设的模型本体，装载缺失即 REQUIRE 红（债-166）。
 *
 * 🔴 为什么不写 `proceduralPresetOf(type)` 之后直接 `->model`：对空 optional 解引用是 UB。产品侧一旦返回空
 * （数据档缺项 / 前缀判断改了 / 装载失败），测试二进制的表现是**段错误 rc=-11** 而不是 doctest 红
 * ——崩溃会连带吞掉同一次运行里其余用例的读数与汇总，"哪些用例过了"变成未知。
 * REQUIRE 之后再取值，保证"缺预设"永远是一条可读的红行。
 *
 * @param type 预设类型名
 * @return 模型本体（进程内静态单例，只读）
 */
const GltfModel& requireModel(std::string_view type) {
	const auto preset = proceduralPresetOf(type);
	REQUIRE_MESSAGE(preset.has_value(), "预设缺失: " << type);
	REQUIRE(preset->model != nullptr);
	return *preset->model;
}

/**
 * 全部预设（**逐条来自加载值**；三角形数才是手算闭式）。
 *
 * ⚠ 返回**值**而不是引用：表中 `model` 是指向静态存储期单例的指针，值拷贝安全；
 *   而"返回临时数组的元素引用"是悬空（生命周期延长只在**直接绑定**处生效，不随 return 传播）。
 * ⚠ 三角形数按**加载到的 shape** 选手算字面值：形状是加载值、拓扑是生成器的结构性质
 *   （盒/墙恒 12、球恒 `2·slices + (stacks−2)·slices·2`），后者与参数值无关，见文件头。
 */
std::vector<PresetCase> allPresets() {
	std::vector<PresetCase> out;
	const auto& table = loaded();
	out.reserve(table.presets.size());
	for (size_t i = 0; i < table.presets.size(); ++i) {
		const ProceduralPreset& p = table.presets[i];
		uint32_t want = kWantBoxTriangles;
		if (p.shape == ProcShapeKind::uvSphere)
			want = kWantSphereTriangles;
		out.push_back(PresetCase{p.type, p.key, &requireModel(p.type), want});
	}
	return out;
}

/** 按 type 取加载到的那枚预设（找不到即 REQUIRE 红——"少一枚预设"的常驻判据）。 */
const ProceduralPreset& want(std::string_view type) {
	const auto it = std::ranges::find(loaded().presets, type, &ProceduralPreset::type);
	REQUIRE(it != loaded().presets.end());
	return *it;
}

/** 按角色取加载到的那枚预设（判据对象的唯一取法，与启动校验同源）。 */
const ProceduralPreset& wantRole(std::string_view role) {
	const ProceduralPreset* p = findPresetByRole(loaded(), role);
	REQUIRE(p != nullptr);
	return *p;
}

/** 取预设的唯一 primitive（单 primitive 是转换器的产物契约；越界即红而不是 UB）。 */
const GltfPrimitive& onlyPrim(const GltfModel& m, std::string_view tag) {
	INFO("预设 " << tag);
	REQUIRE(m.primitives.size() == 1u);
	return m.primitives[0];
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
 * 坏掉的方式恰好是那个**：同色相同明度，逐像素相同。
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
 * 加载表里全部预设的 baseColor（**按值**收集；颜色判据的唯一入口，不经索引表）。
 *
 * 🔴 取的是 `ProceduralPreset::appearance.baseColor`（**加载值**），不是模型产物里的颜色。
 * 产物与加载值的一致性另有独立一条（「外观在预设这一层」里逐位对账），两件事不混：
 * 那条判的是"上外观这一步有没有生效"，本函数服务的那两条判的是"档里的颜色还能不能分开"。
 */
std::vector<ColorCase> allColors() {
	std::vector<ColorCase> out;
	for (const auto& p : loaded().presets)
		out.push_back(ColorCase{p.type, p.appearance.baseColor});
	return out;
}

}  // namespace

TEST_CASE("proc_presets：清单自洽（类型名 → 键 → 模型 成对；键两两不同；未知类型不认领）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	const auto presets = allPresets();
	// 枚数绊线：数据档长了 / 短了而这里没改 ⟹ 红。⚠ 它红的是"表长变了"，
	// 而"少一枚预设"另有更精确的判据（装载器按 role 要求恰好一枚 ground、至少一枚 wall）。
	CHECK(presets.size() == kPresetCount);
	std::vector<std::string_view> keys;
	for (const auto& c : presets) {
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
		// 🔴 类型名带 `proc_` 前缀。这条**不是**风格洁癖，它是惰性装载的安全前提：
		// `proceduralPresetOf` 对不以该前缀开头的类型名**直接返回空、不碰数据档**。
		// 新增一枚不叫 `proc_*` 的预设 ⟹ 这里红，而不是"引擎静默不认它、场景里少一个物体"。
		CHECK(c.tag.substr(0, kProcTypePrefix.size()) == kProcTypePrefix);
		// 类型名 ≠ 键（两者进的地方不同：scene.lua 里人写的那个 vs UploadedAssets::modelOf）
		CHECK(c.tag != got->key);
		keys.push_back(got->key);
	}
	// 🔴 **键必须两两互不相同**：撞键 = 后一枚预设复用前一枚的几何与材质（"球摆三个位置"会
	// 变成"三个位置的盒"，而"地面换个颜色"直接失效），上传与注册两侧都不报错。
	// §8.2 的差分判据与"每个物体肉眼可辨"整个前提在这条上。
	for (size_t i = 0; i < keys.size(); ++i)
		for (size_t j = i + 1; j < keys.size(); ++j) {
			INFO("键下标 " << i << " vs " << j << "（表序 = 数据档登记序：" << kTableLegend << "）");
			CHECK(keys[i] != keys[j]);
		}
	// 反向：非预设类型一律不认领（调用方据此回落 model / cube 分支）
	CHECK_FALSE(proceduralPresetOf("model").has_value());
	CHECK_FALSE(proceduralPresetOf("cube").has_value());
	CHECK_FALSE(proceduralPresetOf("aa_target").has_value());
	CHECK_FALSE(proceduralPresetOf("").has_value());
	// 反向：拼错一个字母不认领（W6 的常驻判据；另一半在 test_scene_config 的白名单绊线里）。
	// 每一枚预设各配"少一笔 / 多一笔 / 换大小写"，形态照第一批。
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
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	for (const auto& c : allPresets()) {
		INFO("预设 " << c.tag);
		const auto& prim = onlyPrim(*c.model, c.tag);
		CHECK(prim.triangleCount == c.wantTriangles);
		// 引擎的闭式契约：去索引展开 ⟹ 顶点数恰为三角形数 × 3（转换器与 loader 同口径）
		CHECK(prim.vertices.size() == static_cast<size_t>(c.wantTriangles) * 3u);
		CHECK(c.model->primitives.size() == 1u);
	}
	// 🔴 加载到的分段数与**手算字面值**对账：三角形数那条是"公式 == 公式"的话，这里就是
	// "公式的输入对不对"。改档把 stacks 写成 16 ⟹ 三角形数变成 1488，两条一起红。
	CHECK(want("proc_sphere").stacks == kWantSphereStacks);
	CHECK(want("proc_sphere").slices == kWantSphereSlices);
	// 墙的三个半轴：加载值与手写字面值逐位对账（改半轴 = 改对外契约，必须在这里出声）
	CHECK(std::bit_cast<uint32_t>(want("proc_wall").halfWidth)
		== std::bit_cast<uint32_t>(kWantWallHalfWidth));
	CHECK(std::bit_cast<uint32_t>(want("proc_wall").halfHeight)
		== std::bit_cast<uint32_t>(kWantWallHalfHeight));
	CHECK(std::bit_cast<uint32_t>(want("proc_wall").halfThickness)
		== std::bit_cast<uint32_t>(kWantWallHalfThickness));
	// 盒与地面的半轴（地面是"继承盒的 geometry"装载出来的，这条同时钉住继承生效）
	CHECK(std::bit_cast<uint32_t>(want("proc_box").halfExtent)
		== std::bit_cast<uint32_t>(kWantHalfExtent));
	CHECK(std::bit_cast<uint32_t>(want("proc_ground").halfExtent)
		== std::bit_cast<uint32_t>(kWantHalfExtent));
	// 🔴 墙的数量闭式**直接对生成器本身**再算一遍（不经过预设、也不经过加载值）：makeBox 恒
	// 6 面 × 2 = 12 三角形、6 面 × 4 = 24 顶点、索引 36。上面那几条只钉了"预设用的确实是这
	// 三个半轴"，本条钉"这三个半轴出来的确实是 12/24"——两条都在，"墙是 12 三角形"才有两条腿。
	const ProceduralMesh wallMesh
		= makeBox(kWantWallHalfWidth, kWantWallHalfHeight, kWantWallHalfThickness);
	CHECK(wallMesh.triangleCount() == kWantWallTriangles);
	CHECK(wallMesh.vertexCount() == kWantBoxMeshVertices);
	CHECK(wallMesh.indices.size() == static_cast<size_t>(kWantWallTriangles) * 3u);
}

TEST_CASE("proc_presets：尺度闭式（盒/地面张成 ±0.5³ / 球半径恒 0.5 / 墙张成 8×5×0.1）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	{
		INFO("盒");
		const auto& prim = onlyPrim(requireModel("proc_box"), "proc_box");
		const auto b = boundsOf(prim.vertices);
		for (uint32_t a = 0; a < 3u; ++a) {
			// 逐位取等：0.5 是二进制精确值，生成器只做加减 ⟹ 写成近似比较会放过"半轴算成 0.25"
			CHECK(std::bit_cast<uint32_t>(b.lo[a]) == std::bit_cast<uint32_t>(-kWantHalfExtent));
			CHECK(std::bit_cast<uint32_t>(b.hi[a]) == std::bit_cast<uint32_t>(kWantHalfExtent));
		}
		// 保守包围球 = 盒对角线之半（"装得下"与"不比闭式大"由 expectNear 的等式同时钉住）
		const auto& model = requireModel("proc_box");
		expectNear(model.bounds.radius, kWantBoxRadius, 1e-6, 0.0);
		for (uint32_t a = 0; a < 3u; ++a)
			expectNear(model.bounds.center[a], 0.0, 0.0, 1e-7);
	}
	{
		INFO("地面（与盒同为单位盒 ⟹ 同一条尺度闭式；形状靠实体 scale，见预设模块注释）");
		const auto& model = requireModel("proc_ground");
		const auto& prim = onlyPrim(model, "proc_ground");
		const auto b = boundsOf(prim.vertices);
		for (uint32_t a = 0; a < 3u; ++a) {
			CHECK(std::bit_cast<uint32_t>(b.lo[a]) == std::bit_cast<uint32_t>(-kWantHalfExtent));
			CHECK(std::bit_cast<uint32_t>(b.hi[a]) == std::bit_cast<uint32_t>(kWantHalfExtent));
		}
		expectNear(model.bounds.radius, kWantBoxRadius, 1e-6, 0.0);
	}
	{
		INFO("球");
		const auto& model = requireModel("proc_sphere");
		const auto& prim = onlyPrim(model, "proc_sphere");
		// 球心在原点（生成器以原点为中心）⟹ 顶点到原点距离恒 = 半径。
		// 🔴 期望半径 = **手写字面值**（不是加载值）：加载值与它的对账在「拓扑闭式」那条里。
		CHECK(std::bit_cast<uint32_t>(want("proc_sphere").radius)
			== std::bit_cast<uint32_t>(kWantSphereRadius));
		for (const auto& v : prim.vertices) {
			const double d = std::sqrt(static_cast<double>(glm::dot(v.position, v.position)));
			// 容差 1e-7：生成器是 `r · 单位方向`，float 乘除的相对误差在 1e-8 量级；再大会放过
			// "半径少写一个 0"（0.5 → 0.05 差 10 倍），再小会把正常舍入判红。
			INFO("position = " << v.position[0] << ", " << v.position[1] << ", " << v.position[2]);
			CHECK(d <= kWantSphereRadius + 1e-7);
			CHECK(d >= kWantSphereRadius - 1e-7);
		}
		expectNear(model.bounds.radius, kWantSphereRadius, 1e-6, 0.0);
		for (uint32_t a = 0; a < 3u; ++a)
			expectNear(model.bounds.center[a], 0.0, 0.0, 1e-7);
	}
	{
		INFO("墙（三个半轴逐轴对账：8m 宽 × 5m 高 × 10cm 厚）");
		const auto& model = requireModel("proc_wall");
		const auto& prim = onlyPrim(model, "proc_wall");
		const auto b = boundsOf(prim.vertices);
		// 逐轴**不同**的期望值 ⟹ 顺带钉住"哪个半轴进哪个轴"（写成同一个 ±0.5 的循环就抓不到换轴，
		// 而换轴正是"墙躺平变成地板"的形态）
		const std::array<float, 3> wantHalf{
			{kWantWallHalfWidth, kWantWallHalfHeight, kWantWallHalfThickness}};
		for (uint32_t a = 0; a < 3u; ++a) {
			CHECK(std::bit_cast<uint32_t>(b.lo[a]) == std::bit_cast<uint32_t>(-wantHalf[a]));
			CHECK(std::bit_cast<uint32_t>(b.hi[a]) == std::bit_cast<uint32_t>(wantHalf[a]));
		}
		// 保守包围球 = 半轴平方和之根（盒对角线公式代数字）；球心仍在原点
		expectNear(model.bounds.radius, kWantWallRadius, 1e-6, 0.0);
		for (uint32_t a = 0; a < 3u; ++a)
			expectNear(model.bounds.center[a], 0.0, 0.0, 1e-7);
	}
}

TEST_CASE("proc_presets：墙是薄板（加载到的三半轴互不相等 + 厚度 ≪ 另两轴）且几何 ≠ 盒") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 🔴 三个数全部取自**加载值**（改档把三个半轴写成相等 ⟹ 这里红，且启动校验同一条也响）。
	const float w = want("proc_wall").halfWidth;
	const float h = want("proc_wall").halfHeight;
	const float t = want("proc_wall").halfThickness;
	// 三个半轴互不相等（"墙"不是正方体的最低要求）
	CHECK(w != h);
	CHECK(w != t);
	CHECK(h != t);
	// 🔴 厚度方向 ≪ 另两个（这里取 1/10 档：0.05 对 4.0 / 2.5 差 80× / 50×）——这条才是"它是墙
	// 不是盒"的判据。只钉"互不相等"会放过 (4.0, 2.5, 2.0) 那种"厚砖"，而厚砖在画面里就是一块
	// 摆着的方木：既没有"两面正交"的凹角，也没有凹角该有的两面互相遮挡与互相反弹。
	CHECK(t * kProcWallThinFactor < w);
	CHECK(t * kProcWallThinFactor < h);
	// 竖直板的形状次序：宽 > 高 ≫ 厚（高若小于厚就不是"立着的墙"，而是躺在地上的一块板）
	CHECK(h < w);
	CHECK(h > t);
	// 与启动校验**同一个谓词**（阈值同源；本文件上面那组是它的逐条展开，谓词自己也有反向用例
	// → tests/test_procedural_preset_data.cppm）
	CHECK(procWallIsThin(wantRole("wall")));
	// 🔴 墙 ≠ 盒的几何（逐位比较顶点）：撞成同一份 ⟹ "墙"这枚预设白加，而**画面照样满**
	//（盒拉大成墙那么宽，看着也像一面墙），只有逐位比较抓得住。
	const auto& boxPrim = onlyPrim(requireModel("proc_box"), "proc_box");
	const auto& wallPrim = onlyPrim(requireModel("proc_wall"), "proc_wall");
	CHECK_FALSE(bitwiseEqual(boxPrim.vertices, wallPrim.vertices));
	// 🔴 上面那条的**反向对照**（阳性锚点）：地面**故意**与盒同几何（形状靠实体 scale，见
	// `procGroundModel` 的注释），所以同一条比较对地面必须为**真**。没有这一条，"墙 ≠ 盒"红与
	// "bitwiseEqual 恒真"长得一模一样，判据就失去了意义（skill kdx-test-discipline：辅助函数
	// 也要有独立判据）。两条一起把 helper 钉死在"真能分辨同与不同"。
	const auto& groundPrim = onlyPrim(requireModel("proc_ground"), "proc_ground");
	CHECK(bitwiseEqual(boxPrim.vertices, groundPrim.vertices));
}

TEST_CASE("proc_presets：外观在预设这一层（产物字段 == 加载值，且都不是钝金属缺省）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	for (const auto& p : loaded().presets) {
		INFO("预设 " << p.type);
		const auto& prim = onlyPrim(requireModel(p.type), p.type);
		// 🔴 **产物逐位等于加载值**：这一条判的是"上外观那一步（paintPreset）真的生效了"。
		// 它与下面"两两不同色"是两件事——后者判档里的颜色能不能分开，本条判引擎有没有把档里的
		// 颜色搬进模型。缺了它，"装载对了但忘了上外观（退回 glTF 缺省钝金属）"就只剩 metallic 那条。
		CHECK(std::bit_cast<uint32_t>(prim.baseColor.r)
			== std::bit_cast<uint32_t>(p.appearance.baseColor.r));
		CHECK(std::bit_cast<uint32_t>(prim.baseColor.g)
			== std::bit_cast<uint32_t>(p.appearance.baseColor.g));
		CHECK(std::bit_cast<uint32_t>(prim.baseColor.b)
			== std::bit_cast<uint32_t>(p.appearance.baseColor.b));
		CHECK(std::bit_cast<uint32_t>(prim.baseColor.a)
			== std::bit_cast<uint32_t>(p.appearance.baseColor.a));
		CHECK(std::bit_cast<uint32_t>(prim.metallic)
			== std::bit_cast<uint32_t>(p.appearance.metallic));
		CHECK(std::bit_cast<uint32_t>(prim.roughness)
			== std::bit_cast<uint32_t>(p.appearance.roughness));
		// 🔴 **恰为 0.0f**：glTF 的 metallic 缺省是 1.0（钝金属），预设忘了上外观就退回它。
		// 取等号而不是"小于某个阈值"：这条抓的是"忘了改"，不是"改得不够亮"。
		CHECK(prim.metallic == 0.0f);
		CHECK(prim.roughness > 0.0f);
		CHECK(prim.roughness < 1.0f);
		// 看得清：线性 baseColor 的 Rec.709 亮度不许接近黑（0.10 ≈ sRGB 0.35，肉眼可辨的深灰）。
		// ⚠ 这条下界与「地面明显暗于其余三枚」是一对：地面压到 0.137，再往下压就撞这条。
		CHECK(luma(prim.baseColor) >= kProcMinLuma);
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

TEST_CASE("proc_presets：预设颜色两两不同（分的是色度不是明度——「又同色了」的绊线）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 前提守卫：四枚都在（对空集合的两两循环恒真 = 假绿，skill kdx-test-discipline 点名的病）
	const auto colors = allColors();  // 🔴 加载值，不是 C++ 常量
	REQUIRE(colors.size() == kPresetCount);
	for (size_t i = 0; i < colors.size(); ++i)
		for (size_t j = i + 1; j < colors.size(); ++j) {
			// INFO 只打**下标**：本构建的 doctest 把 string_view / std::string 都渲染成字节数组
			// （实测：`{112,114,111,99,95,119,97,108,108}`），归因要人手解 ASCII；下标 + 图例直接可读。
			INFO("预设下标 " << i << " ↔ " << j << "（表序 = 数据档登记序：" << kTableLegend << "）");
			// 半边 ①：逐位不同。`AssetTable::addMaterial` 是 find-or-add（字段全等 = 同一条材质
			// 资产），同色同参 ⟹ 两枚预设归并成一条材质，"这是墙这是盒"这个肉眼判据当场失效。
			CHECK(anyComponentDiffers(colors[i].color, colors[j].color));
			// 🔴 半边 ②：**色度**距离。只钉①会放过"同色相只差一档明暗"（把地面从 0.55 改成 0.50
			// 就绿了，而画面照样是一坨灰）；只钉亮度差又会反过来把"同色相不同明度"判成合格。
			// 色度距离与明度无关 ⟹ 它抓的正是"墙/盒/球靠色相分开"这句话。
			CHECK(chromaDistance(colors[i].color, colors[j].color) >= kProcMinChromaDistance);
		}
	// 阳性对照（反向的反向）：同一枚预设与自己比，色度距离**恰为 0**、三分量**不**逐位不同。
	// 没有这两条，上面那组判据在"chromaDistance 恒返回 9"或"anyComponentDiffers 恒返回 true"
	// 这种坏 helper 下会全绿。
	CHECK(chromaDistance(colors[0].color, colors[0].color) == 0.0);
	CHECK_FALSE(anyComponentDiffers(colors[0].color, colors[0].color));
	// 与启动校验**同一个谓词**（阈值与算法同源，见 procedural_preset_data 模块头）
	CHECK(procColorsAreSeparable(loaded()));
}

TEST_CASE("proc_presets：地面明显暗于其余每枚（线性域数值比，不用感知亮度）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	const double ground = luma(wantRole("ground").appearance.baseColor);
	const double box = luma(want("proc_box").appearance.baseColor);
	const double wall = luma(wantRole("wall").appearance.baseColor);
	const double sphere = luma(want("proc_sphere").appearance.baseColor);
	// 前提守卫：三枚参照物都不是黑的（否则"地面暗于其余三枚"可以由"其余三枚全黑"达成）
	CHECK(box > kProcMinLuma);
	CHECK(wall > kProcMinLuma);
	CHECK(sphere > kProcMinLuma);
	// 🔴 地面必须**明显**暗，不是"略暗"：本场景的观测量是"球投在地面上的暗斑"，而地面原先实测
	// p50 ≈ 216（近纯白）⟹ 暗斑没有可分辨的下行余量，盒顶面也融了进去。取 1/2 档 = 一档曝光。
	// ⚠ 用线性域数值比而不是感知亮度：感知亮度是 ACES + sRGB 之后的量，与 baseColor 之间没有
	// 比例关系（闭式解探针因此把比较域定在观测域，见 tools/imgqa）。
	CHECK(ground * kProcGroundDarknessFactor <= box);
	CHECK(ground * kProcGroundDarknessFactor <= wall);
	CHECK(ground * kProcGroundDarknessFactor <= sphere);
	// 但地面不许暗到"看不见"：下界与上面的比值上界同时成立 ⟹ 地面落在"中灰偏暗"这条带里，
	// 而不是靠压黑地面来通过"暗于其余三枚"。
	CHECK(ground >= kProcMinLuma);
	// 三枚参照物彼此**不许**同色（否则"地面暗于其余三枚"可以由"其余三枚其实是一枚"达成）
	CHECK(anyComponentDiffers(want("proc_box").appearance.baseColor,
		want("proc_sphere").appearance.baseColor));
	CHECK(anyComponentDiffers(want("proc_box").appearance.baseColor,
		wantRole("wall").appearance.baseColor));
	CHECK(anyComponentDiffers(want("proc_sphere").appearance.baseColor,
		wantRole("wall").appearance.baseColor));
	// 与启动校验**同一个谓词**
	CHECK(procGroundIsDarkened(loaded()));
}

TEST_CASE("proc_presets：内置数据档过启动期可用性判据（那条校验今天确实不会响）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 🔴 这条就是"启动校验"的**正半**（反半 = tests/test_procedural_preset_data.cppm 里
	// "把两枚调成同色 / 把墙写成厚砖 / 把地面调亮"三条必须让谓词出声）。
	// 只写反半 ⟹ 判据可能恒真；只写正半 ⟹ 判据可能恒假。一正一反成对（本批实测教训）。
	const auto why = checkProceduralPresetsUsable(loaded());
	INFO("违例清单：" << why.size());
	for (const auto& w : why)
		INFO("  - " << w);
	CHECK(why.empty());
	// 阳性锚点：判据**不是恒空**。同一张表改坏一处就必须出声（这里用"地面 = 盒同色"，
	// 也就是本仓真犯过的那个原 bug；构造成本地副本，不碰内置档）。
	ProceduralPresetTable broken = loaded();
	for (auto& p : broken.presets)
		if (p.role == "ground")
			p.appearance = want("proc_box").appearance;
	CHECK_FALSE(checkProceduralPresetsUsable(broken).empty());
}

TEST_CASE("proc_presets：上传前对账两半边（预设非空 = 阳性；畸形几何的空模型必须出消息）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 半边 ①（阳性锚点）：**全部预设都可上传**。这条就是"空模型不会走到 uploadModelMeshes"的
	// 机器判据——参数已经过装载期的值域校验（半轴 > 0），只要它非空，接线层那道闸在正常路径上
	// 永不触发。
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
	// 拦下，而不是摆出一面隐形的墙（这条也是"厚度不许取 0"的常驻判据）。
	// ⚠ 装载期还有一条更早的：值域校验直接拒半轴 ≤ 0（tests/test_procedural_preset_data.cppm）。
	const ProceduralMesh zeroThickness = makeBox(kWantWallHalfWidth, kWantWallHalfHeight, 0.0f);
	REQUIRE(zeroThickness.indices.empty());
	const GltfModel emptyWall = makeProceduralModel(zeroThickness);
	REQUIRE(emptyWall.primitives.empty());
	CHECK(diagnoseUploadableModel(emptyWall, "builtin:proc_wall").has_value());
	// 反向的反向：非空模型（哪怕键是空串）一律放行——
	// 判据不许顺手扩大射程去管"三角形太少"之类它不负责的事
	CHECK_FALSE(diagnoseUploadableModel(requireModel("proc_box"), "").has_value());
}

TEST_CASE("proc_presets：确定性单例（同预设两次取到同一份数据；各枚是不同对象）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 首调合成 + 函数内 static ⟹ 同一地址；"同地址"是"只上传一份几何"的**进程内**证据
	for (const auto& p : loaded().presets) {
		INFO("预设 " << p.type);
		const auto first = proceduralPresetOf(p.type);
		const auto second = proceduralPresetOf(p.type);
		REQUIRE(first.has_value());
		REQUIRE(second.has_value());
		CHECK(first->model == second->model);
		CHECK(first->key == second->key);
		// 内容逐位相同（防"每次重新合成"的改法：地址不同但内容相同也照样是两份几何）
		CHECK(bitwiseEqual(first->model->primitives[0].vertices, second->model->primitives[0].vertices));
		CHECK(first->model->primitives.size() == 1u);
	}
	// 各枚预设是**不同地址**（两两不同 ⟹ "四枚"不是四个别名；这条与"键两两不同"是
	// 两个独立的失效面：键不同而地址相同 = 查表把两型指到同一个模型）
	const auto presets = allPresets();
	for (size_t i = 0; i < presets.size(); ++i)
		for (size_t j = i + 1; j < presets.size(); ++j) {
			INFO("预设下标 " << i << " vs " << j << "（表序 = 数据档登记序：" << kTableLegend << "）");
			CHECK(presets[i].model != presets[j].model);
		}
}

TEST_CASE("proc_presets：物理形状与渲染几何同源（proc_* → PhysicsShape 的闭式映射）") {
	builtinDataPath();
	// 期望值 = 手算闭式（数据档的几何 × 实例 scale）；不取被测函数自己的输出。
	// 这一条是"碰撞体不许和渲染几何各抄一份数字"的机器判据：改数据档的 halfExtent /
	// radius / 墙半轴，这里必红，而不是"物理里悄悄用了一个旧箱子"。
	const auto box = physicsShapeOfPreset("proc_box", 2.0f);
	REQUIRE(box.has_value());
	CHECK(box->kind == PhysicsShapeKind::box);
	expectNear(box->halfExtents.x, 2.0 * kWantHalfExtent, 0.0, 1e-6);
	expectNear(box->halfExtents.y, 2.0 * kWantHalfExtent, 0.0, 1e-6);
	expectNear(box->halfExtents.z, 2.0 * kWantHalfExtent, 0.0, 1e-6);

	const auto sphere = physicsShapeOfPreset("proc_sphere", 2.0f);
	REQUIRE(sphere.has_value());
	CHECK(sphere->kind == PhysicsShapeKind::sphere);
	expectNear(sphere->radius, 2.0 * kWantSphereRadius, 0.0, 1e-6);

	const auto wall = physicsShapeOfPreset("proc_wall", 1.0f);
	REQUIRE(wall.has_value());
	CHECK(wall->kind == PhysicsShapeKind::box);
	expectNear(wall->halfExtents.x, kWantWallHalfWidth, 0.0, 1e-6);
	expectNear(wall->halfExtents.y, kWantWallHalfHeight, 0.0, 1e-6);
	expectNear(wall->halfExtents.z, kWantWallHalfThickness, 0.0, 1e-6);

	const auto ground = physicsShapeOfPreset("proc_ground", 24.0f);
	REQUIRE(ground.has_value());
	CHECK(ground->kind == PhysicsShapeKind::box);
	expectNear(ground->halfExtents.x, 24.0 * kWantHalfExtent, 0.0, 1e-6);

	// 反向：非 proc_* 不认领（调用方走显式 shape / cube 单位盒分支）
	CHECK_FALSE(physicsShapeOfPreset("model", 1.0f).has_value());
	CHECK_FALSE(physicsShapeOfPreset("cube", 1.0f).has_value());
}

}  // namespace Knodax
