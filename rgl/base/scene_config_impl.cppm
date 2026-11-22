module;
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // rootTransformOf（translate/rotate/scale 组装，原 main_scene 的 lambda）
#include <fmt/format.h>
#include <filesystem>
module scene_config:impl;

import scene_config;          // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import scene_config_entity;   // parseEntityItem（entities 段单条目解析；见该模块文件头）
import scene_config_profile;  // scene_profile 选择键 → loadAndApplySceneProfile（路径拼接 + 合并，见该模块文件头）
import rlstd;
import vkerror;
import rllogger;
import scene_context;
import lua_config;
import lua_read;  // 批 0（相对坐标计划）：readVec3 的唯一一份实现（这里与 camera_config_impl 曾各有一份逐行同构副本）
import asset_profile;  // 债-161 批 B：applyUnitScale（rootTransformOf 的资产单位修正，恒等早退 = 门关逐位不变）
import material_wiring;  // 材质接线收敛刀 2：从同目录 material_wiring.lua 覆盖 pipelines/两族风格表/pattern

namespace RGL {

// defaultSceneConfig/loadSceneConfig 定义（2026-09-02 编译提速 A 方案）：Lua 实现移出
// 接口 TU；本单元是叶子边。
// Phase 8 批次 ②b 拆债：loadSceneConfig（175 行）按段拆 parse* helper，主函数
// 只剩沙箱建立 + dofile + 段调度；environment 段新增 hdr/hdr_size 可选字段。

/** 顶层表取字符串字段（缺失/非表 = no-op 回落现值）。 */
void readStr(const LuaTable& table, const char* key, std::string& into) {
	std::optional<std::string> v = table[key].asString();
	if (v)
		into = *v;
}

/** 顶层表取 float 字段（缺失 = no-op 回落现值）。 */
void readFloat(const LuaTable& table, const char* key, float& into) {
	std::optional<float> v = table[key].asFloat();
	if (v)
		into = *v;
}

/** 顶层表取 bool 字段（缺失 = no-op 回落现值）。 */
void readBool(const LuaTable& table, const char* key, bool& into) {
	std::optional<bool> v = table[key].asBool();
	if (v)
		into = *v;
}

/** defaultSceneConfig 定义（接口注释见 scene_config.cppm）：内建管线集 + material_rules + spin。
 *  原 styles 表（风格→forward 规格）与 forward/skybox 规格已随刀②.2 删除。 */
SceneConfig defaultSceneConfig() {
	SceneConfig cfg;
	// 材质类别收敛：deferred 一份（刀 B）、透明两份（刀 C：base + unlit），类别都走逐物体
	// od.materialClass 运行时数据。默认集 4 条（cube + deferred_geometry + transparent + unlit）。
	cfg.pipelines = {
		{"cube", "generated_shaders/cube.mesh.spv", "generated_shaders/cube.frag.spv"},
		{"deferred_geometry", "generated_shaders/model.mesh.spv", "generated_shaders/deferred_geometry.frag.spv"},
		{"transparent", "generated_shaders/model.mesh.spv",
			"generated_shaders/transparent.frag.spv"},
		{"transparent_unlit", "generated_shaders/model.mesh.spv",
			"generated_shaders/transparent_unlit.frag.spv"},
	};
	// 原 cfg.materialRules = {{Emissive→light}, {Foliage→vegetation}} 已删（债-161 批 B）：
	// 那两条是 **bistro 的命名习惯**被编译进引擎当全局默认，换资产即整批静默作废，且它让
	// 「回落面」永远非空 ⟹ pattern 表永远删不掉（plan §3「pattern 表清零即删」）。
	// 风格的第一来源 = 资产 sidecar 精确名登记（bistro 的 22 条已按实测迁进
	// models/bistro_exterior.rgl.lua）；本表**默认空**，只在 scene.lua 写了 material_styles
	// 时才有内容（无 sidecar 的资产的兜底路，命中即 warn）。判据 =
	// tests/test_scene_config.cppm「缺文件回落默认」+「查序」两组。
	// 材质类别收敛刀 B：deferred 族没有风格维度（一份覆盖所有类别，类别走运行时 enum），
	// 本表**空** = 所有 deferred 材质都回落 kDeferredGeometrySpec（= deferred_geometry）。
	// 旧版 unlit 上榜的理由（缺表回落会静默当 PBR 打光）已不成立——deferred_geometry
	// 现在按逐物体 materialClass 走 unlit 谓词，不再是"被当 PBR 打光"。
	cfg.deferredStyleMap = {};
	// 透明族刀 C：veg/lamp 并入 base（运行时 class），只剩 unlit 一格（偏导早退保守单列）。
	// 缺省回落 transparent 本体 = PBR 前向；pbr 不上榜 = 两族回落值本身。
	cfg.transparentStyleMap = {{"unlit", "transparent_unlit"}};
	cfg.spin = true;
	return cfg;
}

/** patternStyleForMaterial 定义（契约见 scene_config.cppm：匹配本体只此一份，查序与审计共用）。 */
const std::string* patternStyleForMaterial(const SceneConfig& scene, std::string_view materialName) {
	for (const auto& [pattern, styleKey] : scene.materialRules)
		if (materialName.find(pattern) != std::string_view::npos)
			return &styleKey;
	return nullptr;
}

/**
 * resolvePipelineSpecName 定义（契约见 scene_config.cppm，三步派生 + blend 护栏都在那里）。
 * 🔴 查序（债-161 批 B）：`unlit` 元数据 → sidecar 精确名登记 → pattern 回落 → pbr。
 * 前两条**互斥且有序**：登记是显式真相，命中就不再问 pattern（否则改名/加登记时
 * 两条来源同时生效，谁赢取决于谁先写——正是本批要杀的形态）；unlit 排在登记之前，
 * 因为它是资产自己声明的元数据而不是按名字猜（登记落在 unlit 图元上由
 * asset_profile::applyProfileStyles 当场 warn，不静默失效）。
 * 本函数**不出声**（它是纯函数，而 C1 每图元调一次 = 一次刷屏 1591×2 行）：「pattern 回落
 * 正在被依赖」这件事由装载期审计点名一次一个材质名，判据源同一个
 * patternStyleForMaterial（→ main_assets.cppm::warnPatternFallbacks）。
 */
std::string resolvePipelineSpecName(const SceneConfig& scene, std::string_view materialName,
	bool unlit, bool alphaModeBlend, std::string_view profileStyle) {
	std::string style = unlit ? "unlit" : "pbr";
	if (!unlit) {
		if (!profileStyle.empty())
			style = std::string{profileStyle};
		else if (const std::string* hit = patternStyleForMaterial(scene, materialName))
			style = *hit;  // 兼容层（装载期审计对它点名一次一个名字，见函数头）
	}
	// 🔴 族判据在风格查表**之前**：blend 图元永不查 deferredStyleMap（护栏本体，理由见接口注释）
	const auto& map = alphaModeBlend ? scene.transparentStyleMap : scene.deferredStyleMap;
	const auto it = map.find(style);
	if (it != map.end())
		return it->second;
	return alphaModeBlend ? std::string{kTransparentSpec} : std::string{kDeferredGeometrySpec};
}

namespace {

/**
 * 键表 = 「解析器认识哪些键」的单一真相源（diagnostics 的 kGateEcho 同角色，债-11）：
 * ① 未知键 lint 的判据表；② tests 里「读过的键集合 == 键表键集合」双向覆盖率断言的输入。
 * 子表字段用 `表名.字段`；map 段（deferred_styles）键名任意只记表名——债-129
 * 第三刀起这同时是**下钻豁免声明**（未知键 lint 只钻键表声明了 `块.` 点分前缀的块，
 * 裸表名 = 不钻，见 declaresNestedKeys）；数组段（entities/pipelines/lights）按条目
 * 字段记 `表名.字段`（条目内字段名固定）。
 * ⚠ **原生数组**（尺寸自动推导）不是 `std::array<T, N>`——shadow_config_impl 同款教训：
 * N 写错时 std::array 不报错而是零填充。
 */
constexpr std::string_view kSceneKeys[]{
	"model",
	"scene_profile",
	"physics.script",
	"spin",
	"spin_frame_angle",
	"spin_axis",
	"cube",
	"exposure",
	"ao.strength",
	"taa.feedback",
	"taa.jitter_scale",
	"taa.motion_compensation",
	"taa.base_space",
	"taa.reprojection",
	"taa.diag_reject",
	"taa.input_kernel",
	"taa.clip_mode",
	"taa.clip_soft",
	"entities.type",
	"entities.file",
	"entities.position",
	"entities.rotation",
	"entities.scale",
	"entities.physics.motion",
	"entities.physics.shape",
	"entities.physics.half_extents",
	"entities.physics.radius",
	"entities.physics.mass",
	"entities.physics.friction",
	"entities.physics.restitution",
	"pipelines.name",
	"pipelines.mesh",
	"pipelines.frag",
	"light.direction",
	"light.color",
	"light.intensity",
	"light.ambient",
	"lights.direction",
	"lights.position",
	"lights.color",
	"lights.intensity",
	"lights.range",
	"lights.type",
	"environment.dir",
	"environment.faces",
	"environment.intensity",
	"environment.hdr",
	"environment.hdr_size",
	"environment.sh_band_gain",
	"material_styles.pattern",
	"material_styles.style",
	"deferred_styles",
	"transparent_styles",
};

/**
 * 键表是否声明了 `块.` 前缀的点分键（= 该块是**固定字段块**，可下钻；债-129 第三刀，
 * runtime_config_impl 同构）。🔴 本 loader 是这条前缀条件存在的理由：scene.lua 的
 * deferred_styles 是**开放 map**（子键 = 用户自起的材质名，键表里没有），
 * 键表只有裸表名 ⟹ false ⟹ 不钻——无条件下钻会把 `deferred_styles.my_style` 报成未知键。
 * 数组段（entities/pipelines/material_styles）虽声明了点分前缀，但条目子键是数字
 * 不是字符串键 ⟹ 下钻天然不贡献。
 * @param block 顶层键名（候选块名）
 */
bool declaresNestedKeys(std::string_view block) {
	for (const auto& k : kSceneKeys) {
		const auto dot = k.find('.');
		if (dot != std::string_view::npos && k.substr(0, dot) == block)
			return true;
	}
	return false;
}

/**
 * 「文件里实际出现的键」采集（diagnostics 的 collectPresentKeys 同构，未知键 lint
 * 的输入；present 来自文件本体不来自读取动作）。顶层键照旧记；债-129 第三刀：键表声明了
 * `块.` 点分前缀的块（ao/taa/entities/pipelines/light/lights/environment/material_styles）
 * **下钻一层**，字符串子键以 `块.子键` 追加；开放 map（deferred_styles）不钻
 * （判据见 declaresNestedKeys）。
 * @param root 配置根表
 * @param trace 键轨迹（present 追加目标）
 */
void collectPresentKeys(const LuaTable& root, SceneKeyTrace& trace) {
	for (auto&& kv : root.entries()) {
		std::optional<std::string> k = kv.first.asString();
		if (!k)
			continue;
		trace.present.push_back(*k);
		if (!declaresNestedKeys(*k) || kv.second.get_type() != LuaType::Table)
			continue;
		const LuaTable sub = asTable(kv.second);
		for (auto&& child : sub.entries())
			if (std::optional<std::string> ck = child.first.asString())
				trace.present.push_back(fmt::format("{}.{}", *k, *ck));
	}
}

/**
 * 单键已知判据（lintUnknownSceneKeys 的判据本体，债-11 + 债-129 第三刀）：**含 `.`**
 * 的键（下钻采集的 `块.子键`）🔴 必须是键表的**精确成员**；**不含 `.`** 的键保持原判据
 * （键表任一键名的「`.` 前缀」等于它即已知——map 段裸表名走这条）。抽成函数是认知
 * 复杂度红线（先例 applyAaKey）。
 * @param key present 里的键名
 */
bool isKnownSceneKey(std::string_view key) {
	const bool dotted = key.find('.') != std::string::npos;
	for (const auto& k : kSceneKeys) {
		const bool hit = dotted ? (k == key)                      // 点分名 = 精确成员
		                        : (k.substr(0, k.find('.')) == key);  // 无 `.` 时 = 全名比对
		if (hit)
			return true;
	}
	return false;
}

/**
 * 未知键 lint（lintUnknownDiagnosticsKeys 同判据，债-11 + 债-129 第三刀）：present 里
 * 每个键过 isKnownSceneKey（顶层 = 前缀判据、点分名 = 精确成员，判据本体见该函数）。
 * 判据来自键表本身（= 解析器键名真相源），不另立名单——覆盖率护栏（测试）保证键表 ⊥
 * 解析器不会漂移，本函数因此只需查一张表。
 * @param trace 解析期键轨迹
 */
void lintUnknownSceneKeys(const SceneKeyTrace& trace) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	for (const auto& key : trace.present)
		if (!isKnownSceneKey(key))
			logger->warn("scene: 未知键 '{}'（解析器不读它，拼错？已忽略）", key);
}

/**
 * entities 段解析（Phase 6 批次 5：场景构成数据驱动列表，非空 = 权威；缺段 =
 * 回落旧 model/cube 字段合成，既有配置零改动等价）。type 白名单 = `kEntityTypes`（判据与消息
 * 同源，本注释不抄名单——抄一次漂一次），transform 全可选（position/rotation 欧拉角度/scale 均匀）。
 * 键轨迹在段入口**无条件**记全五个字段键（解析器全量问一遍 = 覆盖率护栏的输入，
 * 同 shadow applyTuningBlock 的口径；条目内重复读不重复记）。physics 的七个子键同口径
 * 无条件记录（unknown-key 的深挖判据在 `parsePhysicsEntity` 内部，不在键轨迹里）。
 * @param root 配置根表
 * @param cfg 目标配置（读 modelPath/showCube 做缺段合成，写 entities）
 * @param trace 键轨迹
 * @return 结构违例（未知 type / model 缺 file / scale≤0 / physics 非法）= Error
 */
std::expected<void, Error> parseEntities(const LuaTable& root, SceneConfig& cfg,
	SceneKeyTrace& trace) {
	// 🔴 显式覆盖判据 = **entities 表在场**（空数组也算；model 缺段合成的那条不算）。
	// 场景档合并侧拿这枚标志决定「全局与场景档是否抢同一把交椅」，判据只此一处。
	cfg.entitiesOverridden = root.getTable("entities").valid();
	trace.read.emplace_back("entities.type");
	trace.read.emplace_back("entities.file");
	trace.read.emplace_back("entities.position");
	trace.read.emplace_back("entities.rotation");
	trace.read.emplace_back("entities.scale");
	trace.read.emplace_back("entities.physics.motion");
	trace.read.emplace_back("entities.physics.shape");
	trace.read.emplace_back("entities.physics.half_extents");
	trace.read.emplace_back("entities.physics.radius");
	trace.read.emplace_back("entities.physics.mass");
	trace.read.emplace_back("entities.physics.friction");
	trace.read.emplace_back("entities.physics.restitution");
	const LuaTable entities = root.getTable("entities");
	if (entities.valid()) {
		cfg.entities.clear();
		for (int i = 0; i < static_cast<int>(entities.size()); ++i) {
			const LuaTable item = entities.getTable(i);
			auto ent = parseEntityItem(item, i + 1);
			if (!ent)
				return std::unexpected(std::move(ent).error());
			cfg.entities.push_back(std::move(*ent));
		}
	}
	// 缺段兼容合成（entities 空 = 旧 model/cube 字段语义，行为逐位不变）
	if (cfg.entities.empty()) {
		if (!cfg.modelPath.empty())
			cfg.entities.push_back(SceneEntityDesc{.type = "model", .file = cfg.modelPath});
		if (cfg.showCube)
			cfg.entities.push_back(SceneEntityDesc{.type = "cube"});
	}
	return {};
}

/**
 * pipelines 段解析（条目名 → SPV 路径规格表，非空覆盖默认六条）。
 * 键轨迹在段入口无条件记全三个字段键（同 parseEntities 口径）。
 * @param root 配置根表
 * @param cfg 目标配置（写 pipelines）
 * @param trace 键轨迹
 * @return 缺 name = Error
 */
std::expected<void, Error> parsePipelines(const LuaTable& root, SceneConfig& cfg,
	SceneKeyTrace& trace) {
	trace.read.emplace_back("pipelines.name");
	trace.read.emplace_back("pipelines.mesh");
	trace.read.emplace_back("pipelines.frag");
	const LuaTable pipelines = root.getTable("pipelines");
	if (!pipelines.valid())
		return {};
	cfg.pipelines.clear();
	for (int i = 0; i < static_cast<int>(pipelines.size()); ++i) {
		const LuaTable item = pipelines.getTable(i);
		PipelineSpec spec;
		readStr(item, "name", spec.name);
		readStr(item, "mesh", spec.meshSpv);
		readStr(item, "frag", spec.fragSpv);
		if (spec.name.empty())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene config: pipeline[{}] missing 'name'", i + 1)});
		cfg.pipelines.push_back(std::move(spec));
	}
	return {};
}

/**
 * light 单灯段 + lights 多灯列表段解析（Phase 5 批次 2 / Phase 7 D3）。
 * lights 缺段回落合成 [light] 单灯（lights[0] = 主光）；per-light 不解析 ambient
 *（场景共享项，仅 lights[0] 进 scene data @36）。type=0 定向 / 1 点光。
 * ambient 语义：light 段是唯一可配源——lights 段被采用时 lights[0].ambient 也取
 * light 段值（否则 lights 段一存在，light.ambient 就成死配置、静默回落组件默认）。
 * 键轨迹在段入口无条件记全 light 四键 + lights 六键（同 parseEntities 口径）。
 * @param root 配置根表
 * @param cfg 目标配置（写 light/lights）
 * @param trace 键轨迹
 */
void parseLights(const LuaTable& root, SceneConfig& cfg, SceneKeyTrace& trace) {
	trace.read.emplace_back("light.direction");
	trace.read.emplace_back("light.color");
	trace.read.emplace_back("light.intensity");
	trace.read.emplace_back("light.ambient");
	trace.read.emplace_back("lights.direction");
	trace.read.emplace_back("lights.position");
	trace.read.emplace_back("lights.color");
	trace.read.emplace_back("lights.intensity");
	trace.read.emplace_back("lights.range");
	trace.read.emplace_back("lights.type");
	const LuaTable light = root.getTable("light");
	if (light.valid()) {
		// 🔴 显式覆盖判据 = **实际出现了字段**，不是"表在场"（与 parseEnvironment 排除
		// sh_band_gain 同一条理由：一个空块不该把另一个来源的整块压掉）。消费者 =
		// scene_sidecar_defaults 的合并优先级（docs/场景配置下沉_plan.md）。
		cfg.lightOverridden = light["direction"].valid() || light["color"].valid()
			|| light["intensity"].valid() || light["ambient"].valid();
		// direction/color/ambient 都是**方向量/颜色**（落库 float 契约）⟹ 统一读 double、
		// 落库处显式收窄；本段唯一的位量是下面 per-light 的 position（绝对层，不收窄）
		cfg.light.direction = glm::vec3(readVec3(light, "direction", glm::dvec3(cfg.light.direction)));
		cfg.light.color = glm::vec3(readVec3(light, "color", glm::dvec3(cfg.light.color)));
		readFloat(light, "intensity", cfg.light.intensity);
		cfg.light.ambient = glm::vec3(readVec3(light, "ambient", glm::dvec3(cfg.light.ambient)));
	}
	const LuaTable lights = root.getTable("lights");
	if (lights.valid()) {
		// 数组段没有"字段在场"这层判据（条目本身就是要不要有灯的决定）⟹ 表在场即算显式。
		// 它同时是合并侧「lights[0] 不许被 sidecar 改写」的另一半判据（见该模块头注释的坑②）。
		cfg.lightsOverridden = true;
		for (uint32_t i = 0;; ++i) {
			const LuaTable lt = lights.getTable(static_cast<int>(i));
			if (!lt.valid())
				break;
			Light L;
			L.direction = glm::vec3(readVec3(lt, "direction", glm::dvec3(L.direction)));
			L.position = readVec3(lt, "position", L.position);  // 绝对层（dvec3）
			L.color = glm::vec3(readVec3(lt, "color", glm::dvec3(L.color)));
			readFloat(lt, "intensity", L.intensity);
			readFloat(lt, "range", L.range);
			float type = static_cast<float>(L.type);
			readFloat(lt, "type", type);
			L.type = static_cast<uint32_t>(type);
			cfg.lights.push_back(L);
		}
	}
	if (cfg.lights.empty()) {
		cfg.lights.push_back(cfg.light);  // 回落：旧单灯 light 段合成主光（lights[0]）
		return;
	}
	cfg.lights[0].ambient = cfg.light.ambient;
	// ambient = 场景共享项（仅 lights[0] 进 scene data @36），light 段保持唯一可配源；
	// per-light 不解析 ambient（契约见函数 doc）
	if (auto* logger = RLLogger::getInstance())
		logger->info("scene: lights 段生效（{} 灯），light 段仅作 ambient 源（per-light ambient 不解析）",
			cfg.lights.size());
}

/**
 * environment 段解析（Phase 5.5；enabled = 非空 hdr/dir/任一 faces 派生，见下）。faces 按 Vulkan 层序 0-5 排列。
 * Phase 8 ②b 新增 hdr（.hdr 环境路径，非空优先于 faces）+ hdr_size（重投影面边长，
 * 必须 2 的幂，默认 2048）。原 skybox 布尔（背景天穹开关，forward draw 侧 knob）已随
 * 刀②.2 删除（git:docs/archive/图变体收敛_plan.md §6.2：deferred 的天穹对应物 = intensity 总闸）。
 * 键轨迹在段入口无条件记全六个字段键（同 parseEntities 口径，
 * 记录先于一切早退分支）。
 * @param root 配置根表
 * @param cfg 目标配置（写 environment）
 * @param trace 键轨迹
 * @return hdr_size 非 2 的幂 = Error
 */
std::expected<void, Error> parseEnvironment(const LuaTable& root, SceneConfig& cfg,
	SceneKeyTrace& trace) {
	trace.read.emplace_back("environment.dir");
	trace.read.emplace_back("environment.faces");
	trace.read.emplace_back("environment.intensity");
	trace.read.emplace_back("environment.hdr");
	trace.read.emplace_back("environment.hdr_size");
	trace.read.emplace_back("environment.sh_band_gain");
	const LuaTable envTable = root.getTable("environment");
	if (!envTable.valid())
		return {};
	// 🔴 两个覆盖单元的显式判据（B 方案，语义与"为什么拆" → SceneConfig 那两枚标志的注释）：
	//   · 来源 = hdr / hdr_size / dir / faces 任一枚在场（`hdr_size` 归来源侧：它是那张 HDR
	//     重投影面的边长，换来源才要换它，单独写它而换不掉来源没有意义）；
	//   · 强度 = 只有 intensity 在场。
	// `sh_band_gain` **两枚都不算**（债-175 诊断旋钮，永远取全局）。为什么这条必须较真：出厂
	// configs/scene.lua 现在只剩 `environment = { sh_band_gain = ... }` 这一枚键，若"表在场"就算
	// 覆盖，那份只有旋钮的块会把 sidecar 的天空整块压掉 = 出厂黑天（判据 = tests「只有
	// sh_band_gain」那条）。消费者 = scene_sidecar_defaults。
	cfg.environmentOverridden = envTable["hdr"].valid() || envTable["hdr_size"].valid()
		|| envTable["dir"].valid() || envTable.getTable("faces").valid();
	cfg.environmentIntensityOverridden = envTable["intensity"].valid();
	readStr(envTable, "dir", cfg.environment.dir);
	const LuaTable faces = envTable.getTable("faces");
	if (faces.valid()) {
		for (int i = 0; i < 6; ++i) {
			std::optional<std::string> face = faces[i].asString();
			if (face)
				cfg.environment.faces[i] = *face;
		}
	}
	readFloat(envTable, "intensity", cfg.environment.intensity);
	readStr(envTable, "hdr", cfg.environment.hdr);
	// 🔴 enabled 判据从「表在场即 true」换成「真有可加载的来源」（判据本体 = 下面这一行）。
	// 为什么必须换：environment 段现在可以是**纯诊断块**（只有 sh_band_gain，出厂态就是），
	// 而 true 会让 main 去调 uploadEnvironment ⟹ 拿空 dir + 六个空面名去 cubemap（历史形态是
	// 启动报错，新来源下则 = 误开一个根本没有天空的环境）。
	// 排在 hdr_size 的早退**之前**：早退分支也得带着算好的 enabled 出去（同下面 sh_band_gain
	// 那条"新字段写在早退之后就静默不解析"的教训，同一个坑的两个方向）。
	cfg.environment.enabled = !cfg.environment.hdr.empty() || !cfg.environment.dir.empty()
		|| std::ranges::any_of(cfg.environment.faces, [](const std::string& f) { return !f.empty(); });
	// 债-175 量具：三带增益 `{ l0, l1, l2 }`（缺键 / 分量不齐 = 回落现值 = ShBandGain 初值）。
	// 🔴 必须排在下面 hdr_size 的早退**之前**：那个 `return {}` 是历史形态（hdr_size 曾是段内
	// 最后一个字段），新字段写在它后面就变成静默不解析——正是本项目登记的「配置改了没反应」。
	// double 读入、落库处收窄成 float（lua_read::readVec3 的类型契约：只此一份解析）。
	const glm::dvec3 gain = readVec3(envTable, "sh_band_gain",
		glm::dvec3{cfg.environment.shBandGain.l0, cfg.environment.shBandGain.l1,
			cfg.environment.shBandGain.l2});
	cfg.environment.shBandGain = ShBandGain{static_cast<float>(gain.x),
		static_cast<float>(gain.y), static_cast<float>(gain.z)};
	const LuaValue hdrSizeValue = envTable["hdr_size"];
	if (!hdrSizeValue.valid())
		return {};
	std::optional<float> hdrSize = hdrSizeValue.asFloat();
	if (!hdrSize)
		return {};
	cfg.environment.hdrSize = static_cast<uint32_t>(*hdrSize);
	const uint32_t s = cfg.environment.hdrSize;
	if (s == 0 || (s & (s - 1)) != 0)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: environment.hdr_size {} 须为 2 的幂", s)});
	return {};
}

/** 原 parseStyles（styles 表 → styleMap，Phase 4 批次 3）已随刀②.2 删除——forward 的
 *  风格路由半边消失（git:docs/archive/图变体收敛_plan.md §5）。 */

/** material_styles 解析（Phase 8 批次 F，材质名连连看：数组 { pattern=..., style=... }，
 * 有序首个命中；非空覆盖默认）。键轨迹在段入口无条件记 pattern/style 两键。 */
void parseMaterialStyles(const LuaTable& root, SceneConfig& cfg, SceneKeyTrace& trace) {
	trace.read.emplace_back("material_styles.pattern");
	trace.read.emplace_back("material_styles.style");
	const LuaTable rules = root.getTable("material_styles");
	if (!rules.valid())
		return;
	cfg.materialRules.clear();
	for (int i = 0; i < static_cast<int>(rules.size()); ++i) {
		const LuaTable item = rules.getTable(i);
		if (!item.valid())
			continue;
		std::optional<std::string> pattern = item["pattern"].asString();
		std::optional<std::string> style = item["style"].asString();
		if (pattern && style)
			cfg.materialRules.emplace_back(*pattern, *style);
	}
}

/** 风格→规格名 map 段解析（Phase 8 批次 F 的 deferred_styles 与透明混合管线刀1 新增的
 *  transparent_styles **共用同一段代码**：两份同构的「读表 → clear → 逐键填」就是两个真相源，
 *  将来加第三族时必漏其中一处）。非空覆盖默认；未列出的风格回落该族基础规格
 *  （回落点在 resolvePipelineSpecName，不在这里）。map 段只记表名 = 开放 map 不钻
 *  （子键是用户自起的风格名，见 declaresNestedKeys）。 */
void parseStyleMap(const LuaTable& root, const char* key,
	std::map<std::string, std::string>& into, SceneKeyTrace& trace) {
	trace.read.emplace_back(key);
	const LuaTable styles = root.getTable(key);
	if (!styles.valid())
		return;
	into.clear();
	for (auto [name, value] : styles.entries()) {
		const std::optional<std::string> keyName = name.asString();
		const std::optional<std::string> keyValue = value.asString();
		if (keyName && keyValue)
			into[*keyName] = *keyValue;
	}
}

}  // namespace

