module;
#include <doctest/doctest.h>
#include <initializer_list>
#include <bit>

/**
 * test_procedural_preset_data —— `kdx/procedural_preset_data` 的判据（**纯 CPU、零设备**，`just test` 就跑）
 *
 * ## 本文件的存在理由：本刀的核心风险不是"装不上"，是"该炸的时候不炸"
 *
 * 预设参数从 C++ constexpr 搬进 `kdx/data/presets/procedural_presets.lua` 之后，"单一来源"这句话本身
 * 什么都不担保（AGENTS 项目哲学第 1 条：单一来源不承重，**访问路径必须消费那个来源**才承重）。
 * 真正承重的是两条**对称**的判据：
 *
 *   ① 合法档装得上、装进来的值逐位对得上内置档（正半）；
 *   ② 非法档**必须炸**——文件缺失 / 语法错 / 少一枚 / 键名拼错 / 数值非法，一条都不许静默回落
 *      （反半）。回落默认值会造出"档坏了但画面照样满"的形态，那正是本刀要消灭的东西。
 *
 * 🔴 这两条**单独一条必假**（本批实测教训："扣掉已知量 / 相同就跳过"这类判据必须一正一反成对）：
 * 只写①，装载器可以"永远返回一份硬编码的表"而全绿；只写②，装载器可以"逢档必抛"而全绿。
 *
 * ## 还有一层：判据本身不能是空壳
 *
 * 「两两不同色 / 地面明显暗 / 墙是薄板」这三条现在**同时**跑在启动路径（`procPresets()` 抛）与
 * `tests/test_procedural_presets.cppm`（读加载值）上。本文件钉的是**谓词自己**：
 * 每条都有"必须出声"的反面用例 + "不许误伤内置档"的正面用例。
 * 谓词恒真 ⟹ 本文件的反半红；谓词恒假 ⟹ 本文件的正半红。
 *
 * ## 期望值出处
 *
 * 内置档的期望值全部是**手写字面值**（与 `tests/test_procedural_presets.cppm` 同一批闭式数），
 * 不取装载器的输出。⚠ 本文件**不判**"档里的值是不是对的"（那是那份文件的活），
 * 它判的是"装载器有没有把档里的值原样搬进来"与"非法输入有没有出声"。
 *
 * ## 变异红线声明（**全部实跑**，2026-10-28；工装与读数同 `tests/test_procedural_presets.cppm`
 * ## 那份声明：`/tmp/opencode/mutate_4b0.py` → `/tmp/opencode/mut4b0_readings.txt`）
 *
 *   变异（改哪一处）                     本文件红在**哪条断言**（实测）
 *   M-A1 数据档：地面外观 = 盒外观        「内置档装载值逐位对账」的 baseColor
 *                                        与 roughness 两条 · 「合法临时档与内置档逐位同值」的同两条
 *   M-A2 数据档：墙 halfHeight=halfWidth  「内置档装载值逐位对账」的
 *                                        `halfHeight == 2.5f`
 *   M-A3 数据档：删掉地面一枚             「路径在场」「逐位对账」「同一份缓存」
 *                                        「合法临时档」「文件缺失必须炸（空路径 = 内置路径）」
 *                                        五条装载 REQUIRE/CHECK **全部失败**
 *                                        （= 装载器按 role 计数炸，brief 的变异 ③）
 *   M-A4 把档路径改错（改名数据档）        同上五条 + 「路径在场」的文件探针
 *   M-U1 可用性判据恒放行（C++ 侧）        六条**反半**全红（同色 / 厚砖 / 地面调亮 /
 *                                        空表 / 单元素表 ×2）；正半"内置档零违例"**不红**
 *                                        （恒假放行下当然通过 ⟹ 正半不红正是"判据不是空壳"的证据；
 *                                         若正反都不红 = 那条判据是摆设）
 *
 * ⚠ 本文件**不抄行号**（抄了就会随每次编辑漂；本刀实测漂过一次）。带行号的原文 =
 *   `/tmp/opencode/mut4b0_readings.txt`。
 *
 * 🔴 本文件还有一条**判据自身的边界**要如实读：`procColorsAreSeparable` 在单元素表上返回 true
 *   （两两循环恒真）。本文件把它写成 `CHECK(...)` **而不是** `CHECK_FALSE(...)`——期望值照实现写，
 *   并在旁边点名"空集合的守卫在 `checkProceduralPresetsUsable` 那一层"（那条有枚数前提守卫，
 *   M-U1 下它红）。把恒真写成期望恒假，红的是测试自己。
 */
export module test_procedural_preset_data;
import kdxglm;

import kdxstd;
import file_io;
import procedural_preset_data;
import procedural_presets;  // proceduralPresetOf（惰性装载那条判据的被测入口）

