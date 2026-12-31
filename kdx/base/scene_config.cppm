module;
export module scene_config;
import kdxglm;

import kdxstd;
import vkerror;
export import render_mode;  // RenderMode（数值渲染模式通道；SceneConfig 路由表按数值查）
export import scene_render_config;  // PipelineSpec（管线规格）。**重新导出** ⟹ 既有写一句
                                    // import scene_config 的消费者（main:* / tests / :impl）零改动；
                                    // 抽出去的动机 → scene_render_config.cppm 文件头
import scene_param_defaults;  // TAA/AO 节点参数默认值的唯一真相源（目录与成员初值共用；文件头有拆的判据）
import kdxlogger;
import physics_types;  // PhysicsMotion / PhysicsShapeKind（entities[].physics 段的枚举值）
import scene_context;
import coordinate_rebase;  // wetSceneAnchor（债-152 湿面图案的世界锚，坐标层纯函数）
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
 * 环境贴图（Phase 5.5：`scene.lua` 的 environment 段，或模型 sidecar 的 scene.environment 段
 * ——两个**覆盖单元**各自选边：来源 = hdr/hdr_size/dir/faces，强度 = intensity；全局写了来源
 * 就整块用全局来源。都没有来源 = 不启用）。faces 按
 * **Vulkan 层序** 0-5 = (+X,−X,+Y,−Y,+Z,−Z) 排列（素材面顺序定案表 =
 * git:phase5_5_plan.md 素材定案；nightSky 层序 1,3,5,6,2,4 / rainbow 方案 B
 * ft,bk,up,dn,rt,lf），完整路径 = dir + "/" + faces[i]。intensity 进 scene data
 * @48（pbr.slang readEnvParams）；原 skybox 背景天穹开关已随 forward 绘制机制删除
 * （2026-10-18 刀②.2，git:docs/archive/图变体收敛_plan.md §6.2：deferred 的天穹对应物 = intensity
 * 总闸，light.frag sky 分支门控 mipRange>0 && intensity>0）。
 *
 * Phase 8 批次 ②b：`hdr` 非空 = 走 Radiance .hdr 环境路径（image_codec::decodeHdr →
 * CPU 等距柱状→cubemap 重投影 → RGBA16F 上传），**优先于** dir/faces 六面 PNG 路径；
 * .hdr 文件缺失时回落 PNG 路径（素材 gitignore，干净 checkout 仍可运行）。
 * hdrSize = 重投影面边长（2 的幂，默认 2048）。
 *
 * 债-175 量具：`shBandGain` = 环境 radiance SH9 的三带增益（scene.lua
 * `environment.sh_band_gain = { l0, l1, l2 }`），**默认全 1 = 恒等 = 出厂画面逐位不变**。
 * 射程只有漫反射 IBL 那一路（唯一作用点 = renderListSystem 每帧拷 irradianceSH 那一句；
 * 天空盒背景与镜面立方图吃的是 env cubemap 资产，不经过它），语义与"为什么缩辐亮度带
 * 等于缩辐照度带" → env_sh.cppm 的三带增益分节头。
 * 🔴 增益值落进 **SceneEnv ctx** 而不是 Environment 服务，是为了可热重载（改配置下一帧
 * 生效，扫一档 ≈0.3s 而不是重开进程 ≈13s）→ scene_context.cppm `SceneEnv::shBandGain`。
 */
export struct EnvironmentConfig {
	bool enabled = false;
	std::string dir;
	std::array<std::string, 6> faces;
	float intensity = 1.0f;
	std::string hdr;      // Phase 8 ②b：.hdr 环境路径（非空优先于 faces）
	uint32_t hdrSize = 2048;  // 重投影面边长（2 的幂）
	ShBandGain shBandGain;  // 债-175：受控偏差注入旋钮（默认恒等；缺键 = 回落 ShBandGain 的初值）
};

/**
 * 场景档预览的剖视配置（`scenes/<name>.lua` 顶层可选 `cutaway` 块；缺段 = 不启用剖视）。
 * 与 CellMap 基础风格的 `style.cutaway` 同语义，供纯场景档预览复用同一份
 * `SceneVisibilityPolicy` 纯函数；CellMap 文档的 style 在场时覆盖它，style 缺省 cutaway
 * 时沿用这里的基线。字段形状与 CellMapStyle 的三枚 cutaway 字段一致，但类型住 kdxbase
 * （scene_config 不 import kdxgame 的 mesh_cell_map）。
 */