/**
 * 材质接线收敛刀 2：从 scene.lua **同目录**的 material_wiring.lua 覆盖接线四段
 * （pipelines / deferred_styles / transparent_styles / material_styles）。
 *
 * 为什么是"覆盖"而非"唯一来源"：`defaultSceneConfig()` 是纯函数（无路径、被 15+ 单测钉死），
 * qa 合成 profile 也自带 scene.lua 且**没有**同目录接线档——这些路径必须逐位不变。
 * 只有工厂 `configs/` 那份 scene.lua 旁边会拷接线档（RglRuntimeAssets 的 GLOB），于是
 * "工厂读数据档、其它路径回落 C++ 默认"这一刀既收敛了工厂真相，又不碰任何既有判据。
 *
 * 覆盖顺序 = 在 parse* 之后、lint 之前：数据档的值逐字等于原 C++ 默认 + scene.lua 四段
 * （刀 1 抄过来时逐字段对齐过）⟹ 工厂画面逐位不变。坏档 = unexpected（不静默用默认值）。
 */
std::expected<void, Error> overlayMaterialWiring(std::string_view scenePath, SceneConfig& cfg) {
	std::filesystem::path sp{std::string(scenePath)};
	const std::filesystem::path wiringPath = sp.parent_path() / "material_wiring.lua";
	std::error_code ec;
	if (!std::filesystem::exists(wiringPath, ec))
		return {};  // 门关：qa 合成档 / 测试临时档无接线档 → 保持原样
	auto w = loadMaterialWiring(wiringPath.string());
	if (!w)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("material wiring ({}): {}", wiringPath.string(), w.error().message)});
	if (auto* logger = RLLogger::getInstance())
		logger->info("material wiring: {} 生效（{} specs / {} routes / {} patterns）",
			wiringPath.string(), w->specs.size(), w->routes.size(), w->patterns.size());

	// pipelines：cube 内建规格 + 数据档 8 条（顺序 = 数据档数组序，dump 金标准同序）。
	cfg.pipelines.clear();
	cfg.pipelines.push_back({"cube", "generated_shaders/cube.mesh.spv",
		"generated_shaders/cube.frag.spv"});
	for (const auto& s : w->specs)
		cfg.pipelines.push_back({s.name, s.mesh, s.frag});

	cfg.materialRules.clear();
	for (const auto& p : w->patterns)
		cfg.materialRules.emplace_back(p.pattern, p.style);

	cfg.deferredStyleMap.clear();
	cfg.transparentStyleMap.clear();
	for (const auto& r : w->routes) {
		auto& into = r.family == WiringFamily::Deferred ? cfg.deferredStyleMap
			: cfg.transparentStyleMap;
		into[r.style] = r.spec;
	}
	return {};
}