namespace Knodax {
namespace {

/** 内置档的枚数（数据档登记序；新增预设要同时改这里 = 一条绊线）。 */
constexpr size_t kBuiltinCount = 4u;

/** 内置档的四枚 type（手写拼写 = 独立期望值，不取装载值）。 */
constexpr std::array<std::string_view, kBuiltinCount> kBuiltinTypes{
	"proc_box", "proc_sphere", "proc_wall", "proc_ground"};

/** 内置档的四枚 key（同上）。 */
constexpr std::array<std::string_view, kBuiltinCount> kBuiltinKeys{
	"builtin:proc_box", "builtin:proc_sphere", "builtin:proc_wall", "builtin:proc_ground"};

/** 内置档的四枚 shape 拼写（同上）。 */
constexpr std::array<std::string_view, kBuiltinCount> kBuiltinShapes{
	"box", "uv_sphere", "box3", "box"};

/** 内置档的四枚 role 拼写（"" = 不担任判据角色）。 */
constexpr std::array<std::string_view, kBuiltinCount> kBuiltinRoles{"", "", "wall", "ground"};

/** 内置档的四枚 baseColor（线性域，手写字面值）。 */
constexpr std::array<glm::vec4, kBuiltinCount> kBuiltinColors{
	glm::vec4{0.190f, 0.310f, 0.570f, 1.0f}, glm::vec4{0.720f, 0.280f, 0.140f, 1.0f},
	glm::vec4{0.600f, 0.470f, 0.290f, 1.0f}, glm::vec4{0.128f, 0.138f, 0.152f, 1.0f}};

/** 内置档的四枚 roughness。 */
constexpr std::array<float, kBuiltinCount> kBuiltinRoughness{0.55f, 0.55f, 0.70f, 0.80f};

/** 一份**最小合法**档（内置档的等价副本；单条测试只改它要改的那一处，别整份重写）。 */
constexpr std::string_view kMinimalData = R"lua(
return {
    presets = {
        { type = "proc_box", key = "builtin:proc_box", shape = "box",
          geometry = { halfExtent = 0.5 },
          appearance = { baseColor = { 0.190, 0.310, 0.570, 1.0 }, metallic = 0.0, roughness = 0.55 } },
        { type = "proc_sphere", key = "builtin:proc_sphere", shape = "uv_sphere",
          geometry = { radius = 0.5, stacks = 32, slices = 48 },
          appearance = { baseColor = { 0.720, 0.280, 0.140, 1.0 }, metallic = 0.0, roughness = 0.55 } },
        { type = "proc_wall", key = "builtin:proc_wall", shape = "box3", role = "wall",
          geometry = { halfWidth = 4.0, halfHeight = 2.5, halfThickness = 0.05 },
          appearance = { baseColor = { 0.600, 0.470, 0.290, 1.0 }, metallic = 0.0, roughness = 0.70 } },
        { type = "proc_ground", key = "builtin:proc_ground", shape = "box", role = "ground",
          appearance = { baseColor = { 0.128, 0.138, 0.152, 1.0 }, metallic = 0.0, roughness = 0.80 } },
    },
}
)lua";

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

/**
 * 临时 lua 档（形态照 `tests/test_scene_config.cppm` 的 TempLua；
 * 🔴 临时文件一律放**仓库外**，留在源码树里就是悬空的 `.tmp`）。
 */
class TempFile {
  public:
	TempFile(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_preset_" + std::string(tag) + ".lua")) {
		(void)Knodax::file_io::writeText(path_, std::string("--!role experimental config render\n") + std::string(body));
	}
	TempFile(const TempFile&) = delete;
	TempFile& operator=(const TempFile&) = delete;
	~TempFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 把最小合法档改一处（每条反向用例的入口；找不到锚点 = 测试自己写错了，直接红）。 */
std::string mutate(std::string_view anchor, std::string_view replacement) {
	std::string body{kMinimalData};
	if (anchor.empty())
		return std::string{replacement};  // 整份替换（有些变异改不出合法的 lua）
	const size_t at = body.find(anchor);
	REQUIRE(at != std::string::npos);
	body.replace(at, anchor.size(), replacement);
	return body;
}

/** 装载一份临时档，要求**成功**（正半边的公共入口）。 */
ProceduralPresetTable loadOk(std::string_view tag, std::string_view body) {
	TempFile f(tag, body);
	auto got = loadProceduralPresetData(f.pathStr());
	INFO("失败消息：" << (got ? std::string{"<成功>"} : got.error().message));
	REQUIRE(got.has_value());
	return std::move(*got);
}

/** 装载一份临时档，要求**失败**并返回消息（反半边的公共入口）。 */
std::string loadFail(std::string_view tag, std::string_view body) {
	TempFile f(tag, body);
	auto got = loadProceduralPresetData(f.pathStr());
	// 🔴 阳性锚点：先确认临时文件**真的存在且非空**——否则"失败"可能只是因为文件没写出来，
	// 那时判据判的是"文件不存在"而不是"非法输入被拒"（两种解释都红不了的时候最容易混）。
	std::error_code ec;
	const std::size_t bytes = std::filesystem::file_size(f.pathStr(), ec);
	INFO("临时文件字节数 = " << bytes << " ec = " << ec.message());
	REQUIRE(!ec);
	REQUIRE(bytes > 0u);
	REQUIRE_FALSE(got.has_value());
	return got.error().message;
}

/** 按 type 找一枚（找不到即红）。 */
const ProceduralPreset* findByType(const ProceduralPresetTable& t, std::string_view type) {
	const auto it = std::ranges::find(t.presets, type, &ProceduralPreset::type);
	REQUIRE(it != t.presets.end());
	return &*it;
}

/** 逐 float 位相同（"原样搬运、不经二次舍入"的判据形态）。 */
bool sameFloat(float a, float b) {
	return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
}

/** 逐 float 位相同的颜色比较。 */
bool sameColor(const glm::vec4& a, const glm::vec4& b) {
	for (uint32_t k = 0; k < 4u; ++k)
		if (!sameFloat(a[k], b[k]))
			return false;
	return true;
}

/**
 * 一枚**合法**的裸预设（谓词的反面用例用；不经装载器，免得把"解析错"混进"判据错"）。
 * 三个 shape 各自的几何都填成合法值 ⟹ 每条变异只可能引入**一处**违例，消息可归因。
 */
ProceduralPreset makeRaw(std::string_view type, std::string_view role, ProcShapeKind shape) {
	ProceduralPreset p;
	p.type = std::string{type};
	p.key = "builtin:" + std::string{type};
	p.role = std::string{role};
	p.shape = shape;
	p.halfExtent = 0.5f;
	p.halfWidth = 4.0f;
	p.halfHeight = 2.5f;
	p.halfThickness = 0.05f;
	p.radius = 0.5f;
	p.stacks = 32u;
	p.slices = 48u;
	p.appearance.baseColor = glm::vec4{0.2f, 0.3f, 0.6f, 1.0f};
	p.appearance.metallic = 0.0f;
	p.appearance.roughness = 0.55f;
	return p;
}

/** 三种形态各取一枚合法基线（值域判据要按 shape 分别跑，见 `checkProceduralPresetValues`）。 */
ProceduralPreset makeLegalOf(ProcShapeKind shape) {
	return makeRaw("proc_probe", "", shape);
}

}  // namespace

TEST_CASE("proc_preset_data：内置档路径在场且可打开（kdx_tests 走源树绝对路径宏）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	const std::string_view path = builtinDataPath();
	// 🔴 宏没注入 ⟹ builtinDataPath() 直接 FAIL（形态照 KDX_GATE_LINT_GOLDEN_DIR：
	// **只挂 kdx_tests，引擎侧没有**——引擎按 CWD 相对路径读，见 kProcPresetDataRelativePath）。
	CHECK_FALSE(path.empty());
	CHECK(Knodax::file_io::readable(std::string(path)));
	// 宏给的是**源树**那份（工具侧 tools/proc_preset_data.py 读的也是它），不是 build 副本
	CHECK(path.find("/kdx/data/presets/procedural_presets.lua") != std::string::npos);
	// 覆盖已生效：装载器**不传路径**时用的就是它（正半：能装上）
	CHECK(proceduralPresetDataPath() == path);
	CHECK(loadProceduralPresetData().has_value());
	// 反向对照：引擎那条相对路径在测试的 CWD 下**打不开**（⟹ 覆盖不是摆设）
	CHECK_FALSE(loadProceduralPresetData(kProcPresetDataRelativePath).has_value());
}

TEST_CASE("proc_preset_data：相对路径常量与构建期拷贝同一条路径（CMake DEST_SUB 漂移的绊线）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 🔴 引擎按 **CWD 相对路径**读（本仓运行期资源惯例：configs / models / skybox / env 全走
	// `kdx_copy_files` + CWD 相对，见 cmake/KdxRuntimeAssets.cmake 头部两行）。而 CMake 侧的
	// DEST_SUB 拼写（`kdx_copy_files(... data ...)`）与 C++ 侧的常量是**同一条路径的两处拼写**
	// ——CMake import 不了 C++ 常量，于是这条断言就是那两处之间的绊线：
	// 源树绝对路径（宏）= <某前缀> + "/" + 相对路径常量。漂了 ⟹ 引擎读不到自己该读的那份。
	const std::string_view macroPath = builtinDataPath();
	const std::string_view rel = kProcPresetDataRelativePath;
	CHECK_FALSE(rel.empty());
	CHECK(macroPath.size() > rel.size());
	CHECK(macroPath.ends_with(rel));
	CHECK(macroPath[macroPath.size() - rel.size() - 1] == '/');
	// 反向半边：相对路径**不是**绝对路径（烘绝对路径进二进制就是本刀改掉的那个毛病）
	CHECK(rel[0] != '/');
	CHECK(rel.find("..") == std::string_view::npos);
}

TEST_CASE("proc_preset_data：惰性装载两半边（非 proc_ 类型不碰装载 / proc_ 类型必须碰）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 🔴 **成对的两半，缺半边等于没测**（本批已两次栽在"只钉一半"上）：
	// 只测半边 ①，"永远不装载"的假实现全绿；只测半边 ②，"无条件装载"的旧实现也全绿。
	// 引擎侧的行为判据（出厂缺文件照跑 / proc 缺文件必须炸）是**跑出来的**，
	// 读数 → git:docs/rtgi批2_场景TLAS.md §1.9.6；本条钉的是它的**进程内**对应物。

	// 半边 ①：非 proc_ 的类型名**不可能是**预设，且不触发装载
	CHECK_FALSE(procPresetTypeMaybe("model"));
	CHECK_FALSE(procPresetTypeMaybe("cube"));
	CHECK_FALSE(procPresetTypeMaybe("aa_target"));
	CHECK_FALSE(procPresetTypeMaybe(""));
	CHECK_FALSE(procPresetTypeMaybe("Proc_box"));  // 大小写不同 = 不是前缀
	CHECK_FALSE(proceduralPresetOf("model").has_value());
	CHECK_FALSE(proceduralPresetOf("cube").has_value());
	CHECK_FALSE(proceduralPresetOf("aa_target").has_value());
	// 半边 ②：proc_ 前缀的类型名**会**走到装载，且装载确实发生了
	CHECK(procPresetTypeMaybe("proc_box"));
	CHECK(procPresetTypeMaybe("proc_"));  // 前缀本身也算"可能是"（查表仍会返回空）
	CHECK(proceduralPresetOf("proc_box").has_value());
	// 走过 proc_* 之后旗子必须落下。⚠ **不能**反过来断言"进场时旗子是 false"——
	// 同一个测试进程里别的用例（以及本文件前面的装载）早已把它置真，进程内旗子只能
	// 单调地"从未装载 → 已装载"。"出厂路径上根本没调用过"这半边由**引擎侧实测**承担
	// （删掉 build 树那份数据档 → 出厂冒烟照跑 errors=0，读数 → §1.9.6）。
	CHECK(proceduralPresetLoaded());
	// 查不到但仍是 proc_ 前缀：装载发生了，只是表里没有这一枚（≠ 惰性早退）
	CHECK_FALSE(proceduralPresetOf("proc_nonexistent_type").has_value());
}

TEST_CASE("proc_preset_data：proc 场景在数据档缺失时必须炸（惰性不是「把校验删了」）") {
	// 半边 ②的**引擎侧**形态：引擎按 CWD 相对路径 `data/presets/procedural_presets.lua` 读，
	// 而 kdx_tests 的 CWD 不是 build/kdx/ ⟹ 那份相对路径在这里**必然不存在**
	// （这条同时是"相对路径确实被解析、不是被宏短路"的证据）。
	// ⚠ 用显式传相对路径而不是改 CWD：测试进程改 CWD 会影响同进程其它用例，不可接受。
	INFO("若这条红 = kdx_tests 的 CWD 恰好有 data/presets/procedural_presets.lua，判据要换形态");
	CHECK_FALSE(Knodax::file_io::readable(std::string(kProcPresetDataRelativePath)));
	const auto got = loadProceduralPresetData(kProcPresetDataRelativePath);
	REQUIRE_FALSE(got.has_value());
	CHECK(got.error().message.find("数据档打不开") != std::string::npos);
	// 消息点名的是**相对路径**（引擎日志里人看到的就应该是它去 CWD 找的那个名字）
	CHECK(got.error().message.find(kProcPresetDataRelativePath) != std::string::npos);
	// 反向对照：同一时刻**宏路径**那份照样装得上 ⟹ 上面那条炸的是"文件不在"，
	// 不是"装载器坏了"（两种解释都让 REQUIRE_FALSE 变绿，必须分辨）
	CHECK(loadProceduralPresetData().has_value());
}

TEST_CASE("proc_preset_data：内置档装载值逐位对账（正半；期望值全部手写）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	const auto table = loadProceduralPresetData();  // 不传路径 = 内置档
	REQUIRE(table.has_value());
	REQUIRE(table->presets.size() == kBuiltinCount);
	for (size_t i = 0; i < kBuiltinCount; ++i) {
		INFO("下标 " << i);
		const ProceduralPreset& p = table->presets[i];
		CHECK(p.type == kBuiltinTypes[i]);
		CHECK(p.key == kBuiltinKeys[i]);
		CHECK(p.role == kBuiltinRoles[i]);
		CHECK(shapeNameOf(p.shape) == kBuiltinShapes[i]);
		CHECK(sameColor(p.appearance.baseColor, kBuiltinColors[i]));
		CHECK(sameFloat(p.appearance.metallic, 0.0f));  // 恰为 0：钝金属缺省就是这条的反面
		CHECK(sameFloat(p.appearance.roughness, kBuiltinRoughness[i]));
	}
	// 几何参数逐位对账（盒 / 球 / 墙 / 地面）
	CHECK(sameFloat(findByType(*table, "proc_box")->halfExtent, 0.5f));
	CHECK(sameFloat(findByType(*table, "proc_sphere")->radius, 0.5f));
	CHECK(findByType(*table, "proc_sphere")->stacks == 32u);
	CHECK(findByType(*table, "proc_sphere")->slices == 48u);
	CHECK(sameFloat(findByType(*table, "proc_wall")->halfWidth, 4.0f));
	CHECK(sameFloat(findByType(*table, "proc_wall")->halfHeight, 2.5f));
	CHECK(sameFloat(findByType(*table, "proc_wall")->halfThickness, 0.05f));
	// 🔴 地面**继承**盒的半轴（数据档里地面不写 geometry；写成第二份 0.5 就是两个可漂的数）
	CHECK(sameFloat(findByType(*table, "proc_ground")->halfExtent,
		findByType(*table, "proc_box")->halfExtent));
	// 继承**不是**回落某个默认数：盒那枚自己也要是 0.5（两条一起才排掉"两边都是 0.25"）
	CHECK_FALSE(sameFloat(findByType(*table, "proc_box")->halfExtent, 0.0f));
}

TEST_CASE("proc_preset_data：procPresets 是同一份缓存（首调装载一次）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	CHECK(&procPresets() == &procPresets());
	// 与"不传路径的装载"内容一致（同一次装载的两种入口，不许给出两个答案）
	const auto again = loadProceduralPresetData();
	REQUIRE(again.has_value());
	REQUIRE(again->presets.size() == procPresets().presets.size());
	for (size_t i = 0; i < again->presets.size(); ++i) {
		CHECK(again->presets[i].type == procPresets().presets[i].type);
		CHECK(sameFloat(again->presets[i].appearance.roughness,
			procPresets().presets[i].appearance.roughness));
	}
}

TEST_CASE("proc_preset_data：合法临时档装得上，且与内置档逐位同值（正半；内置档不是唯一合法输入）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	const auto mine = loadOk("legal", kMinimalData);
	const auto builtin = loadProceduralPresetData();
	REQUIRE(builtin.has_value());
	REQUIRE(mine.presets.size() == builtin->presets.size());
	for (size_t i = 0; i < mine.presets.size(); ++i) {
		INFO("下标 " << i);
		CHECK(mine.presets[i].type == builtin->presets[i].type);
		CHECK(mine.presets[i].key == builtin->presets[i].key);
		CHECK(mine.presets[i].role == builtin->presets[i].role);
		CHECK(sameFloat(mine.presets[i].halfExtent, builtin->presets[i].halfExtent));
		CHECK(sameFloat(mine.presets[i].halfWidth, builtin->presets[i].halfWidth));
		CHECK(sameFloat(mine.presets[i].halfThickness, builtin->presets[i].halfThickness));
		CHECK(mine.presets[i].stacks == builtin->presets[i].stacks);
		CHECK(sameColor(mine.presets[i].appearance.baseColor, builtin->presets[i].appearance.baseColor));
		CHECK(sameFloat(mine.presets[i].appearance.roughness, builtin->presets[i].appearance.roughness));
	}
	// 正半的另一格：**新增一枚不带 role 的预设**照样装得上。这条钉住"按角色要求"而不是
	// "按枚数要求"——装载器要求恰好一枚 ground / 至少一枚 wall，但**不禁止**多余的无角色条目
	// （否则"加第五枚预设"会被自己的结构校验误伤，而那是完全合法的改动）。
	const auto five = loadOk("five", mutate("{ type = \"proc_ground\"",
		"{ type = \"proc_pillar\", key = \"builtin:proc_pillar\", shape = \"box3\",\n"
		"          geometry = { halfWidth = 0.3, halfHeight = 1.5, halfThickness = 0.3 },\n"
		"          appearance = { baseColor = { 0.400, 0.400, 0.400, 1.0 }, metallic = 0.0, roughness = 0.6 } },\n"
		"        { type = \"proc_ground\""));
	CHECK(five.presets.size() == 5u);
	CHECK(findByType(five, "proc_pillar")->role.empty());
	// 反向对照：**删掉**墙那枚的 role ⟹ 结构校验炸（"至少一枚 wall"不是装饰）
	TempFile noWall("no_wall_role2", mutate(" role = \"wall\",", ","));
	CHECK_FALSE(loadProceduralPresetData(noWall.pathStr()).has_value());
}

TEST_CASE("proc_preset_data：文件缺失 / 路径错必须炸（**不许静默用默认值**）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 变异 ④ 的常驻判据：把档路径改错 ⟹ 启动该炸。这里用"不存在的绝对路径"复现同一形态
	// （真去改编译期宏要重配构建，而本条判的是装载器的出口，不是构建系统）。
	const std::string missing = (std::filesystem::temp_directory_path()
		/ "kdx_preset_definitely_absent_4b0.lua").string();
	std::error_code ec;
	std::filesystem::remove(missing, ec);  // 反向的反向：确认它真的不在
	auto got = loadProceduralPresetData(missing);
	REQUIRE_FALSE(got.has_value());
	// 消息必须**点名文件**（只有一句"装载失败"= 归因要人猜）
	CHECK(got.error().message.find("kdx_preset_definitely_absent_4b0") != std::string::npos);
	CHECK(got.error().message.find("打不开") != std::string::npos);
	// 空路径 = 用内置路径（**不是**"路径为空就返回默认表"）
	CHECK(loadProceduralPresetData("").has_value());
}

TEST_CASE("proc_preset_data：非法档逐条必须炸（反半；每条都点名键路径）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 每条都要求"失败 + 消息可归因"。⚠ 这些是**判据的反半**，任何一条不红 = 装载器在偷偷兜底。
	struct Case {
		std::string_view tag;
		std::string anchor;
		std::string replacement;
		std::string_view wantInMessage;
	};
	const std::string removed;  // "把锚点整段删掉"的替换值（空串）
	const Case cases[]{
		{"syntax", "presets = {", "presets = { { {", "解析失败"},
		{"root_not_table", "", "return 42\n", "根须 return"},
		{"unknown_root_key", "presets = {", "junk = 1, presets = {", "未知键 'junk'"},
		{"missing_presets", "presets = {", "entries = {", "缺 presets 段"},
		{"empty_presets", "", R"lua(return { presets = {} })lua", "presets 段为空"},
		{"entry_not_table", "", R"lua(return {
    presets = {
        1,
        { type = "proc_sphere", key = "builtin:proc_sphere", shape = "uv_sphere",
          geometry = { radius = 0.5, stacks = 32, slices = 48 },
          appearance = { baseColor = { 0.720, 0.280, 0.140, 1.0 }, metallic = 0.0, roughness = 0.55 } },
        { type = "proc_wall", key = "builtin:proc_wall", shape = "box3", role = "wall",
          geometry = { halfWidth = 4.0, halfHeight = 2.5, halfThickness = 0.05 },
          appearance = { baseColor = { 0.600, 0.470, 0.290, 1.0 }, metallic = 0.0, roughness = 0.70 } },
        { type = "proc_ground", key = "builtin:proc_ground", shape = "box", role = "ground",
          appearance = { baseColor = { 0.128, 0.138, 0.152, 1.0 }, metallic = 0.0, roughness = 0.80 } },
    },
})lua", "应为 table"},
		{"unknown_entry_key", "type = \"proc_box\", key", "typo = \"proc_box\", key", "未知键 'typo'"},
		{"missing_type", "type = \"proc_box\", key", "key", "键 'presets[1].type'"},
		{"empty_type", "type = \"proc_box\"", "type = \"\"", "不得为空串"},
		{"missing_key", "type = \"proc_box\", key = \"builtin:proc_box\", ", "type = \"proc_box\", ",
			"键 'presets[1].key'"},
		{"unknown_shape", "shape = \"box\",\n          geometry = { halfExtent",
			"shape = \"sphere\",\n          geometry = { halfExtent", "未知拼写"},
		{"bad_shape_type", "shape = \"box\",\n          geometry = { halfExtent",
			"shape = 3,\n          geometry = { halfExtent", "应为 string"},
		{"missing_geometry",
			"shape = \"box3\", role = \"wall\",\n          geometry = { halfWidth = 4.0, halfHeight = 2.5, halfThickness = 0.05 },\n",
			"shape = \"box3\", role = \"wall\",\n", "缺 geometry 段"},
		{"unknown_geometry_key", "halfExtent = 0.5", "halfExtents = 0.5", "未知键 'halfExtents'"},
		{"missing_geometry_field", "halfWidth = 4.0, halfHeight = 2.5, halfThickness = 0.05",
			"halfWidth = 4.0, halfHeight = 2.5", "键 'presets[3].geometry.halfThickness'"},
		{"half_extent_zero", "halfExtent = 0.5", "halfExtent = 0.0", "须 > 0"},
		{"half_extent_negative", "halfExtent = 0.5", "halfExtent = -0.5", "须 > 0"},
		{"half_thickness_zero", "halfThickness = 0.05", "halfThickness = 0.0", "须 > 0"},
		{"radius_zero", "radius = 0.5", "radius = 0.0", "须 > 0"},
		{"stacks_too_small", "stacks = 32", "stacks = 2", "须 ≥ 3"},
		{"stacks_not_integer", "stacks = 32", "stacks = 32.5", "应为非负整数"},
		{"slices_missing", "stacks = 32, slices = 48", "stacks = 32", "键 'presets[2].geometry.slices'"},
		{"missing_appearance",
			"appearance = { baseColor = { 0.190, 0.310, 0.570, 1.0 }, metallic = 0.0, roughness = 0.55 } },",
			"},", "缺 appearance 段"},
		{"unknown_appearance_key", "metallic = 0.0, roughness = 0.55 } },",
			"metallic = 0.0, roughness = 0.55, emissive = 1.0 } },", "未知键 'emissive'"},
		{"missing_metallic", "metallic = 0.0, roughness = 0.55 } },", "roughness = 0.55 } },",
			"键 'presets[1].appearance.metallic'"},
		{"metallic_out_of_range", "metallic = 0.0, roughness = 0.55", "metallic = 1.5, roughness = 0.55",
			"须 ∈ [0, 1]"},
		{"roughness_negative", "roughness = 0.55", "roughness = -0.1", "须 ∈ [0, 1]"},
		{"color_component_zero", "baseColor = { 0.190, 0.310, 0.570, 1.0 }",
			"baseColor = { 0.0, 0.310, 0.570, 1.0 }", "须 ∈ (0, 1]"},
		{"color_component_above_one", "baseColor = { 0.190, 0.310, 0.570, 1.0 }",
			"baseColor = { 1.5, 0.310, 0.570, 1.0 }", "须 ∈ (0, 1]"},
		{"color_alpha_not_one", "baseColor = { 0.190, 0.310, 0.570, 1.0 }",
			"baseColor = { 0.190, 0.310, 0.570, 0.5 }", "必须恰为 1.0"},
		{"color_three_components", "baseColor = { 0.190, 0.310, 0.570, 1.0 }",
			"baseColor = { 0.190, 0.310, 0.570 }", "应为 4 个分量"},
		{"color_component_is_string", "baseColor = { 0.190, 0.310, 0.570, 1.0 }",
			"baseColor = { \"x\", 0.310, 0.570, 1.0 }", "应为 number"},
		{"duplicate_type", "type = \"proc_ground\"", "type = \"proc_box\"", "type 'proc_box' 重复登记"},
		{"duplicate_key", "key = \"builtin:proc_ground\"", "key = \"builtin:proc_box\"",
			"key 'builtin:proc_box' 重复登记"},
		{"unknown_role", "role = \"wall\"", "role = \"ceiling\"", "只准"},
		{"no_ground_role", "role = \"ground\"", "role = \"wall\"", "恰好一枚"},
		{"two_ground_roles", "role = \"wall\"", "role = \"ground\"", "恰好一枚"},
		{"no_wall_role", " role = \"wall\",", removed, "没有任何 role"},
	};
	static_cast<void>(removed);
	for (const auto& c : cases) {
		INFO("变异 '" << c.tag << "'");
		const std::string message = loadFail(c.tag, mutate(c.anchor, c.replacement));
		// 每条都要求消息点名到**具体形态**（只有一句"装载失败"= 不可归因）
		INFO("实得消息：" << message);
		CHECK(message.find(c.wantInMessage) != std::string::npos);
		CHECK(message.find("procedural preset data") != std::string::npos);
	}
}

