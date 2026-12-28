module;
#include <glm/glm.hpp>  // SceneLightDefaults 成员 glm::vec3 需名可见（同 scene_config.cppm 先例）
#include <fmt/format.h>
/**
 * asset_profile_scene —— 资产 sidecar（`models/<name>.kdx.lua`）的 **`scene` 段**：类型 +
 * 严格解析（kdxbase 独立模块，零 VkDevice）。
 *
 * ## 这一段是什么、为什么单独成模块（拆的判据 = 职责边界，不是"哪个文件有空位"）
 * sidecar 原本只有三段（`asset` / `materials` / `pack`），它们回答的是同一个问题：**这份资产
 * 自己是什么**——单位修正、材质→风格登记、打包门槛；产物的去向是 `GltfModel` 的图元字段与
 * `rootTransform` 的缩放因子，**装载期当场就消费掉**（`main_assets::loadAndMergeProfile`）。
 * `scene` 段答的是另一个问题：**这份资产在场时，场景默认该长什么样**（天空 / 主光 / 曝光 /
 * AO 强度）。它的输入是 Lua 表，输出是一份**场景默认值**，而消费点在装配期的**合并**那一步
 * （`scene_sidecar_defaults`），与 loader 产物无关、也不写进任何图元。
 * 两条缝的输入输出类型与生效阶段都不同 ⟹ 各一个文件。顺带的第二个理由 =
 * `asset_profile.cppm` 实测 380/500 代码行（`python3 tools/checks/main.py --only style
 * --file-threshold 1`），把这一段的解析（约 110 行）并进去就是在制造下一个撞墙的文件。
 *
 * ## 依赖方向（为什么本模块谁都不 import 引擎侧）
 * 只 import `kdxstd` / `vkerror` / `lua_config` / `lua_read`：本模块**不认识** `AssetProfile`
 * （解析入参是 Lua 表、出参是自己的 `SceneDefaults`）⟹ 方向永远是 `asset_profile →`
 * 本模块，不会因为"顺手复用 AssetProfile"把两条边连成环。合并侧要同时吃 `SceneConfig` 与本
 * 模块的类型，那是另一个模块（`scene_sidecar_defaults`）的工作——本模块**不许** import
 * `scene_config`：`scene_config:impl → asset_profile →` 本模块已经是一条边，再连回去就是环。
 *
 * ## 校验口径（与 configs/scene.lua 的全局解析逐条对齐，不另立更严的规矩）
 * - 类型错 = 启动错误点名键（全路径 `scene.environment.hdr` 这种拼写）；
 * - `scene.environment.hdr_size` 必须是 2 的幂（同全局 `parseEnvironment`）；
 * - `scene.environment.faces` 若在场 = 恰好 6 个非空串（全局口径是"逐位覆盖前 6 个、少的留
 *   默认"，那是**合并语义**下的宽容；sidecar 是显式登记，登记错格式要炸在登记处）；
 * - **值域不额外钳制**：intensity / ambient / exposure 全局都没有范围校验，这里也不加——
 *   同一枚量两套规矩 = 第二个真相源，而且 sidecar 会比全局更严，用户会先撞上没写在文档里的
 *   那条。
 *
 * ## 键缺失语义
 * 每个字段都是 `std::optional` ⟹「没写」与「写了 0」可区分。合并侧靠这个区分决定要不要动
 * `SceneConfig` 的对应字段（覆盖单元级：来源整块压制、强度独立一枚，判据见 `scene_sidecar_defaults`）。
 */
export module asset_profile_scene;

import kdxstd;
import vkerror;
import lua_config;

