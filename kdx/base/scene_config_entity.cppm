module;
#include <glm/glm.hpp>
#include <fmt/format.h>
#include <fmt/ranges.h>  // kEntityTypes 白名单进错误消息（fmt::join，同 features.cppm 惯例）
/**
 * scene_config_entity —— `entities` 段单条目解析（kdxbase 独立模块）。
 *
 * ## 为什么拆出来（而不是继续塞在 :impl）
 *
 * 触发点 = `scene_config_impl.cppm` 实测 536/500 代码行（加 `entities[].physics` 段之后），
 * 而本段是**自洽的一块**：`kEntityTypes` 白名单 + physics 子表严格解析 + 单条目 transform
 * 解析，输入只有「一个 Lua 表 + 条目序号」，输出只有 `SceneEntityDesc`。它与 :impl 剩下的
 * 段调度（环境/灯/材质表 + 未知键 lint）不同轴：本段答「这一条 entity 合不合法」，
 * :impl 答「整份配置怎么拼」。
 *
 * ## 对外面
 *
 * 只有 `parseEntityItem` 导出（scene_config:impl 的 `parseEntities` 消费）；`kEntityTypes` 与
 * `parsePhysicsEntity` 留在本模块的匿名 namespace——键表与子表解析不是对外契约。
 * 键轨迹（`SceneKeyTrace::read`）仍由 :impl 的 `parseEntities` 在段入口无条件记录，
 * 本模块不碰 trace（覆盖率护栏的输入仍只有一处）。
 */
export module scene_config_entity;

import scene_config;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import vkerror;
import physics_types;  // entities[].physics 的枚举值
import lua_config;
import lua_read;

namespace Knodax {

namespace {

/** 顶层表取字符串字段（缺失/非表 = no-op 回落现值；与 :impl 同款本地 helper）。 */
void readStr(const LuaTable& table, const char* key, std::string& into) {
	std::optional<std::string> v = table[key].asString();
	if (v)
		into = *v;
}

/** 顶层表取 float 字段（缺失 = no-op 回落现值；与 :impl 同款本地 helper）。 */
void readFloat(const LuaTable& table, const char* key, float& into) {
	std::optional<float> v = table[key].asFloat();
	if (v)
		into = *v;
}

/**
 * `entities[].type` 的**白名单**（唯一一份：判据与错误消息同源，别抄两处——原形态是五个
 * `ent.type != "..."` 串起来再在消息里手抄一遍 `(want ...)`，加类型要改两处，
 * 漏掉的那一处是静默的「配置里写了、解析器不认、回落默认」）。
 *
 * 各类型的归属：
 *   - `model` = 文件路径驱动的 glTF（唯一要求 `file` 非空的类型）；
 *   - `aa_target` / `proc_box` / `proc_sphere` / `proc_wall` / `proc_ground` = **内存合成**的
 *     `GltfModel`，走 model 那条去重/上传/注册路，差别只在去重键是模块常量而不是路径。
 *
 * `cube` 已随内建几何子系统删除，不在白名单内；`parseEntityItem` 对它给专门的拒绝消息
 *（点名 proc_ground / proc_box / proc_sphere），避免"配置写了、没人画"的假支持。
 *
 * ⚠ 加类型的**同步面**（本文件之外，全部有测试钉住，漏一处即红）：`main:assets` 的上传分支、
 * `main:scene` 的注册分支、`kdx/data/presets/procedural_presets.lua` 的预设数据档（proc_* 才需要）。
 * 后两者都走 `proceduralPresetOf` 那**一张表**（表本体 = 装载后的数据档），所以 proc_* 加类型
 * 实际只动本表 + 数据档两处；而本表里那几个 `proc_*` 字面量的**权威拼写**住在数据档
 * （绊线 = `tests/test_scene_config.cppm` 的白名单用例，它**遍历加载表**按 `ProceduralPreset::type`
 * 拼配置，改任一侧都红，且新增预设无需人手加断言）。
 */
constexpr std::array<std::string_view, 6> kEntityTypes{
	"model", "aa_target", "proc_box", "proc_sphere", "proc_wall", "proc_ground"};

/**
 * `entities[].physics` 段解析（可选；缺段 = 不是刚体）。
 *
 * 三条刻意严格的地方：
 * - **未知子键 = Error**（不是 warn）：这段没有前向兼容活口，`halfExtent` 少打个 s 被静默
 *   忽略 = 碰撞体退回 auto，画面照样有东西、只是物理形状错了；
 * - `motion` / `shape` 的未知值 = Error（同 aa / present_mode 的 fail-fast 纪律，静默回落
 *   会让"选了 static 但写错"变成"地面跟着塔一起掉"）；
 * - `shape = auto` 对 `model` / `aa_target` = Error：这两类的几何不是闭式可推的，
 *   猜一个和渲染几何对不上的碰撞体比直接拒绝更糟。
 *
 * @param item entity 条目表
 * @param type entity 类型（auto 形状的可用性判据）
 * @param i 条目序号（1 起，错误信息用）
 * @return nullopt = 无 physics 段；有值 = 解析后的描述；任何非法输入 = Error
 */
std::optional<Error> checkPhysicsKeys(const LuaTable& physics, int i) {
	constexpr std::array<std::string_view, 7> kPhysicsKeys{
		"motion", "shape", "half_extents", "radius", "mass", "friction", "restitution"};
	for (auto&& kv : physics.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene config: entities[{}].physics has a non-string key", i)};
		if (std::ranges::find(kPhysicsKeys, std::string_view{*key}) == kPhysicsKeys.end())
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene config: entities[{}].physics unknown key '{}'", i, *key)};
	}
	return {};
}

/** 解析 `physics.motion`（缺省 dynamic；未知值 = Error）。 */
std::expected<PhysicsMotion, Error> parsePhysicsMotion(const LuaTable& physics, int i) {
	std::string motion = "dynamic";
	readStr(physics, "motion", motion);
	if (motion == "static")
		return PhysicsMotion::staticBody;
	if (motion == "dynamic")
		return PhysicsMotion::dynamicBody;
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("scene config: entities[{}].physics.motion '{}' (want static|dynamic)",
			i, motion)});
}