/** loadSceneConfig 定义（接口注释见 scene_config.cppm）：沙箱 dofile + 段调度（entities/pipelines/lights/environment/material_styles/deferred_styles 各 parse* helper，Phase ②b 拆债；原 styles 段随刀②.2 删除）；缺文件回落默认。键轨迹 + 未知键 lint 同 diagnostics（债-11）。 */
[[nodiscard]] std::expected<SceneConfig, Error> loadSceneConfig(
	std::string_view path, SceneKeyTrace* trace) {
	auto* logger = RLLogger::getInstance();
	// 键轨迹**总是**记录（未知键 lint 在启动期就要工作，main 传 nullptr 也不例外）；
	// 调用方给了出参就带出去，没给就落在本地局部量（diagnostics 同口径）。
	SceneKeyTrace fallback;
	if (!trace)
		trace = &fallback;

	{
		std::string pathStr{std::string(path)};
		std::ifstream probe{pathStr};
		if (!probe.is_open()) {
			if (logger)
				logger->warn("Scene config not found ({}), using defaults", std::string(path));
			return defaultSceneConfig();
		}
	}

	auto loaded = loadLuaConfigFile(path);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config ({}): {}", path, loaded.error())});
	const LuaTable root = *loaded;

	{
		SceneConfig cfg = defaultSceneConfig();
		collectPresentKeys(root, *trace);

		trace->read.emplace_back("model");
		readStr(root, "model", cfg.modelPath);
		// 场景档选择键（真键、默认空 = 今天的行为；非空时解析末尾合并 configDir/scenes/<name>.lua）。
		trace->read.emplace_back("scene_profile");
		readStr(root, "scene_profile", cfg.sceneProfileName);
		// 刚体物理脚本（顶层 physics.script；空 = 不跑脚本）。实体子表在 entities[] 里，
		// 与本块同名不冲突：一个是 entities[].physics，一个是顶层 physics。
		trace->read.emplace_back("physics.script");
		if (const LuaTable physics = root.getTable("physics"); physics.valid())
			readStr(physics, "script", cfg.physicsScript);
		trace->read.emplace_back("spin");
		// 🔴 显式覆盖判据 = spin 键在场（不是比对值：spin 默认值 true，写不写必须可区分）。
		cfg.spinOverridden = root["spin"].valid();
		readBool(root, "spin", cfg.spin);
		// 帧驱动 spin（诊断激励门，默认 0 = 关 = 逐位今天；判据本体 = frameDrivenSpinAngle）
		trace->read.emplace_back("spin_frame_angle");
		readFloat(root, "spin_frame_angle", cfg.spinFrameAngle);
		trace->read.emplace_back("spin_axis");
		// spin_axis 是**旋转轴**（方向量，落库 float 契约）⟹ 读 double、落库处收窄
		cfg.spinAxis = glm::vec3(readVec3(root, "spin_axis", glm::dvec3(cfg.spinAxis)));
		trace->read.emplace_back("cube");
		readBool(root, "cube", cfg.showCube);
		trace->read.emplace_back("exposure");
		// 🔴 显式覆盖标志（判据 = 键在场；消费者 = scene_sidecar_defaults 的合并优先级）。
		cfg.exposureOverridden = root["exposure"].valid();
		readFloat(root, "exposure", cfg.exposure);  // Phase 8 收尾：tonemap 曝光（可选，1.0 = 直通）
		// Phase 11 批 11.4：SSAO 强度（可选段 ao.strength，0 = 逐位旁路）
		trace->read.emplace_back("ao.strength");
		if (const LuaTable ao = root.getTable("ao"); ao.valid()) {
			cfg.aoStrengthOverridden = ao["strength"].valid();
			readFloat(ao, "strength", cfg.aoStrength);
		}
		// 批 12.6 TAA（可选段 taa）：批 14.6 起本段**只有调参**（feedback / jitterScale /
		// motionCompensation / baseSpace / 各消融门）；原 `enabled` 图形态开关已删，
		// 「TAA 在不在图里」由 runtime.lua 的 aa 三态推导（RuntimeConfig::aaWantsTaa）。
		trace->read.emplace_back("taa.feedback");
		trace->read.emplace_back("taa.jitter_scale");
		trace->read.emplace_back("taa.motion_compensation");
		trace->read.emplace_back("taa.base_space");
		trace->read.emplace_back("taa.reprojection");
		trace->read.emplace_back("taa.diag_reject");
		trace->read.emplace_back("taa.input_kernel");
		trace->read.emplace_back("taa.clip_mode");
		trace->read.emplace_back("taa.clip_soft");
		if (const LuaTable taa = root.getTable("taa"); taa.valid()) {
			readFloat(taa, "feedback", cfg.taaFeedback);
			readFloat(taa, "jitter_scale", cfg.taaJitterScale);
			readBool(taa, "motion_compensation", cfg.taaMotionCompensation);
			// 批 13.2 基空间输出（键名对齐引擎侧 lua 惯例：snake_case）
			readBool(taa, "base_space", cfg.taaBaseSpace);
			// 重投影消融门（默认 true = 逐位今天；关 = 历史按同基位置采样，见字段注释）
			readBool(taa, "reprojection", cfg.taaReprojection);
			// 历史拒收诊断门（默认关；开 = 拒收码编进 taa_out alpha，RGB 逐位不变）
			readBool(taa, "diag_reject", cfg.taaDiagReject);
			// 输入侧重建核选择（批 13.8；默认 0 = 双线性 = 逐位今天；1 = CR 4×4，2 = Lanczos3）
			readFloat(taa, "input_kernel", cfg.taaInputKernel);
			// 历史裁剪消融门（批 13.11；默认 0 = 现行 = 逐位今天）。λ 只在 mode=4 时被读。
			readFloat(taa, "clip_mode", cfg.taaClipMode);
			readFloat(taa, "clip_soft", cfg.taaClipSoft);
		}

		if (auto r = parseEntities(root, cfg, *trace); !r)
			return std::unexpected(r.error());
		if (auto r = parsePipelines(root, cfg, *trace); !r)
			return std::unexpected(r.error());
		parseLights(root, cfg, *trace);
		if (auto r = parseEnvironment(root, cfg, *trace); !r)
			return std::unexpected(r.error());
		parseMaterialStyles(root, cfg, *trace);
		parseStyleMap(root, "deferred_styles", cfg.deferredStyleMap, *trace);
		parseStyleMap(root, "transparent_styles", cfg.transparentStyleMap, *trace);

		// 材质接线收敛刀 2：工厂档从同目录 material_wiring.lua 覆盖四段（值逐字同源，逐位不变）。
		if (auto r = overlayMaterialWiring(path, cfg); !r)
			return std::unexpected(r.error());

		// 场景档（docs/场景档_plan.md §3）：scene_profile 非空时，从 scene.lua 同目录的
		// scenes/<name>.lua 读档并合并。路径拼接与合并体都在 scene_config_profile（避免本文件
		// 贴 500 行上限），失败原样返回（点名完整路径 / 冲突来源，不静默回落默认场景）。
		if (auto r = loadAndApplySceneProfile(cfg, path); !r)
			return std::unexpected(r.error());

		// 未知键 lint（债-11：scene.lua 里拼错的键此前完全静默）
		lintUnknownSceneKeys(*trace);

		return cfg;
	}
}