export struct SceneCutawayConfig {
	std::optional<bool> enabled;  ///< 是否启用剖视主相机隐藏（缺省 false）
	std::optional<bool> autoRule; ///< 是否启用自动规则（缺省 true）
	std::optional<std::vector<std::string>> hiddenGroups;  ///< 手动隐藏组（升序唯一）
	/** 是否至少写了任一枚字段（空 cutaway 块不合法）。 */
	[[nodiscard]] bool hasAny() const { return enabled || autoRule || hiddenGroups; }
	/** 逐字段相等（场景档解析/测试）。 */
	bool operator==(const SceneCutawayConfig&) const = default;
};

/**
 * 一条 entity 的刚体物理声明（`entities[].physics`；缺段 = 不是刚体，**旧配置逐位不变**）。
 *
 * ## `shape` 的两级来源
 * - 显式给 `shape = "box"|"sphere"`：用 `half_extents` / `radius`；两者缺省时按实体类型
 *   推断（proc_* 读预设几何）。
 * - 省略 `shape`（= auto）：只对 proc_* 有定义；`model` 这种几何不是闭式的类型
 *   必须显式给 shape，否则启动期点名报错（不猜一个和渲染几何对不上的碰撞体）。
 *
 * ## 为什么质量/摩擦/弹性住这里而不是全局
 * 堆塔能不能站住、球落地弹不弹，是**每类物体**的属性（木箱 vs 铁球），全局一份必然
 * 要按资产再分叉。第一版只有这三个旋钮，够 demo 用；材料表/碰撞组是下一刀。
 */
export struct PhysicsEntityDesc {
	PhysicsMotion motion = PhysicsMotion::dynamicBody;  ///< static = 地面/墙；dynamic = 可推可丢
	std::optional<PhysicsShapeKind> shape;              ///< nullopt = 按实体类型推断
	glm::vec3 halfExtents{0.0f};                        ///< box 显式半轴（0 = 按类型/scale 推断）
	float radius = 0.0f;                                ///< sphere 显式半径（0 = 按类型/scale 推断）
	float mass = 1.0f;                                  ///< 动态质量（kg；> 0）
	float friction = 0.5f;                              ///< 摩擦 [0,1]
	float restitution = 0.0f;                           ///< 弹性 [0,1]
};

/**
 * 场景 entity 声明（Phase 6 批次 5，scene.lua entities 段）："场景里有什么"的
 * 数据驱动列表——每项注册为场景实体（画不画 = entity 有无，ECS 规范 3）。
 * type 的**白名单唯一真相源 = `scene_config_entity.cppm::kEntityTypes`**（本行不抄全名单，抄一次
 * 漂一次），两类形态：
 *   - `"model"`：文件驱动，`file` = glTF 路径（唯一强制要求 file 的类型）；
 *   - `"aa_target"` / `"proc_box"` / `"proc_sphere"` / `"proc_wall"` / `"proc_ground"`：**内存合成**
 *     的 `GltfModel`，走与 model 完全相同的去重/上传/注册路，差别只在去重键是模块常量而不是路径
 *     （合成模型没有路径）。proc_* 各型的几何与外观清单 → `procedural_presets.cppm`。
 * transform（三类通用）：position 世界平移 + rotation 欧拉角（度，
 * 应用序 X→Y→Z）+ scale 均匀缩放（约束同 Phase 5 已知近似②：world 法线 mat3
 * 直乘假定均匀缩放）。缺省 = identity（模型原始位姿）。
 * ⚠ `scale` 是**单个 float**（均匀）——"拉平一块地面"只能靠把单位盒整体放大后取它的顶面，
 * 写不出 `scale = {20, 0.1, 20}`；要非均匀缩放得先给本结构加 vec3，那是另一刀。
 */