TEST_CASE("proc_preset_data：沙箱禁 require（配置执行域不是脚本引擎）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 正半：合法档里没有 require；反半：require 被置 nil ⟹ 调用即解析失败（不是静默忽略）。
	const std::string body = "return require('something')";
	TempFile f("sandbox", body);
	const auto got = loadProceduralPresetData(f.pathStr());
	CHECK_FALSE(got.has_value());
}

TEST_CASE("proc_preset_data：值域判据是纯函数（正半放行合法值 + 反半逐条点名）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 正半：内置档每一枚都过（判据不是恒非空）
	for (const auto& p : procPresets().presets) {
		INFO("预设 " << p.type);
		CHECK(checkProceduralPresetValues(p).empty());
	}
	// 三种形态各跑一遍：值域判据吃的是 shape 用到的那几个字段，只测 box 会放过"球不校验半径"。
	// ⚠ C 数组而不是 `for (x : {...})`：后者要 `std::initializer_list`（modules 环境坑）。
	const ProcShapeKind shapes[]{ProcShapeKind::box, ProcShapeKind::box3, ProcShapeKind::uvSphere};
	struct Bad {
		std::string_view what;
		void (*apply)(ProceduralPreset&);
	};
	const Bad bads[]{
		{"box 半轴 0", [](ProceduralPreset& p) { p.halfExtent = 0.0f; }},
		{"box3 半厚 0", [](ProceduralPreset& p) { p.halfThickness = 0.0f; }},
		{"球半径负", [](ProceduralPreset& p) { p.radius = -1.0f; }},
		{"球 stacks 太小", [](ProceduralPreset& p) { p.stacks = 2u; }},
		{"球 slices 太小", [](ProceduralPreset& p) { p.slices = 1u; }},
		{"metallic 越界", [](ProceduralPreset& p) { p.appearance.metallic = 2.0f; }},
		{"roughness 越界", [](ProceduralPreset& p) { p.appearance.roughness = 1.5f; }},
		{"baseColor 分量为 0", [](ProceduralPreset& p) { p.appearance.baseColor.g = 0.0f; }},
		{"baseColor alpha 非 1", [](ProceduralPreset& p) { p.appearance.baseColor.a = 0.5f; }},
		{"亮度接近黑", [](ProceduralPreset& p) {
			 // 三分量各自 > 0（过值域下界）但 Rec.709 亮度 0.02 < 0.10 ⟹ 只有亮度这条判据会红，
				// 与"分量为 0"那条分工清楚（两条不是同一条读数的重复）。
			 p.appearance.baseColor = glm::vec4{0.02f, 0.02f, 0.02f, 1.0f};
		 }},
	};
	// 外观类违例与 shape 无关（三种形态都该红）；几何类违例只在对应形态下有意义
	//（box 不读 halfThickness，硬要它红就是给判据加它不负责的事）。
	const auto relevant = [](const Bad& b, ProcShapeKind shape) {
		if (b.what.find("半轴") != std::string_view::npos)
			return shape == ProcShapeKind::box;
		if (b.what.find("半厚") != std::string_view::npos)
			return shape == ProcShapeKind::box3;
		if (b.what.find("球") != std::string_view::npos)
			return shape == ProcShapeKind::uvSphere;
		return true;
	};
	for (const auto& b : bads)
		for (const ProcShapeKind shape : shapes) {
			INFO("违例 " << b.what << " shape = " << static_cast<int>(shape));
			// 阳性锚点：基线本身必须**合法**（否则"出消息"可能从进场就带着，判据没判任何东西）
			const ProceduralPreset legal = makeLegalOf(shape);
			REQUIRE(checkProceduralPresetValues(legal).empty());
			ProceduralPreset p = legal;
			b.apply(p);
			const std::string why = checkProceduralPresetValues(p);
			if (!relevant(b, shape)) {
				// 反向对照：不相关的字段被改坏 ⟹ 判据**不许**出声（它只管该形态用到的字段）。
				// 这一条同时钉住"box 的 halfThickness = 0 不算违例"不是漏判，而是职责边界。
				CHECK(why.empty());
				continue;
			}
			CHECK_FALSE(why.empty());
			CHECK(why.find("proc_probe") != std::string::npos);  // 消息点名是哪个预设
		}
}