namespace Knodax {

/**
 * sidecar `scene.environment` 段（全字段可选 = 「这份资产不表态」）。
 * 字段与 `EnvironmentConfig` 一一对应，但**刻意不共用那个类型**：`EnvironmentConfig` 住在
 * `scene_config`（import 方向见文件头），而 `enabled` / `shBandGain` 这两枚根本不该由
 * sidecar 决定——enabled 是从 hdr/dir/faces 派生的，sh_band_gain 是全局诊断旋钮。
 */
export struct SceneEnvironmentDefaults {
	std::optional<std::string> hdr;         ///< .hdr 环境路径（CWD 相对，同全局口径）
	std::optional<uint32_t> hdrSize;        ///< 重投影面边长（解析期已校验 2 的幂）
	std::optional<std::string> dir;         ///< 六面 PNG 的目录前缀
	std::optional<std::array<std::string, 6>> faces;  ///< Vulkan 层序 0-5（+X,−X,+Y,−Y,+Z,−Z）
	std::optional<float> intensity;         ///< 天穹总闸（0 = 连天穹一起关）
};

/**
 * sidecar `scene.light` 段（定向主光，全字段可选）。
 * 与 `Light`（scene_context）的区别 = 本结构只有「可配的那四枚」：`index`/`position`/`range`/
 * `type` 是灯实体与点光的事，属下一批（点光数组 `lights` 仍留全局 scene.lua）。
 */
export struct SceneLightDefaults {
	std::optional<glm::vec3> direction;  ///< 照射方向（消费时归一化）
	std::optional<glm::vec3> color;
	std::optional<float> intensity;
	std::optional<glm::vec3> ambient;
};

/** sidecar `scene.ao` 段（本批只有强度；形状参数住 rtao.frag.slang 常量，同全局口径）。 */
export struct SceneAoDefaults {
	std::optional<float> strength;  ///< 0 = 逐位旁路（AO 只剩 RTAO，乘 GI 间接漫反射）
};

/**
 * 一份 sidecar 的 `scene` 段（内存形态）。**整块在场**才有意义：`AssetProfile::scene` 是
 * `std::optional<SceneDefaults>`，nullopt = 该 sidecar 没有 `scene` 段 = 完全不参与合并。
 */
export struct SceneDefaults {
	std::optional<SceneEnvironmentDefaults> environment;
	std::optional<SceneLightDefaults> light;
	std::optional<float> exposure;  ///< tonemap 曝光（`scene.exposure`，ACES 前线性倍率）
	std::optional<SceneAoDefaults> ao;
};

/**
 * 解析 sidecar 的 `scene` 子表（调用方 = `asset_profile.cppm::parseSceneSection`：它负责键轨迹
 * 记录与「段在场与否」的判断，本函数只管「表里的东西合不合法」）。
 * 段入口判据 = 调用方已经确认真的是 table；本函数内每个字段错都是**启动错误**（不 warn 后继续：
 * sidecar 是显式登记，登记错了必须炸在登记处——同 `asset_profile` 的对账口径）。
 * @param scene  `scene` 子表（必须是有效表）
 * @param file   来源文件名（只进错误消息，便于归因到具体 sidecar）
 * @return 解析出的默认值（各子段按在场与否置 optional）；形态/类型/值域违例 = ConfigLoadFailed
 */
export [[nodiscard]] std::expected<SceneDefaults, Error> parseSceneDefaults(
	const LuaTable& scene, std::string_view file);

namespace {

/** 分节：environment 的一枚**字符串**字段（在场才校验；缝 = 字段类型，同全局 readStr 的形状，
 *  但这里缺省是 nullopt「不表态」而不是「保留现值」——合并侧要区分这两件事）。 */
std::expected<std::optional<std::string>, Error> readEnvString(const LuaTable& env,
	const char* key, std::string_view file) {
	const LuaValue v = env[key];
	if (!v.valid())
		return {std::nullopt};
	if (v.get_type() != LuaType::String)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.environment.{}' 应为 string", file, key)});
	return v.asString();
}

/** 分节：environment 的一枚**数字**字段（落库处收窄成 float，同全局 scene 解析的精度契约）。 */
std::expected<std::optional<float>, Error> readEnvFloat(const LuaTable& env, const char* key,
	std::string_view file) {
	const LuaValue v = env[key];
	if (!v.valid())
		return {std::nullopt};
	const std::optional<double> d = v.asDouble();
	if (!d)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.environment.{}' 应为 number", file, key)});
	return {static_cast<float>(*d)};
}

/**
 * 分节：`scene.environment.faces`（在场 = 恰好 6 个非空串）。
 * 🔴 比全局**严**是本段的刻意之处（不是漂移）：全局口径是「逐位覆盖前 6 个、缺的留默认」，
 * 那是合并语义下的宽容；sidecar 是显式登记，登记错格式要炸在登记处（同 primCount 对账）。
 * 这一条差异写进 docs/场景配置下沉_plan.md，别读成"两边规矩不一致"。
 */
std::expected<std::optional<std::array<std::string, 6>>, Error> readEnvFaces(const LuaTable& env,
	std::string_view file) {
	const LuaValue raw = env["faces"];
	if (!raw.valid())
		return {std::nullopt};
	if (raw.get_type() != LuaType::Table)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.environment.faces' 应为六项字符串表", file)});
	const LuaTable faces = asTable(raw);
	if (faces.size() != 6)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): scene.environment.faces 须恰好 6 项"
				"（Vulkan 层序 +X,−X,+Y,−Y,+Z,−Z），实得 {}",
				file, faces.size())});
	std::array<std::string, 6> names;
	for (int i = 0; i < 6; ++i) {
		const LuaValue face = faces[i];
		if (face.get_type() != LuaType::String)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("asset profile ({}): scene.environment.faces[{}] 应为 string",
					file, i + 1)});
		names[i] = face.asString().value_or(std::string{});
		if (names[i].empty())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("asset profile ({}): scene.environment.faces[{}] 不得为空串",
					file, i + 1)});
	}
	return names;
}

