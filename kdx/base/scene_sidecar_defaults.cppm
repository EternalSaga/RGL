module;
#include <fmt/format.h>
/**
 * scene_sidecar_defaults —— 把资产 sidecar 的 `scene` 段**合并**进 `SceneConfig`（kdxbase，
 * 零 VkDevice 的纯函数）。
 *
 * ## 为什么单独成模块（依赖方向，不是"找个有空位的文件"）
 * 合并同时需要两边的类型：`SceneConfig`（`scene_config`）与 sidecar 的 `SceneDefaults`
 * （`asset_profile_scene`）。这两个都不是随便放都行：
 *  - 放 `asset_profile` ⟹ 要 import `scene_config`，而 `scene_config:impl → asset_profile`
 *    已经存在（rootTransformOf 吃 applyUnitScale）⟹ **成环**；
 *  放 `scene_config:impl` ⟹ 要 import `asset_profile`（同环的另一半，虽然方向恰好可用，但把
 *    「sidecar 的格式」这件事塞进「全局配置怎么解析」是两个职责）；
 *  放 `main:assets` ⟹ 判据住在只有可执行文件能 import 的分区里，`just test` 一条都打不到
 *    （同一个理由曾把 resolvePipelineSpecName 从 main 抬进 scene_config）。
 * 优先级规则是本项目的**可测逻辑**（任务验收 5 明写要能单测），故住 kdxbase 的独立模块，
 * main 只是它的一个调用点。
 *
 * ## 优先级 = 全局显式键 > sidecar 默认（规则的真相源只有一处）
 * 「谁赢」不看值、不看文件，只看 `SceneConfig` 上那六枚 `*Overridden` 标志（由 scene_config
 * 的解析器在读文件那一刻置位，判据与排除 sh_band_gain 的理由 → 那里的注释）。本函数**只读
 * 标志**：不再自己看文件、也不比对默认值——出厂 exposure 两边都是 1.0，比对值会得出"没写"的
 * 假结论，那就是第二条优先级判据。
 * 粒度 = **覆盖单元级**。light / exposure / ao.strength 各是一块一个单元；**environment 是两个
 * 单元**（2026-11-21 用户拍板的 B 方案）：来源 = `hdr`/`hdr_size`/`dir`/`faces`，强度 =
 * `intensity`。**来源是主单元**：全局写了来源 ⟹ sidecar 的 environment 整块不参与（含强度，
 * 不拼「全局来源 + sidecar 强度」这种第三种天空）；全局只写了强度 ⟹ 来源仍取 sidecar（这一格
 * 就是 B 要的东西）。四格表 → `docs/场景配置下沉_plan.md` §2。
 * 为什么 intensity 要单独出来（不是洁癖，是实测撞出来的）：量具的 env-off 臂只表达"这一态关掉
 * IBL + 天穹"，它写 `environment = { intensity = 0 }` 时不该顺带决定天空用哪张图；拆之前那枚键
 * 连来源一起压掉 ⟹ RTGI 恒开（硬前置）的出厂形态下引擎直接拒启动（历史读数 → 同文档 §7 第 6 条）。
 * 另两个全局专属：`sh_band_gain` 始终取全局值、合并**从不**碰它（诊断旋钮的归属是全局，
 * sidecar 也没有这个键）；`lights` 数组在场即整块算全局（见坑②）。
 *
 * ## 三个坑（都在本文件里堵上，判据 → tests/test_scene_sidecar_defaults.cppm）
 * ① **enabled 误开**：`environment.enabled` 不是 sidecar 能直接写的字段，它是"有没有可加载
 *    的天空来源"的派生量。sidecar 只写了 intensity 而没有任何来源 ⟹ 合并后仍必须 false，
 *    否则 main 会拿空路径去建 cubemap。派生判据与全局解析器**同一条**（非空 hdr/dir/任一面的）。
 * ② **lights[0] 静默用默认**：注册灯实体读的是 `SceneConfig::lights`（main_scene 的 C2b 段），
 *    而 `lights` 在全局没写 `lights` 数组时是解析器由 `light` 段**合成回落**的 `[light]`。
 *    只改 `cfg.light` 不改 `lights[0]` ⟹ sidecar 的太阳**根本没进场景**，而日志与配置都显示
 *    "应用了 sidecar light"（本项目反复登记的"配置写了、没人读"）。同步条件 = 全局既没写
 *    `light` 也没写 `lights`（`lightsOverridden` 为真时那一格是用户显式写的，一块都不许动）。
 * ③ **多模型冲突**：两份 sidecar 都带 `scene` 段 = 场景默认有两份，谁赢没有规则可言
 *    ⟹ **启动错误点名两个文件**，不"取第一个"（静默取序 = 结果由 entities 顺序决定）。
 *
 * ## 时序（本函数的调用点契约，完整论述 → docs/场景配置下沉_plan.md）
 * 必须在 `uploadModelAssets` **之后**（profile 是它的产物）且在 `uploadEnvironment` /
 * `registerSceneEntities` **之前**（那两步才是吃 environment / lights 的人）。
 * `wireSceneEnvContexts` 早在本调用之前就把 exposure / aoStrength 写进了 `SceneEnv` ctx，
 * 所以调用方**还要补写那两枚 ctx**（补写动作在 main:assets 的包装函数里，不在这里——本模块
 * 不认识 registry）。热重载路径同理：重解析出的 SceneConfig 是"裸"的，要再过一遍本函数
 * （main_wiring 的 scene.lua 回调），否则改一次配置文件就把 sidecar 默认打回引擎默认。
 */