TEST_CASE("proc_preset_data：色度距离 helper 自证（同色 = 0 / 明度无关 / 退化色不出 nan）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	const glm::vec4 red{0.8f, 0.1f, 0.1f, 1.0f};
	// 阳性锚点：与自己比恰为 0（否则"距离恒 ≥ 0.10"的判据是空壳）
	CHECK(procChromaDistance(red, red) == 0.0);
	// 🔴 与明度无关：整体乘同一个正数之后色度距离**逐位不变**（这正是"分的是色相不是明暗"的定义）
	const glm::vec4 dimmer{0.8f * 0.5f, 0.1f * 0.5f, 0.1f * 0.5f, 1.0f};
	CHECK(procChromaDistance(red, dimmer) == 0.0);
	// 反向：真换个色相就必须有距离
	CHECK(procChromaDistance(red, glm::vec4{0.1f, 0.8f, 0.1f, 1.0f}) > kProcMinChromaDistance);
	// 退化色（全黑）返回**有限大值**而不是 nan：nan 会让"≥ 下限"恒假、红得查不出原因
	const double degenerate = procChromaDistance(glm::vec4{0.0f, 0.0f, 0.0f, 1.0f}, red);
	CHECK(degenerate > 0.0);
	CHECK(degenerate == degenerate);
	// 亮度：Rec.709 系数手算（0.2126 + 0.7152 + 0.0722 = 1 的闭式核对）
	CHECK(procLuma(glm::vec4{1.0f, 1.0f, 1.0f, 1.0f}) == doctest::Approx(1.0).epsilon(1e-12));
	CHECK(procLuma(glm::vec4{1.0f, 0.0f, 0.0f, 1.0f}) == doctest::Approx(0.2126).epsilon(1e-6));
	CHECK(procLuma(glm::vec4{0.0f, 1.0f, 0.0f, 1.0f}) == doctest::Approx(0.7152).epsilon(1e-6));
	CHECK(procLuma(glm::vec4{0.0f, 0.0f, 1.0f, 1.0f}) == doctest::Approx(0.0722).epsilon(1e-6));
}