/** 分节：`scene.environment.hdr_size`（在场 = 2 的幂，判据同全局 parseEnvironment 的那一条）。 */
std::expected<std::optional<uint32_t>, Error> readEnvHdrSize(const LuaTable& env,
	std::string_view file) {
	const LuaValue v = env["hdr_size"];
	if (!v.valid())
		return {std::nullopt};
	const std::optional<double> d = v.asDouble();
	if (!d)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.environment.hdr_size' 应为 number", file)});
	const double raw = *d;
	const bool integral
		= raw >= 0.0 && raw <= 4294967295.0 && raw == static_cast<double>(static_cast<uint64_t>(raw));
	const uint32_t size = integral ? static_cast<uint32_t>(raw) : 0u;
	if (!integral || size == 0 || (size & (size - 1)) != 0)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): scene.environment.hdr_size {:g} 须为 2 的幂",
				file, raw)});
	return {size};
}

/**
 * 分节：scene.environment 子表。四个字段读取器各自管类型与值域，本函数只调度
 * （认知复杂度红线 = 首版把四段写在一起，实测 29 > 15；缝 = 字段类型）。
 */
std::expected<SceneEnvironmentDefaults, Error> parseSceneEnvironment(const LuaTable& env,
	std::string_view file) {
	SceneEnvironmentDefaults out;
	auto hdr = readEnvString(env, "hdr", file);
	if (!hdr)
		return std::unexpected(hdr.error());
	out.hdr = *hdr;
	auto dir = readEnvString(env, "dir", file);
	if (!dir)
		return std::unexpected(dir.error());
	out.dir = *dir;
	auto intensity = readEnvFloat(env, "intensity", file);
	if (!intensity)
		return std::unexpected(intensity.error());
	out.intensity = *intensity;
	auto faces = readEnvFaces(env, file);
	if (!faces)
		return std::unexpected(faces.error());
	out.faces = *faces;
	auto hdrSize = readEnvHdrSize(env, file);
	if (!hdrSize)
		return std::unexpected(hdrSize.error());
	out.hdrSize = *hdrSize;
	return out;
}

/** 分节：scene.light 子表（三元表读法与 lua_read::readVec3 同形状，但这里**必须**自己写：
 *  readVec3 把「缺键」与「写坏了」都折成 fallback，而 sidecar 要把后者报成启动错误。
 *  两份的差别 = 一个静默回落、一个出声，不是同一判据的副本）。 */
/** 分节：scene.light 的一枚三元表字段（在场 ⟹ 必须三个数字，落库处收窄成 float）。
 *  写在自己的函数里而不是共用 lambda = 认知复杂度预算（parseSceneLight 首版把三枚向量与
 *  一枚标量写在一起，早退分支叠到阈值上）。 */