export module scene_sidecar_defaults;

import kdxstd;
import vkerror;
import kdxlogger;
import scene_config;        // SceneConfig（合并的目标形态）
import scene_context;       // Light（SceneConfig::lights 的元素类型；非 export import，须自取）
export import asset_profile_scene;  // SceneDefaults 出现在本模块的公开成员（SceneDefaultsSource::scene）
                                    // ⟹ 消费者（main:assets / main:wiring / tests）一句 import 就拿到类型

namespace Knodax {

/**
 * 一份带 `scene` 段的 sidecar（值语义：合并与热重载两处都用，不指回 UploadedModel，
 * 免得那份"借用"的指针在装配块结束后悬空——sidecar 值本来就只有几十字节）。
 */
export struct SceneDefaultsSource {
	std::string file;  ///< sidecar 路径（= sidecarPathFor(模型路径)）；只进日志与冲突消息
	SceneDefaults scene;
};

/**
 * `scene` 段的合并输入，随 registry ctx 活着，**唯一消费者是热重载**。
 *
 * 为什么需要它：`loadSceneConfig` 热重载出来的 `SceneConfig` 是"裸"的（只反映那一份
 * scene.lua），而 sidecar 的默认值来自**资产装载**——热重载链上没有那一步。不重放就会出一个
 * 静默的运行时行为变化：出厂 `configs/scene.lua` 已经没有 `ao.strength`，引擎默认是 0，
 * 于是运行中碰一下那个文件 ⟹ AO 强度从 sidecar 的 0.5 掉回 0（画面变、日志说"已套用"）。
 * 存**值**而不是存 profile 指针：UploadedAssets 在 main 的装配块里，reload 回调活到帧循环末。
 * 🔴 本结构随启动装配 emplace 一次（`main:assets::applySceneDefaultsFromSidecars`）；空 vector
 * = 无 sidecar 的 scene 块（门关），重放 = 一条都不动 = 与热重载改造前逐字同行为。
 */
export struct SceneSidecarDefaults {
	std::vector<SceneDefaultsSource> sources;
};

/**
 * 收集 + 应用（纯函数，可直打接缝：入参一个 vector、出参一个改过的 SceneConfig，不碰 GPU /
 * registry / 文件系统）。
 * 规则：
 *  - `sources` 为空 = **一行都不动**（无 sidecar / 无 scene 段 = 现状逐位不变）；
 *  - `sources.size() > 1` = ConfigLoadFailed，消息点名**两个** sidecar 文件；
 *  - 否则按「全局显式标志」逐**覆盖单元**决定是否应用（来源 / 强度 / light / exposure /
 *    ao.strength），并把 `environment.enabled` 按合并后的来源重新派生、`lights[0]` 按坑② 同步。
 * 🔴 被压掉的单元 = 整块不动（一个单元内部不做字段合并，四格表 → 文件头与 plan §2）。
 * @param cfg     要就地改写的场景配置（解析器产物；调用方负责它已被完整解析）
 * @param sources 收集到的 sidecar scene 块（顺序无关：>1 即报错，不做"取第一个"）
 * @return 冲突 = ConfigLoadFailed；其余 = ok（含"没有可应用的默认值"）
 */
export std::expected<void, Error> applySceneDefaults(
	SceneConfig& cfg, const std::vector<SceneDefaultsSource>& sources);

namespace {

/** 合并后的 environment 到底有没有可加载的天空（判据同 parseEnvironment，两处不许各写一套）。 */
bool hasEnvSource(const EnvironmentConfig& env) {
	return !env.hdr.empty() || !env.dir.empty()
		|| std::ranges::any_of(env.faces, [](const std::string& f) { return !f.empty(); });
}

/**
 * environment 块 = **两个覆盖单元**（B 方案，2026-11-21 用户拍板），但**来源是主单元**：
 *  - **来源** = `hdr` / `hdr_size` / `dir` / `faces` → 看 `environmentOverridden`；
 *  - **强度** = `intensity` → 看 `environmentIntensityOverridden`（只在来源也归 sidecar 时才谈）。
 * 四格（全文 → `docs/场景配置下沉_plan.md` §2）：全局没写来源、没写强度 ⟹ sidecar 来源 + sidecar
 * 强度；**没写来源、写了强度 ⟹ sidecar 来源 + 全局强度**（B 要的就是这一格：量具写
 * `intensity = 0` 关掉 IBL + 天穹，不该顺带换掉天空）；写了来源 ⟹ **sidecar 的 environment
 * 整块不参与**（含强度）——「全局来源 + sidecar 强度」是把两边拼成第三种天空，仍然否。
 * 单元内部不合并：来源一旦归 sidecar，只动它表态过的字段（各字段 optional 的意义就在这里）。
 * `shBandGain` **从不出现在这里**（全局专属旋钮，合并从不碰）。
 * @param cfg 目标配置（就地改写）
 * @param env sidecar 的 environment 块（调用方已确认这枚 sidecar 存在）
 */
void mergeEnvironment(SceneConfig& cfg, const SceneEnvironmentDefaults& env) {
	if (cfg.environmentOverridden)
		return;  // 第四/第三格：全局给了来源 ⟹ 连 sidecar 的强度一起作废（不拼第三种天空）
	if (env.hdr)
		cfg.environment.hdr = *env.hdr;
	if (env.hdrSize)
		cfg.environment.hdrSize = *env.hdrSize;  // 2 的幂已在解析期校验（asset_profile_scene）
	if (env.dir)
		cfg.environment.dir = *env.dir;
	if (env.faces)
		cfg.environment.faces = *env.faces;
	if (!cfg.environmentIntensityOverridden && env.intensity)
		cfg.environment.intensity = *env.intensity;  // 第二格：强度被全局单独拿走了
	// 坑①：enabled 是派生量且**只看最终来源**（intensity 在场而来源为空 ⟹ 仍必须 false，
	// 否则 main 会拿空路径去建 cubemap）。判据同 parseEnvironment，两处不许各写一套。
	// 本行在来源归 sidecar 的分支里恒等可重入：来源非空时重算 = 原值，空时重算 = false。
	cfg.environment.enabled = hasEnvSource(cfg.environment);
}

/**
 * light 块 + `lights[0]` 同步（坑②）。调用方已确认全局既没写 `light` 也没写 `lights`。
 * @param cfg 目标配置
 * @param sun sidecar 的 light 块
 */
void mergeLight(SceneConfig& cfg, const SceneLightDefaults& sun) {
	if (sun.direction)
		cfg.light.direction = *sun.direction;
	if (sun.color)
		cfg.light.color = *sun.color;
	if (sun.intensity)
		cfg.light.intensity = *sun.intensity;
	if (sun.ambient)
		cfg.light.ambient = *sun.ambient;
	// lights 在全局没写 lights/light 时是解析器合成的回落 [light] ⟹ 注册灯读的那一格就是它。
	// 逐字照解析器的回落写法（lights[0] = light 的拷贝，ambient 同为场景共享项）。
	if (!cfg.lights.empty())
		cfg.lights[0] = cfg.light;
}

/** ao 块（本批只有强度；形状参数住 shader 常量，同全局口径）。 */
void mergeAo(SceneConfig& cfg, const SceneAoDefaults& ao) {
	if (ao.strength)
		cfg.aoStrength = *ao.strength;
}

}  // namespace

/** applySceneDefaults 定义（规则与三个坑见文件头与接口注释）。 */
std::expected<void, Error> applySceneDefaults(
	SceneConfig& cfg, const std::vector<SceneDefaultsSource>& sources) {
	if (sources.empty())
		return {};  // 门关：无 sidecar / 无 scene 段 = 现状逐位不变（一条都不动）
	if (sources.size() > 1)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("场景默认冲突：'scene' 段在多个 sidecar 里各有一份 —— {} 与 {}。"
				"天空/主光/曝光/AO 强度是**场景级**的默认值，只能有一份；"
				"请只在一个 sidecar 里写 scene 段（裁决 → docs/场景配置下沉_plan.md）",
				sources[0].file, sources[1].file)});

	const SceneDefaults& s = sources[0].scene;
	if (s.environment)
		mergeEnvironment(cfg, *s.environment);  // 两个覆盖单元、来源为主（四格 → 该函数注释）
	if (s.light && !cfg.lightOverridden && !cfg.lightsOverridden)
		mergeLight(cfg, *s.light);
	if (s.exposure && !cfg.exposureOverridden)
		cfg.exposure = *s.exposure;
	if (s.ao && !cfg.aoStrengthOverridden)
		mergeAo(cfg, *s.ao);

	// 生效证据（谁申请不等于谁执行：合并到底改没改，日志要读得到，不能只靠截图反推。
	// 六枚标志与**最终来源**一起打出来 = 一眼看出"sidecar 有值但被全局压掉"这种最容易误判的形态）
	if (auto* logger = KDXLogger::getInstance())
		logger->info("scene defaults: ← {} 已合并（全局显式标志 envSrc={} envInt={} light={} "
			"lights={} exposure={} ao={}）→ env.enabled={} env.hdr='{}' env.dir='{}' intensity={} "
			"sun_intensity={} exposure={} ao.strength={}",
			sources[0].file, cfg.environmentOverridden, cfg.environmentIntensityOverridden,
			cfg.lightOverridden, cfg.lightsOverridden, cfg.exposureOverridden,
			cfg.aoStrengthOverridden, cfg.environment.enabled, cfg.environment.hdr,
			cfg.environment.dir, cfg.environment.intensity, cfg.light.intensity, cfg.exposure,
			cfg.aoStrength);
	return {};
}

}  // namespace Knodax