TEST_CASE("proc_preset_data：薄板谓词两半边（内置档放行 + 三种坏形态出声）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 正半
	CHECK(procWallIsThin(*findPresetByRole(procPresets(), "wall")));
	// 反半：正方体 / 厚砖 / 躺平的板（三种都"看着像有块东西摆着"，而凹角信号全没了）
	ProceduralPreset cube = makeRaw("proc_cube_wall", "wall", ProcShapeKind::box3);
	cube.halfWidth = cube.halfHeight = cube.halfThickness = 1.0f;
	CHECK_FALSE(procWallIsThin(cube));
	ProceduralPreset brick = makeRaw("proc_brick", "wall", ProcShapeKind::box3);
	brick.halfWidth = 4.0f;
	brick.halfHeight = 2.5f;
	brick.halfThickness = 2.0f;  // 三轴互不相等，但 t×10 = 20 > 4 ⟹ 不是薄板
	CHECK_FALSE(procWallIsThin(brick));
	ProceduralPreset lying = makeRaw("proc_lying", "wall", ProcShapeKind::box3);
	lying.halfWidth = 4.0f;
	lying.halfHeight = 0.05f;
	lying.halfThickness = 2.5f;  // 高 < 厚 ⟹ 躺在地上的一块板，不是"立着的墙"
	CHECK_FALSE(procWallIsThin(lying));
	// 反向的反向：把上面那枚"厚砖"的厚度改回 0.05 就放行（谓词不是恒假）
	brick.halfThickness = 0.05f;
	CHECK(procWallIsThin(brick));
}