export struct SceneEntityDesc {
	std::string type = "model";
	std::string file;
	// position 是**绝对层**（double，相对坐标计划批 2 第一刀）：Lua 里那个数字原样存
	// （Lua 的数字就是 double，读成 float 才是多舍了一遍），一路到
	// rootTransformOf 的 double 平移列都不收窄（批 3 第二刀；旧形态在这里收窄回 float）。
	// rotation/scale **不在**绝对层——欧拉角与均匀缩放是方向/尺度量，平移无关，保持 float。
	glm::dvec3 position{0.0, 0.0, 0.0};
	glm::vec3 rotation{0.0f};
	/** **实例**均匀缩放（债-161 批 B 归位：资产单位修正不住这里，住 sidecar 的 asset.unitScale，
	 *  两者经 applyUnitScale 相乘——见 rootTransformOf 头注释）。 */
	float scale = 1.0f;
	/** 刚体物理声明（缺省 = 静态场景，旧配置逐位不变；语义见 PhysicsEntityDesc）。 */
	std::optional<PhysicsEntityDesc> physics;
	/** D 批刚性激励：逐帧平移（绝对层米，数组 {x,y,z}）；缺段 = 不挂 RigidMotion，旧配置逐位不变。 */
	std::optional<glm::dvec3> motion;
	/** 实体级中性可见性组名（`entities[].visibility_group`；空 = 未分组）。只作用于主相机
	 *  剖视/手动隐藏（SceneVisibilityPolicy::manualHiddenGroups），不改变阴影/GI/TLAS。 */
	std::string visibilityGroup;
};

/**
 * 场景档（`configs/scenes/<name>.lua`）里的 `camera` 机位覆盖（docs/场景档_plan.md §3.1）。
 *
 * 住在本模块而不是 camera_config：camera_config 依赖 camera（含坐标层），而 scene_config
 * 是更底层的配置契约——让 camera_config 反过来 import scene_config 会成环（camera 的编译
 * 前置里已经有 scene_config 的依赖链）。三枚 optional 各自独立：`mode` / `position` /
 * `target` 的有无由场景档解析器逐键判定（`position` 与 `target` 必须成对），消费侧在
 * `main_startup` 里拆成三个 optional 交给 `camera_config::applyCameraPose`。
 */
/**
 * 场景档 `play` 块：每场景自己的试玩控制器脚本与资产 id（可覆盖全局 scene.lua 的 play；
 * 两份来源互斥，不同时写）。
 */
export struct ScenePlayConfig {
	std::optional<std::string> script;   ///< 控制器 Lua 路径（CWD 相对）
	std::optional<uint32_t> heroAsset;   ///< 主角池 asset id
	std::optional<uint32_t> chestAsset;  ///< 宝箱池 asset id（可选）
};

/**
 * 场景档 `camera.follow` 基线（固定高度跟随 rig 的初始姿态参数；控制参数 rotate/sensitivity
 * 仍由 camera.lua 的 follow 段决定，编辑器覆盖走 CellMap doc 的 style.camera）。
 */
export struct SceneCameraFollow {
	bool enabled = true;    ///< 是否启用跟随 rig（默认表在场 = 启用）
	double height = 2.0;    ///< 固定高度偏移（米）
	double distance = 4.0;  ///< 水平距离（米，>= 0）
	double yaw = 0.0;       ///< 初始方位角（弧度）
	double pitch = 0.0;     ///< 额外俯仰偏移（弧度）
	bool rotate = false;    ///< 是否允许 look_x 绕目标旋转（缺省 false）
};

/**
 * 场景档 camera 覆盖（mode fps/trackball + 成对 position/target + 可选 follow rig 基线）。
 * 缺段 = nullopt；未知键/类型/值域不对 = 明确报错。
 */
export struct CameraPoseOverride {
	std::optional<std::string> mode;      ///< "fps" | "trackball"
	std::optional<glm::dvec3> position;   ///< 绝对层世界位置（与 target 成对）
	std::optional<glm::dvec3> target;     ///< 绝对层注视点（与 position 成对）
	/// 跟随相机 rig 基线参数（场景档 camera.follow；nullopt = 不启用跟随 rig）
	std::optional<SceneCameraFollow> follow;
};

/**
 * 场景配置：加载哪些模型 + 用哪些 pipeline + 是否场景旋转。
 * 沿用 Phase 1 确立的 configs/ 目录 *.lua 模式（Lua 沙箱 + 字段可选回落默认值）。
 */