/** 解析 `physics.shape`（auto = nullopt；model/aa_target 的 auto = Error）。 */
std::expected<std::optional<PhysicsShapeKind>, Error> parsePhysicsShape(
	const LuaTable& physics, std::string_view type, int i) {
	std::string shape = "auto";
	readStr(physics, "shape", shape);
	if (shape == "box")
		return std::optional<PhysicsShapeKind>{PhysicsShapeKind::box};
	if (shape == "sphere")
		return std::optional<PhysicsShapeKind>{PhysicsShapeKind::sphere};
	if (shape != "auto")
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics.shape '{}' (want auto|box|sphere)",
				i, shape)});
	if (type == "model" || type == "aa_target")
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics.shape must be box|sphere for type '{}' "
				"(auto shape is only defined for proc_*)", i, type)});
	return std::optional<PhysicsShapeKind>{};
}

/** 读物理子表的数值字段（不做校验；校验在 validatePhysicsNumbers）。 */
void readPhysicsNumbers(const LuaTable& physics, PhysicsEntityDesc& desc) {
	// half_extents 是尺度量（方向/大小，量与平移无关）⟹ 落 float 合法；整段零 = 未指定。
	desc.halfExtents = glm::vec3(readVec3(physics, "half_extents", glm::dvec3(desc.halfExtents)));
	readFloat(physics, "radius", desc.radius);
	readFloat(physics, "mass", desc.mass);
	readFloat(physics, "friction", desc.friction);
	readFloat(physics, "restitution", desc.restitution);
}

/** 校验物理数值字段（半轴全正/全零、只给一种几何、质量 > 0、摩擦/弹性 [0,1]）。 */
std::optional<Error> validatePhysicsNumbers(const PhysicsEntityDesc& desc, int i) {
	const bool anyHalf = desc.halfExtents.x != 0.0f || desc.halfExtents.y != 0.0f
		|| desc.halfExtents.z != 0.0f;
	if (anyHalf && (desc.halfExtents.x <= 0.0f || desc.halfExtents.y <= 0.0f
			|| desc.halfExtents.z <= 0.0f))
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics.half_extents must be all > 0 or all 0",
				i)};
	if (desc.radius < 0.0f)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics.radius must be >= 0", i)};
	if (anyHalf && desc.radius > 0.0f)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics specifies both half_extents and radius "
				"(want exactly one)", i)};
	if (desc.mass <= 0.0f)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics.mass must be > 0", i)};
	if (desc.friction < 0.0f || desc.friction > 1.0f)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics.friction must be in [0,1]", i)};
	if (desc.restitution < 0.0f || desc.restitution > 1.0f)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}].physics.restitution must be in [0,1]", i)};
	return {};
}