TEST_CASE("proc_preset_data：色度可辨谓词两半边（内置档放行 + 同色与近亲色出声）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 正半
	CHECK(procColorsAreSeparable(procPresets()));
	// 反半 ①：两枚逐位同色（= 本仓真犯过的原 bug：地面复用盒外观）
	ProceduralPresetTable sameColor = procPresets();
	for (auto& p : sameColor.presets)
		if (p.role == "ground")
			p.appearance = findByType(sameColor, "proc_box")->appearance;
	CHECK_FALSE(procColorsAreSeparable(sameColor));
	// 反半 ②：**同色相只差一档明暗**（逐位不同，但色度距离 = 0）——只钉"逐位不同"会放过它，
	// 而这正是"画面照样是一坨灰"的那个形态（skill kdx-test-discipline：要测弱化，不只测删除）
	ProceduralPresetTable dimmed = procPresets();
	for (auto& p : dimmed.presets)
		if (p.role == "ground") {
			const glm::vec4 box = findByType(dimmed, "proc_box")->appearance.baseColor;
			p.appearance.baseColor = glm::vec4{box.r * 0.5f, box.g * 0.5f, box.b * 0.5f, 1.0f};
		}
	CHECK_FALSE(procColorsAreSeparable(dimmed));
	// 反向的反向：把地面换回内置档那枚颜色就放行（谓词不是恒假）
	for (auto& p : dimmed.presets)
		if (p.role == "ground")
			p.appearance = findByType(procPresets(), "proc_ground")->appearance;
	CHECK(procColorsAreSeparable(dimmed));
	// 🔴 如实登记的**边界**：单元素表上"两两"循环恒真 ⟹ 谓词返回 true。
	// 空集合的守卫**不在这里**，在 `checkProceduralPresetsUsable`（那条有枚数前提守卫）。
	// 把这条写成 CHECK_FALSE 会是错的期望值；写出来是为了让后来者一眼看到守卫在哪一层。
	ProceduralPresetTable single;
	single.presets.push_back(makeRaw("proc_only", "", ProcShapeKind::box));
	CHECK(procColorsAreSeparable(single));
	CHECK_FALSE(checkProceduralPresetsUsable(single).empty());  // 守卫在 usable 这一层
}

