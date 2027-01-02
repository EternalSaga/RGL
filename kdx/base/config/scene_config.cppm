module;
export module scene_config;
import kdxglm;

import kdxstd;
import vkerror;
export import render_mode;  // RenderMode（数值渲染模式通道；SceneConfig 路由表按数值查）
export import scene_render_config;  // PipelineSpec（管线规格）。**重新导出** ⟹ 既有写一句
                                    // import scene_config 的消费者（main:* / tests / :impl）零改动；
                                    // 抽出去的动机 → scene_render_config.cppm 文件头
import kdxlogger;
import coordinate_rebase;  // wetSceneAnchor（债-152 湿面图案的世界锚，坐标层纯函数）
export import scene_config_types;  // 纯值类型层（阶段 2b 五节点环拆环：共享值类型下沉；既有 import scene_config 消费者零改动）
export import env_sh;  // ShBandGain（债-175 验收线量具：environment.sh_band_gain 的落点类型）
                       // 🔴 **export** import：EnvironmentConfig 的公开成员就是这个类型，
                       // 消费者（main:assets 的接线点 / render_list 的每帧作用点）一句 import
                       // scene_config 就该拿到它（先例 = gpu_cull 的 export import cull_tables）
                       // 🔴 用**同一个类型**而不是 std::array<float,3>：默认值 1.0f 只准有一个
                       // 真相源（ShBandGain 的成员初值），配置侧再抄一份 = 迟早漂出第二个"出厂默认"