export struct SceneConfig {
	std::string modelPath;                 // 旧单模型字段（entities 缺省时的兼容合成源，空 = 无模型）
	// ── 场景档（configs/scenes/<name>.lua，docs/场景档_plan.md §3）──────────────
	// sceneProfileName 空 = 未选择场景档 = 今天的行为（qa/configs/* 全部保持无此键）。
	// 非空时 loadSceneConfig 在解析末尾读 configDir/scenes/<name>.lua 并合并（唯一合并链）。
	std::string sceneProfileName;
	/**
	 * 场景自己的 CellMap 文档路径（相对配置目录；缺省 `data/cell_map.lua`）。
	 * 场景档可写 `cell_map = "data/cell_map_interior_ground.lua"` 给每层/每场景独立 doc；
	 * 缺省值逐位沿用旧单场景行为。`terrain_source` 仍相对 doc 所在目录解析。
	 */
	std::string cellMapPath = "data/cell_map.lua";
	std::optional<CameraPoseOverride> sceneCamera;  ///< 场景档机位（nullopt = 场景档没写 camera）
	// 🔴 两枚「显式覆盖标志」= 场景档与全局 scene.lua 抢同一把交椅时的唯一判据：
	// entitiesOverridden **只在全局 scene.lua 出现 entities 表时置位**（表在场即算，空数组
	//   也算；`model` 那条缺段合成回落**不算**——合成出来的 entities 不是用户写的）；
	// spinOverridden **只在 spin 键在场时置位**。置位发生在 loader，合并函数只读标志，
	// 不回头看文件、也不比对默认值（第二份判据 = 迟早漂）。
	bool entitiesOverridden = false;
	bool spinOverridden = false;
	std::vector<SceneEntityDesc> entities; // Phase 6 批次 5：entity 列表（非空 = 权威场景构成）
	/**
	 * 刚体物理脚本路径（`scene.lua` 顶层 `physics.script`；空 = 不跑脚本）。
	 *
	 * 脚本由 `physics_script` 模块用 lua_cpp 的 `embed::State` 装载：入口表里的
	 * `on_start` / `on_frame` 各取一个 `LuaFunction` 句柄，启动期调一次 `on_start`，
	 * 每帧调 `on_frame(action_throw, action_push, action_reset, frame, dt)`（固定步长，
	 * 类型化实参）。脚本通过 FFI 调 C++ 批量 kernel，不逐实体跨界。路径与其它运行期资源
	 * 同惯例 = **CWD 相对**（引擎 CWD = build/kdx/），数据档由
	 * `cmake/KdxRuntimeAssets.cmake` 拷到 `build/kdx/data/`。缺文件 = 启动期抛（不静默降级：
	 * 配置点名了脚本却没跑 = 「配置写了、没人读」的假绿形态）。
	 */
	std::string physicsScript;
	/**
	 * P3-play 村庄试玩：`scene.lua` 顶层 `play` 块（三键，`play.script` 为空/缺块 = 不接线）。
	 *
	 * `script` = 试玩**控制器**的 Lua 路径，**CWD 相对**（引擎 CWD = `build/kdx/`，与
	 * `physics.script` 同一条运行期资源惯例；数据档由 `cmake/KdxRuntimeAssets.cmake` 拷进
	 * `build/kdx/data/`）。装载与逐帧调用在 `play_script`（kdxgame），接线在 `main:play`。
	 * 🔴 **玩法逻辑住脚本，不住 C++**（用户裁决 2026-12-06）：本块只送"哪份脚本 + 两枚
	 * 资产身份"，`heroAsset` / `chestAsset` 用来在 CellMap 的资产池里认出实体；速度/出生格/
	 * 射程这些玩法参数在脚本里，配置侧不镜像（镜像了就有两份真相，改一处漏一处）。
	 * 缺 `play` 块 = 三个字段保持默认 ⟹ 试玩层一行都不接（旧场景逐位不变的半边判据）。
	 */
	std::string playScript;
	uint32_t playHeroAsset = 0;   ///< 主角池的 asset id（scene.lua 的首次出现序）
	uint32_t playChestAsset = 0;  ///< 宝箱池的 asset id（同上；doc 里的摆放也用它查）
	/// 全局 scene.lua 是否写了 play 块（场景档 play 与它冲突，两份来源不合并）。
	bool playOverridden = false;
	std::vector<PipelineSpec> pipelines;   // pipeline 规格列表
	// 原 styleMap（Phase 4 批次 3：风格名→forward 管线规格名）已随刀②.2 删除——
	// forward 规格与 styles 配置键同刀消失（git:docs/archive/图变体收敛_plan.md §5）。
	// 渲染模式路由表：**按数值 RenderMode 查表**（唯一渲染模式匹配通道）。
	// 原 `material_styles` 名称 pattern 兜底已删除——材质名/风格标签不再决定渲染；
	// 数据档里的可读 mode 名只在装载边界一次转成数值枚举（未知值拒启动）。
	// deferred 族默认空（OpaquePbr 恒回落 deferred_geometry）；透明族默认仅 UnlitEmissive 一格。
	std::map<RenderMode, std::string> deferredModeMap;  // RenderMode → deferred 规格名（缺省 = deferred_geometry）
	// 透明混合管线刀1（git:docs/透明混合管线_plan.md §1-3）：**同一批数值模式**在透明族里的落点。
	// 为什么是第二张表而不是给规格名加命名约定（"模式 + _transparent 后缀"之类）：约定 =
	// 靠字符串猜的第二个真相源，改名/加模式时没有任何东西会替你核对；表是显式的，缺哪一格
	// 回落哪一格写在 resolvePipelineSpecName 里，一眼看得完。
	// 🔴 blend 图元**只查这张表**（不查 deferredModeMap）——见 resolvePipelineSpecName 的护栏说明。
	std::map<RenderMode, std::string> transparentModeMap;
	bool spin = true;                      // 场景整体时间旋转（便于肉眼判断渲染对错）
	// ── 帧驱动 spin（scene.lua `spin_frame_angle` / `spin_axis`，诊断激励门，默认 = 逐位今天）──
	// spin_frame_angle ≠ 0 = 门开：angle 按帧号定步推进（纯函数，见 SceneSpin 注释），
	// dt 累积停用；spin_axis 覆写旋转轴（默认 (0.5,1,0) = 今天）。imgqa temporal-motion
	// 用它造**跨进程可复现**的相机运动激励（绕 up 轴定角 yaw：刚体运动、prevSpin 重投影
	// 精确对齐；dt 累积随帧时长漂 = 不可复现，tools/imgqa/temporal.cpp 头注释）。
	float spinFrameAngle = 0.0f;           // rad/帧（0 = 门关）
	glm::vec3 spinAxis{0.5f, 1.0f, 0.0f};  // 旋转轴（默认 = SceneSpin.axis 现值）
	Light light;                           // Phase 5 批次 2：定向光（scene.lua light 段，可选回落默认）
	std::vector<Light> lights;             // Phase 7 D3：多灯（scene.lua lights 列表；空则 loadSceneConfig 回落合成 [light]）
	EnvironmentConfig environment;         // Phase 5.5：环境贴图（scene.lua environment 段，可选缺省）
	SceneCutawayConfig cutaway;            // 场景档预览的剖视配置（scene profile cutaway 块；缺省关）
	float exposure = 1.0f;                 // Phase 8 收尾：tonemap 曝光（scene.lua 顶层 exposure，ACES 前线性倍率，1.0 = 直通）
	// Phase 11 批 11.4：AO 施加强度（scene.lua ao 段 ao.strength，进 scene data @60；
	// 0 = 逐位旁路。半径/采样数等形状参数在 rtao.frag.slang 内为常量，不走配置）
	float aoStrength = kSceneAoStrength;
	// 🔴 施加点键 `ao.in_lighting` / 通道键 `ao.mode` 都已删（「砍旧退化链」）：AO 只剩 RTAO
	// 一条通道，乘在 GI 间接漫反射上；留在 scene 侧的只有强度。
	// 当年删 `in_lighting` 的病灶（债-184）：它只乘 IBL 漫反射，而出厂 GI 把那一整项置 0 ⟹
	// AO 对成片零贡献，而配置里两个键都写着"开"。
	// ── 🔴 **显式覆盖标志**（`docs/场景配置下沉_plan.md` 的优先级规则的唯一判据面）──────────
	// 上面几枚（环境 / 主光 / 曝光 / AO 强度）现在有了**第二个来源** = 资产 sidecar 的 `scene`
	// 段。规则 = 「全局写了就用全局，全局没写才用 sidecar」，而"写没写"**不能靠比对值**（比对
	// 值要求先知道默认值，而 sidecar 与引擎默认在出厂态恰好相等：exposure 两边都是 1.0 ⟹ 一比
	// 就"看不出有没有写"），只能由解析器在**读文件的那一刻**记下"这个键在场"。
	// 于是这些 bool 是「谁赢」这条规则的唯一真相源：合并函数只读它们，不再自己看文件、
	// 也不比对默认值（第二份判据 = 迟早漂）。粒度 = **覆盖单元级**，environment 是两个单元
	// （来源 / 强度），其余一块一个单元。
	// 🔴 `environmentOverridden` 的置位判据**刻意排除 `sh_band_gain`**（债-175 诊断旋钮）：
	// 出厂 configs/scene.lua 现在只剩这一枚 environment 键，若"表在场"就算覆盖，sidecar 的天空
	// 会被整块抑制 = 出厂画面变黑天。排除的正是这个形态（判据 = tests「只有 sh_band_gain」那条）。
	// 🔴 **`intensity` 不在来源标志里**（2026-11-21 用户拍板的 B 方案）：environment 是**两个**
	// 覆盖单元 —— 「天空来源」(hdr / hdr_size / dir / faces) 与「强度」(intensity)。
	// 为什么必须拆：量具的 env-off 臂只表达"这一态把 IBL + 天穹关掉"，它写 `intensity = 0`
	// 时**不该**顺带决定天空用哪张图；拆之前那枚键会连来源一起压掉（来源变成"只有强度没有图"
	// 的显式块）⟹ 出厂 rtgi 下直接拒启动（读数 → docs/场景配置下沉_plan.md §7 第 6 条的历史段）。
	// **来源是主单元**：全局写了来源 ⟹ sidecar 的 environment 整块不参与（含强度）；
	// 全局只写了强度 ⟹ 来源仍取 sidecar（这一格就是拆的原因）。不做"全局来源 + sidecar 强度"
	// 这种跨来源混合（四格表 → §2）。
	bool environmentOverridden = false;  ///< 全局写了 environment 的**来源**字段（hdr/hdr_size/dir/faces）
	bool environmentIntensityOverridden = false;  ///< 全局**只**写了 environment.intensity（与来源无关）
	bool lightOverridden = false;        ///< 全局写了 light 段的任一枚字段
	bool lightsOverridden = false;       ///< 全局写了 lights 数组段（表在场即算：数组无"空字段"可言）
	/// 场景档 `emissive_fixture_lights = true`：启动期把本场景模型材质 emissive 非零的图元
	/// 自动导出为点光（位置/颜色/半径/通量来自真实发光几何，不手写合成灯位），参与前向/DI
	/// 直接光与点光阴影；默认 false = 旧场景逐位不变。
	bool emissiveFixtureLights = false;
	/// 场景档 `emissive_fixture_range`：自发光灯具导出点光的线性衰减范围（米）。
	/// `emissive_fixture_lights = true` 时**必填**（正有限数）；缺省直接拒启动，
	/// 不给隐式 18m 兜底。`emissive_fixture_lights = false` 时允许省略（nullopt）。
	/// 只作用于 `appendEmissiveFixtureLights` 导出的灯具点光，不改变自发光场 `rtgi.emissive_range`。
	std::optional<float> emissiveFixtureRange;
	/// 场景档 `rtgi_emissive_scale`（可选）：覆盖 runtime.lua 的 `rtgi.emissive_scale`（本场景
	/// 自发光场与导出灯具点光的共同辐射亮度倍率）；nullopt = 沿用 runtime.lua。
	std::optional<float> rtgiEmissiveScale;
	bool exposureOverridden = false;     ///< 全局写了顶层 exposure
	bool aoStrengthOverridden = false;   ///< 全局写了 ao.strength
	// ── 批 12.6 TAA（时域抗锯齿，scene.lua `taa` 段）──
	// 批 14.6：**本结构不再持有 TAA 开关**——「TAA 在不在图里」= **图形态**问题，归
	// runtime.lua 的 `aa` 三态（`RuntimeConfig::aaWantsTaa()`，原 `taa.enabled` 键已删）。
	// 留在 scene 侧的只有**调参**（下面各项是每帧运行参数）。开关搬走的理由不是洁癖：
	// 它与 `fsr_temporal` 分家两个布尔时，失效形态 = 两个都开、引擎静默关掉一个而配置
	// 里还写着 true；收进一个槽位后该写法不存在。
	// 本帧权重（taa.frag: lerp(clipped, cur, x)）⟹ **调小 = 更信历史**，等效累积窗 ≈1/α。
	// 0.01 是 2026-10-05 扫档拍板的交付档（原 static boost 的静止地板，boost 已删 ⟹ 它
	// 就是唯一档位）：aa_target 交付态 base_space=true 下 meanSwing / 梯度比 =
	// 门关 0.00446/0.968 · 0.05→0.00226/0.953 · 0.02→0.00110/0.941 · **0.01→0.00062/0.932**，
	// 三档梯度比全在 [0.85,1.02] 带内 ⟹ 带内取残差最低者（判据 = imgqa temporal-residual）。
	float taaFeedback = kSceneTaaFeedback;          ///< 本帧权重（0.01 ⇒ 等效累积窗 ≈100 帧）
	float taaJitterScale = kSceneTaaJitterScale;    ///< 抖动幅度倍率（1 = ±0.5 像素）
	// dev-only **GT 参考采样**（`taa.jitter_only_period`，默认 0 = 关 = 逐位今天）：
	// >0 且 TAA/FSR 都不提供抖动时，投影仍按 Halton(2,3) 注入 ±0.5px 亚像素抖动，
	// 序列周期 = 本值（覆盖 N 帧不重复子像素样本）。消费方 = `tools/gt_static_ref.py`
	// （aa=off + 连续 N 帧样本 → 线性 HDR 浮点均值）；不申报给任何时域滤波器。
	uint32_t taaJitterOnlyPeriod = 0;
	bool taaMotionCompensation = true;  ///< prevSpin 刚体补偿（关 = 纯相机重投影）
	// 批 13.5 **基空间累积**（`taa.base_space`，**语义于批 13.5 改义**，旧名沿用）：
	// 旧义（批 13.2）：在 tonemap 加 `+c_t` 采样偏移，把 TAA **输出**从抖动空间搬回基网格。
	//   那只修了显示那一半——历史仍住抖动空间 ⟹ 累积内部每帧按 `δ_t = c_t − c_{t−1}`
	//   （闭式均值 0.667px）亚像素重采样 ⟹ 「固定频率 + 固定位置」的 16 帧周期 shimmer
	//   原样留在交付画面（实测相邻帧 9.22% 像素 >2LSB），且老贡献被反复重采样 = 还糊 1.5 倍。
	// 新义（批 13.5）：在 **taa pass 的输入侧**按 c_t 做 un-jitter，并给历史采样修正
	//   c_{t−1} ⟹ **混合与累积都发生在基空间** ⟹ 静止机位下历史采样偏移恒 0（点采样）。
	//   tonemap 侧的偏移随之删除（留着 = 双重 un-jitter，比改前更糟）。
	// 门判定只有一处 = `render_list_impl.cppm::fillTaaData`（shader 侧无门逻辑）：
	//   门关 ⇒ 两个载荷恒 0 ⇒ 逐位回到**改前的 `base_space = false` 形态**（输出在抖动空间
	//   + 历史每帧重采样）⟹ 门开/门关之差 = 本次架构改造的净效果，**同一构建可 A/B**。
	// 默认 **true**。改前的拍板依据（游动 0.643→0.060px 等）见 git:docs/archive/phase13_plan.md §1.10；
	// 本批改义后的实测 → git:docs/archive/taa_history_space_plan.md §5（待回填）。全案 → 同文件。
	bool taaBaseSpace = kSceneTaaBaseSpace;
	// ── 重投影消融门（scene.lua `taa.reprojection`，默认 true = 逐位今天）──
	// false = **完全不重投影**：历史按「同基位置」采样（载荷 prevViewProj := 本帧抖动后
	// viewProj、prevContentShift := 0、motion := 单位阵 ⟹ prevUvBase ≡ baseUv）。
	// 与 `motion_compensation` 的分工：那条只关 **prevSpin 场景旋转补偿**（相机不动、
	// spin 关时它是恒等阵 = 关与不关逐位相同）；本条关的是 **prevViewProj 相机重投影**
	// 本身——相机运动激励下唯一有意义的重投影消融（消费方 = imgqa temporal-motion 的 M3）。
	// 静止机位下 prevViewProj ≡ 本帧矩阵 ⟹ 本门关与不关逐位相同（对照组免费成立）。
	bool taaReprojection = kSceneTaaReprojection;
	// ── 历史拒收诊断门（scene.lua `taa.diag_reject`，默认**关**）──
	// 开 = taa.frag 把逐像素「历史怎么了」编进 **taa_out 的 alpha 通道**（0=原样收下 /
	// 0.25=被邻域盒裁剪 / 0.5=塌回邻域盒 centroid=拒收 / 0.75=重投影出画拒收 /
	// 1=本帧无历史），经 `POST /shot {"attachment":"taa_out"}` 回读取数。
	// RGB 一个 bit 不动（tonemap 只读 rgb、历史采样只读 rgb）⟹ 交付图逐位不变；
	// 门关 = alpha 恒 1.0 = 今天。要回答的问题：「α 调多小都不用的像素，是不是历史被
	// 邻域盒拒收了」（git:docs/archive/phase13_plan.md §1.7 的 98.3% 恒拒有前科，根因 CR 核奇偶性）。
	bool taaDiagReject = false;
	// ── 输入侧 un-jitter 的**重建核选择**（scene.lua `taa.input_kernel`，批 13.8，默认 0）──
	// 0 = 双线性（4 抽头，权重恒 ∈[0,1]，**= 改前行为，逐位不变**）/ 1 = Catmull-Rom 4×4
	// （与历史侧同一份权重实现）/ 2 = Lanczos3 6×6（Filament 输入侧那个）。
	// 为什么要有：批 13.2 定案双线性用的两条判据（梯度能量 / `aa-coverage`）全是**静止口径**，
	// 运动下从未重测；本门让「换核」在同一构建里可 A/B（判据 = `imgqa temporal-flicker` 的
	// 闭式刻度 ζ + `aa-coverage`，消费方 = imgqa `--kernel`）。核语义与实测判决 →
	// `taa.frag.slang` 的 `sampleInputColor` 与 main 内 un-jitter 段。
	float taaInputKernel = 0.0f;
	// ── **历史裁剪消融门**（scene.lua `taa.clip_mode` / `taa.clip_soft`，批 13.11）──
	// 默认 clip_mode = 0 = **现行行为，逐位不变**；4 = 软裁剪（弹簧不是墙），λ = clip_soft。
	// 档位语义、为什么这条门存在、以及 λ 的选值安全线（λ < α 时盒不再是鬼影刹车）
	// → `scene_data.cppm` TaaParamsBlock::clipControl 与 `git:调试历史` 2026-10-06。
	float taaClipMode = 0.0f;
	float taaClipSoft = 1.0f;
};

/**
 * 解析器键轨迹（`DiagnosticsKeyTrace` 同形，债-11：git:docs/archive/gate_lint_plan.md §3-B 的
 * 未知键 lint + 覆盖率护栏回灌 scene.lua）。键名书写与 Lua 路径一致，子表字段用
 * `表名.字段`（如 `ao.strength`）。本 loader 没有门回显行 ⟹ 判据表叫 KnownKeys 而非
 * EchoKeys：与 kGateEcho 同角色（未知键 lint 的判据表 + 覆盖率断言的输入），只是无回显输出。
 */
export struct SceneKeyTrace {
	std::vector<std::string> read;     ///< 解析器读过的键（解析器总是全量问一遍 = 与文件内容无关）
	std::vector<std::string> present;  ///< 文件里实际出现的键名：顶层 + 固定字段块下钻一层的 `块.子键`（债-129 第三刀；开放 map 只记表名）
};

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