TEST_CASE("proc_preset_data：地面压暗谓词两半边（内置档放行 + 四种坏形态出声）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 正半
	CHECK(procGroundIsDarkened(procPresets()));
	// 反半 ①：地面调回盒的量级（本刀变异 ① 的形态）
	ProceduralPresetTable brightened = procPresets();
	for (auto& p : brightened.presets)
		if (p.role == "ground")
			p.appearance.baseColor = findByType(brightened, "proc_box")->appearance.baseColor;
	CHECK_FALSE(procGroundIsDarkened(brightened));
	// 反半 ②：**弱化**半边——地面只比盒暗一点点（比值 0.9，仍"暗于"但不"明显暗"）。
	// 只测①会以为"暗于就绿"，只测②会以为"任何比例都绿"，两条读数互不包含。
	ProceduralPresetTable slightly = procPresets();
	for (auto& p : slightly.presets)
		if (p.role == "ground") {
			const glm::vec4 box = findByType(slightly, "proc_box")->appearance.baseColor;
			p.appearance.baseColor = glm::vec4{box.r * 0.9f, box.g * 0.9f, box.b * 0.9f, 1.0f};
		}
	CHECK_FALSE(procGroundIsDarkened(slightly));
	// 反半 ③：靠"把地面压到接近黑"通过比值（下界与比值上界必须**同时**成立）
	ProceduralPresetTable crushed = procPresets();
	for (auto& p : crushed.presets)
		if (p.role == "ground")
			p.appearance.baseColor = glm::vec4{0.02f, 0.02f, 0.02f, 1.0f};
	CHECK_FALSE(procGroundIsDarkened(crushed));
	// 反半 ④：没有地面的表**不许**当成"通过"
	ProceduralPresetTable noGround = procPresets();
	const auto ground = std::ranges::find_if(noGround.presets,
		[](const ProceduralPreset& p) { return p.role == "ground"; });
	REQUIRE(ground != noGround.presets.end());
	noGround.presets.erase(ground);
	CHECK_FALSE(procGroundIsDarkened(noGround));
	// 反向的反向：内置档原样放行（谓词不是恒假）
	CHECK(procGroundIsDarkened(procPresets()));
}