std::expected<std::optional<glm::vec3>, Error> readLightVec3(const LuaTable& light,
	const char* key, std::string_view file) {
	const LuaValue v = light[key];
	if (!v.valid())
		return {std::nullopt};
	if (v.get_type() != LuaType::Table)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.light.{}' 应为三元 {{x,y,z}} 表", file, key)});
	const LuaTable t = asTable(v);
	const std::optional<double> x = t[0].asDouble();
	const std::optional<double> y = t[1].asDouble();
	const std::optional<double> z = t[2].asDouble();
	if (!x || !y || !z)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.light.{}' 的三个分量须都是 number",
				file, key)});
	return {glm::vec3{static_cast<float>(*x), static_cast<float>(*y), static_cast<float>(*z)}};
}

/** 分节：scene.light 的一枚标量字段。 */
std::expected<std::optional<float>, Error> readLightFloat(const LuaTable& light, const char* key,
	std::string_view file) {
	const LuaValue v = light[key];
	if (!v.valid())
		return {std::nullopt};
	const std::optional<double> d = v.asDouble();
	if (!d)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.light.{}' 应为 number", file, key)});
	return {static_cast<float>(*d)};
}

/**
 * 分节：scene.light 子表。四枚字段各由一个读取器管类型与在场判断，本函数只调度
 * （缝 = 字段类型；首版把三枚向量与一枚标量写在一起，早退分支叠上认知复杂度阈值）。
 * @param light `scene.light` 子表（调用方已确认是表）
 * @param file  来源文件名（只进错误消息）
 */
std::expected<SceneLightDefaults, Error> parseSceneLight(const LuaTable& light,
	std::string_view file) {
	SceneLightDefaults out;
	auto dir = readLightVec3(light, "direction", file);
	if (!dir)
		return std::unexpected(dir.error());
	out.direction = *dir;
	auto col = readLightVec3(light, "color", file);
	if (!col)
		return std::unexpected(col.error());
	out.color = *col;
	auto amb = readLightVec3(light, "ambient", file);
	if (!amb)
		return std::unexpected(amb.error());
	out.ambient = *amb;
	auto intensity = readLightFloat(light, "intensity", file);
	if (!intensity)
		return std::unexpected(intensity.error());
	out.intensity = *intensity;
	return out;
}

/** 分节：scene.ao 子表。 */
std::expected<SceneAoDefaults, Error> parseSceneAo(const LuaTable& ao, std::string_view file) {
	SceneAoDefaults out;
	if (const LuaValue st = ao["strength"]; st.valid()) {
		const std::optional<double> v = st.asDouble();
		if (!v)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("asset profile ({}): 键 'scene.ao.strength' 应为 number", file)});
		out.strength = static_cast<float>(*v);
	}
	return out;
}

/** 顶层标量 scene.exposure（放在主函数里会顶认知复杂度：四段各一条错误边）。 */
std::expected<std::optional<float>, Error> parseSceneExposure(const LuaTable& scene,
	std::string_view file) {
	const LuaValue v = scene["exposure"];
	if (!v.valid())
		return {std::nullopt};
	const std::optional<double> d = v.asDouble();
	if (!d)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): 键 'scene.exposure' 应为 number", file)});
	return {static_cast<float>(*d)};
}

}  // namespace

/** parseSceneDefaults 定义（口径见接口注释；四段各自的分节函数在上方匿名 namespace）。 */
std::expected<SceneDefaults, Error> parseSceneDefaults(const LuaTable& scene,
	std::string_view file) {
	SceneDefaults out;
	if (const LuaTable env = scene.getTable("environment"); env.valid()) {
		auto r = parseSceneEnvironment(env, file);
		if (!r)
			return std::unexpected(r.error());
		out.environment = *r;
	}
	if (const LuaTable light = scene.getTable("light"); light.valid()) {
		auto r = parseSceneLight(light, file);
		if (!r)
			return std::unexpected(r.error());
		out.light = *r;
	}
	if (const LuaTable ao = scene.getTable("ao"); ao.valid()) {
		auto r = parseSceneAo(ao, file);
		if (!r)
			return std::unexpected(r.error());
		out.ao = *r;
	}
	auto exp = parseSceneExposure(scene, file);
	if (!exp)
		return std::unexpected(exp.error());
	out.exposure = *exp;
	return out;
}

}  // namespace Knodax