/** `entities[].physics` 段解析（可选；缺段 = nullopt；非法 = Error）。 */
std::expected<std::optional<PhysicsEntityDesc>, Error> parsePhysicsEntity(
	const LuaTable& item, std::string_view type, int i) {
	const LuaTable physics = item.getTable("physics");
	if (!physics.valid())
		return std::optional<PhysicsEntityDesc>{};
	if (const auto error = checkPhysicsKeys(physics, i); error)
		return std::unexpected(std::move(*error));

	PhysicsEntityDesc desc;
	auto motion = parsePhysicsMotion(physics, i);
	if (!motion)
		return std::unexpected(std::move(motion).error());
	desc.motion = *motion;
	auto shape = parsePhysicsShape(physics, type, i);
	if (!shape)
		return std::unexpected(std::move(shape).error());
	desc.shape = *shape;
	readPhysicsNumbers(physics, desc);
	if (const auto error = validatePhysicsNumbers(desc, i); error)
		return std::unexpected(std::move(*error));
	return std::optional<PhysicsEntityDesc>{std::move(desc)};
}

} // namespace

/**
 * entities 单条目解析（type/file/position/rotation/scale/physics；错误消息逐字保持拆分前文案）。
 * @param item 条目表
 * @param i 条目序号（1 起，错误信息用）
 * @return 解析出的 SceneEntityDesc；未知 type / model 缺 file / scale≤0 / physics 非法 = Error
 */
export std::expected<SceneEntityDesc, Error> parseEntityItem(const LuaTable& item, int i) {
	SceneEntityDesc ent;
	readStr(item, "type", ent.type);
	// 内建 cube 早已删除：显式拒绝并点名替代的预设路径，不让配置里的 type="cube" 变成
	// "解析通过、没人画、也没人报错"的假支持。
	if (ent.type == "cube")
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}] type 'cube': "
			            "内建 cube 已删除；地面/盒子请用 proc_ground / proc_box / proc_sphere",
				i)});
	if (std::ranges::find(kEntityTypes, ent.type) == kEntityTypes.end())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}] unknown type '{}' (want {})", i, ent.type,
				fmt::join(kEntityTypes, "|"))});
	readStr(item, "file", ent.file);
	if (ent.type == "model" && ent.file.empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}] type 'model' missing 'file'", i)});
	// position = 绝对层（dvec3 ↔ dvec3，读侧不经 float）；rotation 是欧拉角（方向量，
	// 落库是 float 契约）⟹ 统一读 double、**在落库处收窄**（lua_read::readVec3 的契约）
	ent.position = readVec3(item, "position", ent.position);
	ent.rotation = glm::vec3(readVec3(item, "rotation", glm::dvec3(ent.rotation)));
	float scale = ent.scale;
	readFloat(item, "scale", scale);
	ent.scale = scale;
	if (ent.scale <= 0.0f)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: entities[{}] scale must be > 0", i)});
	auto physics = parsePhysicsEntity(item, ent.type, i);
	if (!physics)
		return std::unexpected(std::move(physics).error());
	ent.physics = std::move(*physics);
	// D 批刚性激励（缺段 = nullopt = 不挂组件，旧配置逐位不变）。数组形态 {x,y,z}，
	// 走 readVec3 的唯一解析实现（double 精度，绝对层）。
	if (item.getTable("motion").valid())
		ent.motion = readVec3(item, "motion", glm::dvec3{0.0});
	// 实体级可见性组（缺段 = 空 = 不分组；写在场必须是非空字符串，空串会被当"分组了但
	// 永远匹配不到"）。
	if (const LuaValue raw = item["visibility_group"]; raw.valid()) {
		const std::optional<std::string> group = raw.asString();
		if (!group || group->empty())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene config: entities[{}].visibility_group must be a non-empty string", i)});
		ent.visibilityGroup = *group;
	}
	return ent;
}

} // namespace Knodax