namespace Knodax {

// Lua vec3 读取（可选字段回落默认值，同 camera.cppm loadCameraConfig 惯例）：{x,y,z} → glm::vec3
// readVec3 + 配置加载定义随 scene_config_impl.cppm 迁出（本接口只留类型与声明）

// 🔴 `PipelineSpec` 搬进了 `scene_render_config`（2026-11-20 物理模块化第 1 段），本模块
// 用 `export import` 重新导出它 ⟹ 既有消费者零改动。动机 = kdxframe 的 shader_registry
// 只要这一枚，不该顺带吃进整份场景配置（含 entities[].physics）→ 新模块文件头。

/**
 * 键表的全部键名（与 `SceneKeyTrace::read` 同拼写）——单测据此做「读过的键集合 ==
 * 键表键集合」的双向覆盖率断言（解析器读了而表不列 = 表撒谎，表列了而解析器不读 =
 * 陈旧键）；表本体在实现单元（不把 fmt 拉进本模块接口）。
 * @return 键名列表（顺序 = 键表顺序）
 */
export std::vector<std::string> sceneConfigKnownKeys();

/**
 * 默认配置：deferred_geometry / transparent / transparent_unlit 三条内建
 * pipeline（SPV 路径与构建产物对应），无模型，开启旋转。
 * 默认 deferredModeMap 为空（OpaquePbr 恒回落 deferred_geometry 本体）；transparentModeMap
 * 只登记 UnlitEmissive → transparent_unlit。原 forward/skybox 规格、风格表与材质名
 * pattern 兜底已删除（渲染模式只走 RenderMode 数值通道）。
 * @return 默认 SceneConfig（值）
 */
export SceneConfig defaultSceneConfig();

/**
 * 两条**基础规格名**（族内缺风格的回落落点）。名字同时是 `ShaderRegistry::findSpecBase`
 * 查表的键与 `kdx_shader()` 的 frag 名——改这里必须同步改那两处（表键是定义处，不是副本）。
 * `transparent` 族是**前向着色**（只写一张色附件），`deferred_geometry` 族写 5-MRT G-buffer。
 */
export inline constexpr std::string_view kDeferredGeometrySpec = "deferred_geometry";
export inline constexpr std::string_view kTransparentSpec = "transparent";

/**
 * **数值渲染模式** → 管线规格名派生（**纯函数**，从 main 搬进本模块的唯一理由：main 的
 * CXX_MODULES FILE_SET 只有可执行文件自己能 import，"blend 永远拿不到 G-buffer 规格"
 * 这条护栏在 main 里写不出测试；本模块在 kdxbase，`just test` 直接打）。
 *
 * 两步，各管一个独立维度：
 *  ① **族**：`alphaModeBlend || transmission > 0`（= `isTransparentMaterial`，透明段材质判据）
 *     决定查 `transparentModeMap` 还是 `deferredModeMap`，缺格回落各自族的基础规格。
 *  ② **数值模式**：在族表里按 `RenderMode` 枚举数值查；不读材质名 / style / surface_model
 *     字符串，不做 pattern 兜底（调度计划把族判据放查表**之前**，护栏本体）。
 *
 * 🔴 **护栏在 ① 的顺序里**：透明段图元（blend 或 transmission）**永不**查 `deferredModeMap`。
 * 透明 pass 只挂 `scene_hdr` 一张色附件，而透明段图元只可能落在透明段 ⟹ 一个 5-MRT 的
 * `deferred_geometry*` 条目画进那张 pass 是"编译得过、VVL 才炸"的形态。把族判据放在
 * 模式查表**之前**（而不是事后校验规格名），这条就不可能被"忘了加一条检查"绕过。
 * 残余（明知不堵）：用户把 `transparent_styles` 显式指向某个 G-buffer 规格 = 自己写的
 * 配置，症状是 VVL 报错（响亮），账挂 git:docs/透明混合管线_plan.md §4。
 *
 * @param scene 场景配置（两张按 RenderMode 数值索引的映射表）
 * @param renderMode CPU 装载/资产边界解析好的唯一数值渲染模式
 * @param alphaModeBlend glTF `alphaMode == "BLEND"`
 * @param transmission 标准透射（`KHR_materials_transmission.transmissionFactor > 0`）。与
 *                     `alphaModeBlend` 同属「透明段材质」判据（`blend || transmission`
 *                     查透明族、**永不**查 deferred 族）——`alphaMode=OPAQUE + transmission>0`
 *                     的玻璃/灯罩也必须拿透明段规格，否则 5-MRT 条目画进单附件 pass 是 VVL 才炸的形态。
 *                     默认 false ⟹ 既有调用语义不变。
 * @return 管线规格名（交 `ShaderRegistry::findSpec` 落 SPV 对）
 */
export std::string resolvePipelineSpecName(const SceneConfig& scene, RenderMode renderMode,
	bool alphaModeBlend, bool transmission = false);

/**
 * 从 Lua 配置（configs/scene.lua）初始化场景（字段可选，缺省回落默认值）。
 * 文件缺失 → 返回默认 SceneConfig + warn；脚本/类型错误 → std::unexpected。
 * 沙箱限制与 camera.cppm / tools/schema_loader 一致：禁用 dofile/loadfile/package/require。
 * @param path 配置文件路径
 * @param trace 可选出参：键轨迹（覆盖率护栏与未知键 lint 的输入；传 nullptr = 不记录）
 * @return 解析好的 SceneConfig；失败返回 ConfigLoadFailed
 */
export [[nodiscard]] std::expected<SceneConfig, Error> loadSceneConfig(
	std::string_view path, SceneKeyTrace* trace = nullptr);

/**
 * 「按名字加载指定场景档」的入口（运行期换场用；`loadSceneConfig` 语义不变）。
 *
 * 与 `loadSceneConfig` 唯一差别 = `profileOverride` 非空时覆盖 scene.lua 自己的
 * `scene_profile` 键（覆盖前打一行 info 点名两个来源），其余解析、冲突检查、未知键 lint、
 * 缺文件回落默认全部沿用同一份实现。空串 = 与 `loadSceneConfig` 逐位同语义。
 * @param path scene.lua 路径
 * @param profileOverride 目标场景档名（scenes/<name>.lua）；空 = 用文件里的选择键
 * @param trace 可选出参：键轨迹（同 loadSceneConfig）
 * @return 解析好的 SceneConfig；失败 = 目标档缺失/解析错/两来源冲突（不静默回落）
 */
export [[nodiscard]] std::expected<SceneConfig, Error> loadSceneConfigProfile(
	std::string_view path, std::string_view profileOverride, SceneKeyTrace* trace = nullptr);

/**
 * 湿面图案的**世界锚**（债-152）= 本场景各 entity 根平移的均值（绝对层）。
 *
 * 算法、三条候选锚的裁决（相机无关 / 出厂恰零 / 离场景够近）、以及「为什么不能把渲染原点
 * 直接加回去」全在 coordinate_rebase::wetSceneAnchor 的头注释，本函数只做一件事：把
 * `SceneConfig::entities` 的 `position` 列出来喂给它。放在本模块（而不是 main）的理由：
 * 「场景在哪」是**场景配置**的事实，而 main_impl 的文件代码行已经贴着 500 上限——为了塞
 * 六行去拆一个无关文件是错的取舍。
 *
 * 生产点 = main 启动流里 emplace 进 `WetAnchor` ctx（装配期一次、运行期只读）；唯一消费者
 * = renderListSystem → fillWetParams（算「原点 − 锚」写进 scene data 湿面区 spatial.zw）。
 */
export inline glm::dvec3 wetSceneAnchorOf(const SceneConfig& scene) {
	std::vector<glm::dvec3> roots;
	roots.reserve(scene.entities.size());
	for (const auto& ent : scene.entities)
		roots.push_back(ent.position);  // 绝对层 double（相对坐标批 2 第一刀起）
	return wetSceneAnchor(roots);
}

/**
 * 自发光灯具点光是否导出（`appendEmissiveFixtureLights` 与 `RtgiGridTuning::emissiveFixtureLights`
 * 的唯一判定口径）：场景档 `emissive_fixture_lights` 开 **且** 实时 GI 在跑（`rtgi.realtime`）。
 *
 * 纯烘焙模式（`rtgi.realtime=false`）下自发光场已前置并入漫反射体场 F_k（`F0 += S_emit`，
 * `volumeIncludesEmissive=true`），灯具照明由体场 1..k 弹射统一承担；此时若再导出灯具点光，
 * 主表面直接光（0 弹射）会与体场里已含的自发光一次弹射双计同一份能量。纯函数（零设备）⟹
 * 单测直接打（`tests/test_rtgi_emissive.cppm`）。
 * @param sceneFixtureLights 场景档 `emissive_fixture_lights`
 * @param rtgiRealtime 运行配置 `rtgi.realtime`
 * @return true = 导出自发光灯具点光（同时决定主表面自发光抑制位 reservedGi0.y）
 */
export inline bool shouldExportEmissiveFixtureLights(bool sceneFixtureLights, bool rtgiRealtime) {
	return sceneFixtureLights && rtgiRealtime;
}

/**
 * 实体 rootTransform 组装（scene.lua entities 的 transform 字段 → 4x4 世界矩阵）：
 * 契约 = `T(position) · Rx · Ry · Rz · S`（旋转应用序 X→Y→Z、rotation 为度、scale 均匀，
 * 三条约束写在 SceneEntityDesc 头上）。实现按域分两段：rotation/scale 先在 **float 域**
 * 从单位阵合成 `Rx·Ry·Rz·S`（`glm::rotate`/`glm::scale` 都是「右乘」，等价于旧式把 translate
 * 一路带在左边），平移在 **double 域**起步后左乘复合——两种写法给出同一个矩阵（结合律），
 * 区别只在「平移列存了多少位」。顺序同构的机器判据见下方函数体注释指向的测试。
 *
 * ## 为什么住 scene_config（而不是留在 main 的 lambda 里）
 * 与 `wetSceneAnchorOf` 同一个理由，且更硬：**「配置字段怎么变成世界矩阵」是配置契约的一部分**
 * （欧拉角单位/应用序/均匀缩放三条约束就写在 SceneEntityDesc 头上），而 main 住在可执行文件里
 * ——留在 main ⟹ 这条契约在 `just test` 里**一条判据都写不出**（AGENTS「可测逻辑必须住进库」）。
 * 判据 = tests/test_root_transform_absolute.cppm（保真度 + 乘法顺序同构 + 生产点落库三组）。
 * 依赖方向不变：本模块在 kdxbase，只认 glm 与自己的配置类型，不认任何执行层模块。
 *
 * ## 资产单位修正（债-161 批 B）
 * `unitScale` = 该 entity 所用**资产**的 unitScale（sidecar `asset.unitScale`，经
 * `applyUnitScale(ent.scale, unitScale)` 与实例缩放相乘）。它存在的全部理由：
 * 「bistro 是厘米单位」是资产固有事实，过去被写成 `entities[].scale = 0.01`
 * （实例变换），本批把它搬回 sidecar，`scale` 恢复"实例缩放"本义。
 * 🔴 **门关（无 sidecar / 键缺失）= 1.0f ⟹ `applyUnitScale` 恒等早退逐位返回 ent.scale**，
 * 不引入任何新舍入（早退为什么必须是早退 → asset_profile::applyUnitScale 头注释）。
 * 出厂迁移（scale 0.01 → scale 缺省 1.0 + unitScale 0.01）的逐位等价判据 =
 * tests/test_root_transform_absolute.cppm「出厂迁移等价」用例 + 三锚截图。
 *
 * @param ent       一条 entity 声明（position 绝对层 double，rotation/scale float）
 * @param unitScale 资产单位修正（> 0；1.0f = 无 sidecar / 未登记 = 逐位不变）
 * @return 根位姿矩阵（**绝对层 double**：批 3 第二刀起平移列不再经 float 影子；
 *         线性部分仍是 float 合成的无损提升，理由见函数体注释与 SceneEntityDesc 契约）
 */
export glm::dmat4 rootTransformOf(const SceneEntityDesc& ent, float unitScale = 1.0f);

}  // namespace Knodax