TEST_CASE("proc_preset_data：启动期可用性判据两半边（内置档零违例 + 四类坏档逐类出声）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// 正半（= 启动校验今天不会响；反半在 test_procedural_presets 里由"改坏一处必须出声"承担）
	CHECK(checkProceduralPresetsUsable(procPresets()).empty());
	// 前提守卫：空表 / 单元素表**必须**出声（否则"两两判据"在空集合上恒真 = 假绿）
	ProceduralPresetTable empty;
	CHECK_FALSE(checkProceduralPresetsUsable(empty).empty());
	ProceduralPresetTable single;
	single.presets.push_back(makeRaw("proc_only", "ground", ProcShapeKind::box));
	CHECK_FALSE(checkProceduralPresetsUsable(single).empty());
	// 反半 ①：同色（本刀变异 ①）
	ProceduralPresetTable sameColor = procPresets();
	for (auto& p : sameColor.presets)
		if (p.role == "ground")
			p.appearance = findByType(sameColor, "proc_box")->appearance;
	CHECK_FALSE(checkProceduralPresetsUsable(sameColor).empty());
	// 反半 ②：墙写成厚砖（本刀变异 ②）
	ProceduralPresetTable brick = procPresets();
	for (auto& p : brick.presets)
		if (p.role == "wall")
			p.halfHeight = p.halfWidth;  // 两个半轴相等 ⟹ 既不是薄板、也过不了"互不相等"
	CHECK_FALSE(checkProceduralPresetsUsable(brick).empty());
	// 反半 ③：地面调亮到球那枚的量级
	ProceduralPresetTable bright = procPresets();
	for (auto& p : bright.presets)
		if (p.role == "ground")
			p.appearance.baseColor = findByType(bright, "proc_sphere")->appearance.baseColor;
	CHECK_FALSE(checkProceduralPresetsUsable(bright).empty());
	// 反向的反向：以上三处**逐条还原**后必须回到零违例（判据不是恒非空）
	ProceduralPresetTable restored = brick;
	for (auto& p : restored.presets) {
		if (p.role == "ground")
			p.appearance = findByType(procPresets(), "proc_ground")->appearance;
		if (p.role == "wall")
			p.halfHeight = 2.5f;
	}
	CHECK(checkProceduralPresetsUsable(restored).empty());
}

TEST_CASE("proc_preset_data：shapeNameOf / procShapeKindOf 同一张映射（拼写只有一份）") {
	builtinDataPath();  // 内置档 = 源树那份（引擎的 CWD 相对路径在测试里打不开）
	// ⚠ C 数组而不是 `for (x : {...})`：后者要 `std::initializer_list`（modules 环境坑）。
	const std::string_view names[]{"box", "box3", "uv_sphere"};
	for (const std::string_view name : names) {
		INFO("拼写 " << name);
		const auto kind = procShapeKindOf(name);
		REQUIRE(kind.has_value());
		CHECK(shapeNameOf(*kind) == name);  // 往返：拼写 → 枚举 → 拼写
	}
	// 反向：未知拼写不认领（装载器据此报启动错误）
	CHECK_FALSE(procShapeKindOf("sphere").has_value());
	CHECK_FALSE(procShapeKindOf("Box").has_value());
	CHECK_FALSE(procShapeKindOf("").has_value());
}

}  // namespace Knodax