/** sceneConfigKnownKeys 定义（接口注释见 scene_config.cppm）。 */
std::vector<std::string> sceneConfigKnownKeys() {
	std::vector<std::string> keys;
	keys.reserve(std::size(kSceneKeys));
	for (const auto& k : kSceneKeys)
		keys.emplace_back(k);
	return keys;
}

glm::dmat4 rootTransformOf(const SceneEntityDesc& ent, float unitScale) {
	// 平移在 **double 域**起步（相对坐标批 3 第二刀，docs/相对坐标地基_plan.md §3 批 3）：
	// ent.position 本来就是绝对层 double，旧式 `glm::translate(glm::mat4(1.0f),
	// glm::vec3(ent.position))` 在**生成的那一刻**就把它收窄回 float ⟹ 绝对层拿到的只是
	// float 影子（1e6 处 ULP = 0.0625 m），之后 toRelative 在 double 域减得再干净也救不回来
	// ——要减掉的精度已经没了。判据 = tests/test_root_transform_absolute.cppm「保真度」那条
	//（改前实测：配置 1e6+0.3 读回 0.3125；1e6+0.03125 读回**恰 0**）。
	// rotation/scale **仍在 float 域**合成：欧拉角与均匀缩放是方向/尺度量，量级 ~1e0，
	// 与世界原点无关（与 Transform::local 保持 float 同一裁决），复合时无损提升进 double。
	// 🔴 乘法顺序逐字同构于旧式 `I·T·Rx·Ry·Rz·S`：右乘一个不含平移的矩阵（旋转/缩放）不改变
	//    平移列，所以 `T(p) · (Rx·Ry·Rz·S)` 收窄回 float 后与旧式**逐位相同**——判据 =
	//    同文件「顺序同构」那条（4000 组随机位姿 × 16 分量实测零位差）。换序 = 换行为，本刀不许。
	glm::mat4 rs{1.0f};
	rs = glm::rotate(rs, glm::radians(ent.rotation.x), glm::vec3(1.0f, 0.0f, 0.0f));
	rs = glm::rotate(rs, glm::radians(ent.rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
	rs = glm::rotate(rs, glm::radians(ent.rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));
	// 均匀缩放 = 实例缩放 × 资产单位修正（债-161 批 B）。🔴 走 applyUnitScale 而不是直接乘：
	// unitScale == 1.0f（无 sidecar / 键缺失 = 门关）时它**逐位返回 ent.scale**，
	// 恒等由结构保证，不赌「乘 1.0 恰好不舍入」（纪律 → asset_profile::applyUnitScale 头注释）。
	rs = glm::scale(rs, glm::vec3(applyUnitScale(ent.scale, unitScale)));
	return glm::translate(glm::dmat4(1.0), ent.position) * glm::dmat4(rs);
}

}  // namespace RGL
