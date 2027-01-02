export module shadow_config;

import kdxstd;
import vkerror;
// 点光 EVSSM 图集灯预算硬上限 `kPointShadowEvssmMaxLights`（= 8）的**唯一声明点** =
// scene_forward_schema.lua（契约容量，由反射工具生成 scene_forward_types_generated）。
// 为什么这里 re-export 而不是再定义一份：两个模块在同一个 namespace Knodax 各导出一个同名
// inline constexpr 变量时，同时 import 两者的 TU（frame_draw_list / shadow_config:policy …）
// 直接编不过（实测 clang: declaration attached to named module 'x' cannot be attached to
// other modules）⟹ 配置层与测试经本模块消费同一枚实体，值仍只有一处。
export import scene_forward_types_generated;

namespace Knodax {

// 点光 EVSSM 图集灯预算硬上限 = 8（kPointShadowEvssmMaxLights，见上面的 re-export 说明）。
// `point_shadow_policy.evssm_max_lights` 必须 ≤ 它（解析器 fail-fast，不 clamp）。

// 批 N6a（docs/shadow_routes_plan.md §2 定案）：阴影路线配置（configs/shadow.lua）。
// 一个枚举（软影滤波轴）+ 每档自己的调参块 + 一个正交的 IZB 修饰（硬影 mask）。
// **N6b 起本模块是阴影门的唯一真相源**：`shadowConfig()` 单例承载解析结果，6 处消费点
// 一律经 `shadowFormPlan()`（下面的形态决策表）读形态，`DiagnosticsConfig` 的旧阴影字段
// 已删除（旧键出现在 diagnostics.lua 仍 fail-fast = 永久护栏 `checkMigratedShadowKeys`）。
// 本文件不抄映射表（红线 4：表只住 `shadowFormPlan` 的实现体，抄一次漂一次）。

/**
 * 阴影**软影滤波轴**（configs/shadow.lua 的 `mode`，四值互斥）。
 *
 * IZB **不进枚举**（docs/shadow_routes_plan.md §2 红线 1）：交付路径就是 csm + izb
 * 同时开，且「IZB 近场细影 + 远场软影」混接要求两者共存 ⟹ 枚举管软影滤波、`izb` 管
 * 硬影 mask，两条轴正交。
 *
 * 失效形态决定未知值必须 fail-fast（`cull_replay` 同一条纪律）：拼错的值若静默回落
 * 默认档，读数就变成"你以为在测 EVSSM，其实跑的是 CSM"，而两边画面看起来都"合理"。
 */
export enum class ShadowMode {
	none,  ///< 无阴影（旧门 shadow_pass=false 的对应形态）
	csm,   ///< 默认：级联阴影 + 4 抽头 PCF（交付形态）
	pcss,  ///< 批 11.5：接触硬化软阴影（blocker 搜索 + 变半径加权 PCF）
	evssm, ///< 批 11.6：指数级联阴影矩（远场软影；生效性边界 → docs/shadow_routes_plan.md §4）
};

/**
 * 反查 `ShadowMode` 的配置名（与 `mode` 取值表一致，回显/日志/报错共用；
 * tests/test_scene_config.cppm 的「回显 = 配置名」断言钉住与 parseShadowMode 同集合）。
 * @param mode 阴影路线
 * @return 配置名字符串
 */
export const char* shadowModeName(ShadowMode mode);

/**
 * `mode` 字符串 → 枚举（**未知值返回 error 并列出全部合法值，不静默回落**）。
 * @param name 配置里的字符串值
 * @return 枚举值；非法串返回 ConfigLoadFailed（message 列出 "none"/"csm"/"pcss"/"evssm"）
 */
export [[nodiscard]] std::expected<ShadowMode, Error> parseShadowMode(std::string_view name);

/**
 * **接触阴影**档位（configs/shadow.lua 顶层 `contact_shadow`，三值互斥；债-178）。
 *
 * 为什么是枚举而不是布尔（项目纪律，逐字同 `ShadowMode`）：两档实现**互斥**（同一条 pass 只能
 * 装一份 SPV），而「几档互斥用枚举」把「配置能写出而跑不起来」的组合表达不出来。
 * 失效形态同样决定未知值必须 fail-fast：拼错的值若静默回落，读数就变成「你以为在测屏幕空间档，
 * 其实跑的是光追档」——而两档的画面差别恰好就是本刀要量的东西。
 *
 * ## 两档的取舍（完整版 → `docs/contact_shadow_plan.md`，此处只留判据形状）
 *
 * | 档 | 遮挡来源 | 需要 TLAS（RT 硬前置） | 屏幕外遮挡体 |
 * |---|---|---|---|
 * | `screenSpace` | 本帧深度缓冲（16 步屏幕空间步进） | **不需要** | 看不见（按可见处理）|
 * | `rayTraced`   | 启动期烘焙那枚 TLAS（一条短射线） | **需要** | 看得见 |
 *
 * 默认 `off` = 出厂截图锚不动；翻默认要重立锚，等用户按帧预算拍板。
 */
export enum class ContactShadowMode {
	off,          ///< 默认：不接这条 pass（图里没有它，light 的 binding 17 指 1×1 白纹理）
	screenSpace,  ///< `"ss"`：屏幕空间深度步进，不依赖 RT
	rayTraced,    ///< `"rt"`：沿太阳方向追 TLAS 短射线（需要 TLAS）
};

/**
 * 反查 `ContactShadowMode` 的配置名（回显/日志/报错共用；与 `parseContactShadowMode` **必须
 * 同集合**，tests/test_scene_config.cppm 的往返断言钉住）。
 * @param mode 接触阴影档位
 * @return 配置名字符串
 */
export const char* contactShadowModeName(ContactShadowMode mode);

/**
 * `contact_shadow` 字符串 → 枚举（**未知值返回 error 并列出全部合法值，不静默回落**）。
 * @param name 配置里的字符串值
 * @return 枚举值；非法串返回 ConfigLoadFailed（message 列出 "off"/"ss"/"rt"）
 */
export [[nodiscard]] std::expected<ContactShadowMode, Error> parseContactShadowMode(
	std::string_view name);

/**
 * **前向点光阴影**档位（configs/shadow.lua 顶层 `point_shadows`，五值互斥）。
 *
 * 与 `ContactShadowMode` 同一条纪律（互斥档用枚举、未知值 fail-fast）：`"off"` = 图里
 * 根本没有 `point_shadow` pass、scene header `pointShadowWords = 0`（`shadeLights` 不读
 * 可见度 buffer、点光因子恒 1.0 = 逐位旁路）；`"rt"` = 加一条全屏 pass，对**每盏前向点光**
 * 追可见性射线（radius > 0 走 8 条软半影采样，否则单条硬影），写按灯数伸缩的
 * `PointShadowWord` storage buffer（binding 63；每像素 words 个 uint，每 uint 打包 4 盏灯
 * 8-bit），`shadeLights` 点光分支按灯下标读取。旧 RGBA8 颜色附件保留作图形态/调试观察，
 * 不再是采样消费源。
 *
 * ## 五档（P2-I I2；`docs/I2_混合阴影_plan.md` §3.1）
 *  · `"off"`     —— 不接（代码默认；逐位旁路）。
 *  · `"rt"`      —— **旧 RT 档**：固定 8 条黄金角圆盘射线，逐位兼容锚；🔴 **不受**
 *                   `point_shadow_policy` 影响（`near_ssp` 等只服务新档）。
 *  · `"rt_ssp"`  —— RT 多 SSP 后端**独立启用**：所有点光走分层多采样光追，采样数/预算由策略给。
 *  · `"evssm"`   —— EVSSM 点光后端**独立启用**（对照 / 低预算档）。
 *  · `"hybrid"`  —— 按 `PointShadowPolicy` 混合两后端（内置默认 preset = 近 `rt_ssp` / 远 `evssm`，
 *                   阈值/度量/后端/预算都是数据，引擎不写死）。
 *
 * ⚠ Phase 1a 只落**配置面**（解析/校验/回显）：`rt_ssp`/`evssm`/`hybrid` 的图与运行期实现
 * 在后续 Phase 接线。`"off"`/`"rt"` 构造性逐位不变的另一半是：运行期**完全不读**
 * `point_shadow_policy`（解析器仍解析/校验/回显它，供编辑器与未知键护栏使用）。
 *
 * ## 边界（P2-I I1 起）
 *  · **灯数**：容量随场景灯数运行期分配（旧 RGBA8 四通道 / 槽 1..3 上限已删）；非点光 /
 *    空槽 / 强度 0 / 退化距离按 1.0（失效方向 = 不压暗）。
 *  · **透明段**：transmission 分支已接点光可见度（binding 63）；非透射 BLEND 保持旧旁路。
 *  · **软半影**：radius > 0 取 8 条黄金角圆盘射线平均；radius = 0 单条射线（理想点光）。
 *  · `"rt"` 要**启动期烘焙那枚 TLAS**（与 contact shadow 的 rt 档 / RTAO / RTGI 同一枚，
 *    不另建；RT 设备能力是硬前置）。TLAS 在场判点在装配层，不在这里。
 */
export enum class PointShadowMode {
	off,     ///< 默认（代码默认；出厂 shadow.lua 翻到 "rt"）：图里没有这条 pass
	rt,      ///< 旧 RT 档：每盏点光 8 条黄金角圆盘射线（radius=0 单条），逐位兼容锚
	rtSsp,   ///< `"rt_ssp"`：RT 多 SSP 后端独立启用（采样数由策略 near_ssp 给）
	evssm,   ///< `"evssm"`：EVSSM 点光后端独立启用（点光矩图集；Phase 3 接图）
	hybrid,  ///< `"hybrid"`：按 PointShadowPolicy 在近/远层之间选择后端
};

/**
 * 反查 `PointShadowMode` 的配置名（回显/日志/报错共用；与 `parsePointShadowMode` 同集合）。
 * @param mode 点光阴影档位
 * @return 配置名字符串
 */
export const char* pointShadowModeName(PointShadowMode mode);

/**
 * `point_shadows` 字符串 → 枚举（**未知值返回 error 并列出全部合法值，不静默回落**）。
 * @param name 配置里的字符串值
 * @return 枚举值；非法串返回 ConfigLoadFailed（message 列出五档）
 */
export [[nodiscard]] std::expected<PointShadowMode, Error> parsePointShadowMode(
	std::string_view name);

/**
 * **点光阴影后端**（`point_shadow_policy.backend_near` / `.backend_far` 与 per-light override）。
 *
 * 与档位枚举分开是策略层的要求：`point_shadows` 选"这一档跑什么形态"，
 * 后端枚举只描述"A / B / 不跑"，同一份策略数据可被编辑器任意组合（全 RT、全 EVSSM、混合），
 * 引擎代码不为近/远写第二条隐藏规则（`docs/I2_混合阴影_plan.md` §3.4）。
 */
export enum class PointShadowBackend {
	off,    ///< `"off"`：该层不跑点光阴影
	rtSsp,  ///< `"rt_ssp"`：多 SSP 光追后端
	evssm,  ///< `"evssm"`：EVSSM 点光后端
};

/**
 * 反查 `PointShadowBackend` 的配置名（回显/日志/报错共用；与 parse 同集合）。
 * @param backend 后端
 * @return 配置名字符串
 */
export const char* pointShadowBackendName(PointShadowBackend backend);

/**
 * 字符串 → `PointShadowBackend`（未知值 fail-fast，列出全部合法值）。
 * @param name 配置里的字符串值
 * @return 枚举值；非法串返回 ConfigLoadFailed
 */
export [[nodiscard]] std::expected<PointShadowBackend, Error> parsePointShadowBackend(
	std::string_view name);

/**
 * **近/远分层度量**（`point_shadow_policy.layer_metric`）。
 *
 * 初版只有 `view_depth`（接收面相机线性视深，米）。枚举而不是布尔/字符串直传：
 * 接口要给编辑器后续加 `screen_metric` / `light_budget` 留位，未知值必须 fail-fast
 * （静默回落 = "你以为按视深分层，其实按别的度量"）。
 */
export enum class PointShadowLayerMetric {
	viewDepth,  ///< `"view_depth"`：按接收面到相机的线性视深（米）分层
};

/**
 * 反查 `PointShadowLayerMetric` 的配置名（回显/日志/报错共用；与 parse 同集合）。
 * @param metric 度量
 * @return 配置名字符串
 */
export const char* pointShadowLayerMetricName(PointShadowLayerMetric metric);

/**
 * 字符串 → `PointShadowLayerMetric`（未知值 fail-fast，列出全部合法值）。
 * @param name 配置里的字符串值
 * @return 枚举值；非法串返回 ConfigLoadFailed
 */
export [[nodiscard]] std::expected<PointShadowLayerMetric, Error> parsePointShadowLayerMetric(
	std::string_view name);

/**
 * **单灯策略覆盖**（`point_shadow_policy.overrides` 的元素；编辑器可填）。
 *
 * 空表 = 全用全局策略。字段语义：
 *  · `lightIndex`：场景点光下标（`light`，**必填**；非负整数）。
 *  · `backend`：该灯用哪个后端（缺省 `rtSsp`）。
 *  · `ssp`：该灯的 RT 采样数；**0 = 用全局 `near_ssp`**。
 *  · `nearDistance`：该灯的分层阈值；**< 0 = 用全局 `near_distance`**（度量仍由全局
 *    `layer_metric` 决定）。
 */
export struct PointShadowLightOverride {
	uint32_t lightIndex = 0;                              ///< 灯下标（overrides[i].light）
	PointShadowBackend backend = PointShadowBackend::rtSsp;  ///< 该灯后端
	uint32_t ssp = 0;                                    ///< 0 = 用全局 near_ssp
	double nearDistance = -1.0;                           ///< <0 = 用全局 near_distance
};

/** 点光 EVSSM 策略默认灯预算 / 面边长（`PointShadowPolicy` 成员初值与本文件单一源）。 */
export inline constexpr uint32_t kPointShadowPolicyDefaultEvssmMaxLights = 4;
/** 点光 EVSSM 策略默认单面边长（见上）。 */
export inline constexpr uint32_t kPointShadowPolicyDefaultEvssmFaceResolution = 256;

/**
 * **点光阴影策略块**（configs/shadow.lua 的 `point_shadow_policy`；`docs/I2_混合阴影_plan.md`
 * §3.1 / §3.4）。
 *
 * 策略归编辑器/配置所有：引擎只提供两个后端原语 + 这份契约 + 默认 preset，不把
 * "近景必须 RT、远景必须 EVSSM"写死。本结构是 Phase 1b 下发 scene data 的 C++ 侧来源。
 *
 * ## 字段与校验（解析器一律 fail-fast，不 clamp 不静默回落）
 *  · `nearBackend` / `farBackend`：`backend_near` / `backend_far`，`off`/`rt_ssp`/`evssm`
 *    任意组合（允许两端同后端 = 一键全 RT / 全 EVSSM）。
 *  · `layerMetric`：`layer_metric`，初版只 `view_depth`。
 *  · `nearDistance`：`near_distance`（米；`view_depth` 的分界，**>= 0 且有限**；0 = 全远景）。
 *  · `nearSsp`：`near_ssp`（RT 后端每样本可见度射线数，**必须在 [1, 64]**；候选 8/16/24/32，
 *    默认 16；旧 `"rt"` 档不受它影响）。
 *  · `evssmMaxLights`：`evssm_max_lights`（点光 EVSSM 图集灯预算，**>= 1**；超预算按影响
 *    权重选灯并一次性日志，未入图集灯回退 `rt_ssp` 单射线，不静默丢灯）。
 *  · `evssmFaceResolution`：`evssm_face_resolution`（立方体单面边长，**2 的幂且在
 *    [64, 1024]**；候选 128/256，默认 256）。
 *  · `evssmExponent`：`evssm_exponent`（EVSM 指数，**必须在 (0, 8]**；5.5 是典型值，
 *    fp16 上界约 5.5，更大的值需先证明不溢出再调）。
 *  · `evssmSearchRadius` / `evssmMaxPenumbra`：搜索半径 / 半影上限（**有限且 > 0**）。
 *  · `overrides`：per-light 覆盖表；缺省 = 空表；出现时必须是**数组状的表**，元素必须是
 *    表，`light` 必填，`ssp`（0 或 [1,64]）与 `near_distance`（有限）会被校验。
 *
 * ⚠ `point_shadows = "off"/"rt"` 时运行期**不读**本块，但解析器仍解析/校验/回显它
 * （编辑器与未知键护栏需要）——类型错/越界在启动期照样拒。
 */
export struct PointShadowPolicy {
	PointShadowBackend nearBackend = PointShadowBackend::rtSsp;   ///< backend_near
	PointShadowBackend farBackend = PointShadowBackend::evssm;    ///< backend_far
	PointShadowLayerMetric layerMetric = PointShadowLayerMetric::viewDepth;  ///< layer_metric
	double nearDistance = 18.0;        ///< near_distance（米；>= 0 且有限）
	uint32_t nearSsp = 16;              ///< near_ssp（[1, 64]）
	uint32_t evssmMaxLights = kPointShadowPolicyDefaultEvssmMaxLights;  ///< evssm_max_lights（>= 1）
	uint32_t evssmFaceResolution = kPointShadowPolicyDefaultEvssmFaceResolution; ///< evssm_face_resolution（2 的幂，[64, 1024]）
	double evssmExponent = 5.5;         ///< evssm_exponent（(0, 8]）
	double evssmSearchRadius = 16.0;    ///< evssm_search_radius（有限且 > 0）
	double evssmMaxPenumbra = 32.0;     ///< evssm_max_penumbra（有限且 > 0）
	std::vector<PointShadowLightOverride> overrides;  ///< per-light 覆盖（默认空 = 全用全局）
};

/**
 * 软影调参块（pcss / evssm 两档各持一份，**按档分立**——消掉旧门「两套门共用一套
 * `pcss_*`」的债-16⑤）。clamp 口径沿用旧 `pcss_*` 三键（diagnostics_impl 既有实现）：
 * sun_degrees clamp [0, 5]，两个半径 clamp [1, 64]（成本护栏）。
 */
export struct ShadowTuning {
	double sunDegrees = 0.53;   ///< 太阳视直径（度；物理真值 0.53；写大 = 艺术化夸张半影）
	double searchRadius = 16.0; ///< blocker 搜索半径上限（图集纹素；clamp [1, 64]）
	double maxPenumbra = 32.0;  ///< 半影半径上限（图集纹素；clamp [1, 64]）
	/**
	 * 滤波核**宽度下限**（图集纹素；clamp [0, 64]；**0 = 不设下限**）。
	 *
	 * 批 N6d。出厂太阳角 0.53° 下 `penumbraTexels < 1` ⟹ 抽点半径 `r ≈ 0.5` 纹素，5 个抽点
	 * 全落进同一个 2×2 双线性邻域（实测：单抽头变异与基线**逐位相同**、太阳角敏感度**恰好
	 * 0.000%**）⟹ 核根本没张开，EVSSM 退化成「单纹素深度比较」= CSM 去掉 PCF。
	 * **默认 16 = 实测唯一贴上 CSM 形态的点**（带核比 1.000、每影像素深度 50 vs CSM 52 LSB）；
	 * 权衡表（覆盖 ↔ 不透明度单调互换）逐档读数在 `kdx/shaders/shadow.slang` STEP 2.5 注释。
	 * ⚠ 曾有第二个键 `coherence_texels`（跨断崖抽点一致性闸门），**实测净负作用**
	 *   （foot=32 时覆盖率比 0.845 → 0.526）已删；归因 → `docs/shadow_routes_plan.md` §4.2。
	 */
	double minFootprintTexels = 16.0;
};

/**
 * CSM 档调参块（configs/shadow.lua 的 `csm`）。
 *
 * 批 N6a 的定案形状里它是**预留空块**（当时无调参键，回显恒 "reserved"、gate_lint 只以
 * nullptr 行挂号）；本批填入第一枚键，形状与 pcss / evssm 两块同构（回显表里以 `csm.` 点分
 * 前缀声明 ⟹ 未知子键护栏自动对它下钻，写错键名不再"不报错也不生效"）。
 */
export struct ShadowCsmTuning {
	/**
	 * 硬件**斜率深度偏置**（slope-scaled depth bias；`csm.slope_bias`；clamp [0, 64] 防手滑，
	 * 口径与 pcss 两半径的 clamp 同形）。
	 *
	 * **单位** = Vulkan 的 `depthBiasSlopeFactor`（`vkCmdSetDepthBias` 第三形参）：**无量纲的
	 * 斜率系数**，既不是深度值也不是纹素数。光栅阶段给每个片元的深度加 `offset = m · dZ/dpixel`
	 * （m = 本值，dZ/dpixel = 该片元所在表面在窗口坐标系下的深度变化率），深度测试与写入用的
	 * 都是加完之后的值——所以它是"按表面陡峭程度自动加容差"，而不是一个固定的偏移量。
	 *
	 * **消费点**：`StateKit` 构造期读它写进 shadow pass 的 `RenderState::depthBiasSlope`
	 * （kdx/state_kit.cppm），只作用在阴影深度 pass（其余 pass 的 slope 恒 0）。
	 *
	 * ## 本键为什么存在（接线史，别再走一遍）
	 *
	 * 批 11.2 就把 `RenderState::depthBiasSlope` 与 `shadowState` 的基建建好了，注释写着
	 * 「**尚未调**」——**真相是它从来没接通**：`applyDynamicState` 曾写
	 * `setDepthBias(scale, slope, 0.0f)`，而 `vkCmdSetDepthBias` 的形参序是
	 * (constant, **clamp**, slope)，clamp 在 slope 前面 ⟹ slope 字段被送进 clamp 位、真斜率恒 0。
	 * 填非零值时 VVL 立刻报 `depthBiasClamp is 1.0 (not 0.0f), but the depthBiasClamp feature
	 * was not enabled`——**一调就红，而红的是接线不是参数**，所以它一直停在"尚未调"。
	 * 接线已修（`kdx/shader.cppm`，全 pass 默认 0 ⟹ 修复本身逐位不变）。
	 *
	 * ## 默认 0（关闭）的定档依据（2026-10-19 实测；口径与扫描表见 `imgqa shadow-grain`）
	 *
	 * 定档必须**同时**看"稳定性收益"与"真实遮挡存活率"两列。只看左边会一路调到 16 去
	 * （本仓第一天就差点这么定，主 agent 也错过一次）；而右边那列**必须按缝深逐档扫**，
	 * 只看一个缝深会得出"8 是零损失最右端"的错误结论（那是 d=0.30 的局部事实）：
	 *
	 * | 本值 | 两机位覆盖度差（越小越稳） | 全图阴影面积 | 靶上真实槽底影带存活率<br>（d=0.30/0.24/0.20/0.17/0.14 m） |
	 * |---|---|---|---|
	 * | **0** | 0.069 | 29.6% | **1.00 / 1.00 / 1.00 / 1.00 / 1.00** |
	 * | 4 | 0.060 | 28.6% | 1.00 / 1.00 / 1.00 / 1.00 / **0.00** |
	 * | 6 | — | — | 1.00 / 1.00 / 1.23 / 0.00 / 0.00 |
	 * | 8 | 0.057 | 28.0% | 1.00 / 1.40 / **0.00 / 0.00 / 0.00** |
	 * | ≥12 | 0.017 | 26.8% | 0.00 / 0.00 / 0.00 / 0.00 / 0.00 |
	 *
	 * ⟹ **本键的收益区间与它的真影子损失区间重合**：任何非零值都会把某个量级的真实遮挡带
	 * 整条抹光（存活率 0.00 = 抹光，不是变淡），而 bistro 上的稳定性收益只有 17%（0→8）。
	 * 拿 17% 的稳定性换掉一档真实遮挡，不划算 ⟹ 取 0。
	 *
	 * 🔴 **护栏**：`imgqa shadow-grain` 的 J1 就是守这张表的——把本值调大（哪怕调到 8）
	 *   它会**立刻红**并点名被抹光的那条缝。改本值前先跑它。它的灵魂变异（默认 8→16 → J1 红）
	 *   已在交付时实跑验红，所以这条护栏不是装饰。
	 *
	 * **与常数 depth bias 的分工**：常数项（`RenderState::depthBiasScale`，全仓无人写、恒 0）
	 * 是**整面统一**加一段容差，写大把陡峭面与缓面一起吃掉；斜率项只按 dZ/dpixel 加容差。
	 * 实测常数项推到能压住门板（0.02）时，全图阴影面积掉到 23.3%（−21%），比本键同收益档
	 * 更贵 ⟹ 两个都不是这个问题的解。
	 *
	 * **0 = 关闭**（消费点随之给 `depthBiasEnable = false`）⟹ 与本键加入前的历史**逐位相同**，
	 * 这条"门没开就不许夹带任何改动"的取数口径见 skill `kdx-verify` 的逐位回归方法学。
	 *
	 * 🔴 **别把本键当成"影子随相机漂"的解**：用户报障的那块门面，其阴影经分辨率 ×4 探针
	 *   （图集 2048→8192，纹素细 4 倍）验证**不随精度消失**（覆盖度 0.071→0.087，不降反升）
	 *   ⟹ 它是真实遮挡，不是量化伪影；它随相机变是**算错**。级联边界只解释约 30%
	 *   （单级联实验：0.069 → 0.048），**剩余根因未定 → 债-139**。
	 */
	double slopeBias = 0.0;

	/**
	 * **强制选级**诊断键（`csm.force_cascade`；int，clamp [-1, 7] 防手滑）。
	 *
	 * **取值**：`-1` = 关（出厂，逐位不变）；`0..count-1` = 把**全场景**钉到该级采样
	 * （count = kActiveShadowCascades，现值 4）。射程外的整数（含被 clamp 到 7 的手滑值）
	 * 一律按"关"处理——判据在消费函数里，不在解析器里。
	 *
	 * **消费点**：`fillShadowData` 拿它过一道 `forceShadowCascadeSplits`（kdx/scene_context.cppm）
	 * 后写进 **scene data 的 shadowSplits** ⟹ 只换采样源。
	 * 🔴 **级联几何一律不动**：CPU 侧算级联球/切片用的 `cascadeSplitDistance` 与 shadowNear/Far
	 * 照常，本键改的只是"片元被允许落在哪一级"。几何若跟着变，测到的就不是"同一套级联几何下
	 * 换采样源"，相邻级差分的全部意义随之消失。
	 *
	 * ## 本键为什么存在
	 *
	 * 债-139 要量"相邻两级对同一块表面的分歧有多大"。已实测：任何**屏幕空间**统计量都会被
	 * 无关的真影边淹掉（影边数量与级间分歧同量级，分不开）。唯一无偏的仪器是把全场景钉死到
	 * 某一级渲一张、再钉到下一级渲一张做差分——两次只有"从哪一级取遮挡"这一个变量。
	 * 钉级不需要改 shader：采样端选级是三段无条件比较，覆写它读到的四个数即可
	 * （编码与"为什么 0 那一侧安全"→ `forceShadowCascadeSplits` 的注释）。
	 *
	 * ⚠ **这是量具不是画质旋钮**：钉级后的画面是错的（整屏用一级覆盖，出块旁路整片没影子）。
	 * 出厂 -1 保证交付形态下本键对图像**零影响**。
	 */
	int forceCascade = -1;
};

/**
 * 阴影配置（configs/shadow.lua → ShadowConfig）。**代码默认 = 交付形态**
 * （mode=csm、**izb=false**）。izbGrid / izbDumpFrame 是 izb 子块的诊断两键（语义沿用旧
 * izb_grid / izb_dump_frame）。
 *
 * ### izb 默认 true → false（2026-10-10，用户放行换红线）
 *
 * 这里曾经是 `true`，理由只是「承认出厂开」（§1 拍板 3）——**那是记录现状，不是质量裁决**。
 * 实测两个结构性缺陷（读数与复现配方 → `docs/shadow_routes_plan.md` §7）：
 *
 * 1. **随相机爬行的接缝**：IZB 只覆盖 **cascade-0 光空间盒**（`izb_create.comp.slang` 头注自陈
 *    「v1 只覆盖 split0 范围…HFTS 分区留阶段 2」），盒外回落 `sampleShadow1Tap`（CSM 4 抽头 PCF）。
 *    两套算法在边界两侧给出**不同答案** ⟹ 边界成了一条在世界表面上爬的线。三色哨兵（盒内全黑 /
 *    盒外全白）一步定死：实测那条蓝色裂缝**正好压在盒边界上**。默认机位实测 **1.76% 屏幕判反**，
 *    亮度差中位 **16 LSB**、p95 41、最高 **160 LSB**（8 LSB 是本仓"刚好可觉"口径）。
 * 2. **管辖范围内系统性欠遮挡**：`imgqa izb` 自己打印的 `INFO 变亮（CSM 遮而 IZB 放）`=
 *    **405048 px**（rig，占屏 44%）。这条此前被登记成 INFO 放过去 = 判据记录了缺陷又放它过。
 *
 * 关掉是**测出来的选择**，不是妥协：CSM 单独一档已被 `imgqa swim` 证明影场世界不变（零位移失配
 * 0/63835），且 `light.frag.slang` 头注记着「同一太阳下 IZB 遮挡集 ⊆ CSM 遮挡集」⟹ 拿 CSM 单独
 * 作源不丢遮挡（它遮的是超集），只丢那条缝。**IZB 代码路径一律保留**（`mode` 与 `izb` 正交，
 * 开回来仍可用），gate_lint 对 `izb.on = true` 出 **warn** 把上面两个读数带在消息里，防止被随手打开。
 */
export struct ShadowConfig {
	ShadowMode mode = ShadowMode::csm;  ///< 软影滤波轴（四值互斥）
	bool izb = false;                   ///< 正交修饰：光空间硬影 mask（要求 mode != none）。
	                                      ///< **默认 false 的理由见上方整段**，别当笔误改回 true
	uint32_t izbGrid = 512;              ///< 光空间 IZB 网格边长 G（izb.grid；clamp [64, 2048]）
	uint32_t izbDumpFrame = 0;           ///< 第 N 帧起回读 head 直方图打日志（izb.dump_frame；0=关）
	/**
	 * **接触阴影**档位（顶层 `contact_shadow`；债-178）。**默认 off = 出厂截图锚不动**。
	 *
	 * 治的是阴影图在物体与地面交界处「松手」的那一圈亮缝（peter-panning）：抗痤疮的两枚偏置
	 * （`kShadowDepthBiasWorld` / `kShadowNormalOffsetScale`）必然把影子从桩底推开一条缝，
	 * 而 AO 补不了它——AO（只剩 RTAO）只乘 GI 间接漫反射，
	 * **直接光那一项不过 AO**（裁决 → `docs/rtgi_plan.md` §4.3「按光照项分工」）。
	 *
	 * 形态 = 一条**独立的全屏 fragment pass**，写一张 R8 可见度附件，由 `light.frag` 乘到直接光
	 * 的阴影因子上。三档取值与两档实现的取舍表在 `ContactShadowMode` 的段头（本文件不重抄）。
	 * 门关（`"off"`）= 图里没有这条 pass，而 light 的 binding 17 指向 1×1 白纹理 ⟹ 乘 1.0 =
	 * 逐位不变。
	 *
	 * 🔴 **只有 `"rt"` 档要 TLAS**（射线要追启动期烘焙那枚 TLAS）；
	 * `"ss"` 档读的是本帧深度缓冲，不需要 TLAS。TLAS 不在场的判点在装配层
	 * （`main:shadow_slots::contactTlasSlotOrThrow`，抛并点名来源），不在解析器里——
	 * 解析器看不见设备事实。
	 *
	 * 🔴 **`"rt"` 是有效档**（2026-11-07 恢复原名）。它一度被改名 `"rt-experimental"` 并拒绝旧名，
	 * 理由「把接触阴影加在向阳侧，根因是 TLAS/BLAS 几何」——**归因错了**：真根因是
	 * `RtgiGridTuning::rtOrigin` 的零值哨兵让 `rtgiGridShift` 退化，射线原点偏一整枚 RT 原点
	 * （债-187，实测 2.4–4.5 m）。BLAS/TLAS 几何逐字段核对通过（债-186 改判）。
	 * 两档的取舍现在是**画质边界**而非对错：rt 看得见屏幕外的遮挡体、0.037 ms；
	 * ss 看不见屏幕外、0.070 ms。翻默认（off → ss 或 rt）**都要重立截图锚**，等用户按帧预算
	 * 拍板；开门验证用 `--set 'shadow:contact_shadow="ss"'` / `="rt"`。
	 * 读数 → `docs/contact_shadow_plan.md` §验收。
	 */
	ContactShadowMode contactShadow = ContactShadowMode::off;
	/**
	 * **前向点光硬阴影**档位（顶层 `point_shadows`）。**代码默认 off**（无配置目录的测试/
	 * 合成靶仍走逐位原样路径）；出厂 `configs/shadow.lua` 翻到 `"rt"`。
	 *
	 * 形态 = 一条独立全屏 pass 对每盏前向点光写可见度，按灯数伸缩打包进 `PointShadowWord`
	 * storage buffer（binding 63；`shadeLights` 点光分支读回）。与接触阴影互不重叠：那条只乘
	 * 定向光，本条只乘点光（施加点在 pbr.slang::shadeLights 的两个分支，分工明确）。
	 * 门关 = 图里没有这条 pass、header `pointShadowWords = 0` ⟹ 不读 buffer = 逐位旁路。
	 */
	PointShadowMode pointShadows = PointShadowMode::off;
	/**
	 * **点光阴影策略块**（顶层 `point_shadow_policy`；五档里只有 `rt_ssp`/`evssm`/`hybrid`
	 * 在后续 Phase 运行期消费它）。`"off"`/`"rt"` 不读 = 构造性逐位不变；但解析器总是
	 * 解析/校验/回显（编辑器与未知键护栏需要，见 `PointShadowPolicy`）。
	 */
	PointShadowPolicy pointShadowPolicy{};
	ShadowCsmTuning csm{};               ///< CSM 档调参（阴影深度 pass 的光栅阶段消费，与软影滤波档无关）
	ShadowTuning pcss{};                 ///< PCSS 档调参（mode=pcss 时消费）
	ShadowTuning evssm{};                ///< EVSSM 档调参（mode=evssm 时消费）
};

/**
 * 形态决策表（**唯一真相源**，docs/shadow_routes_plan.md §2 红线 4）：`mode` + `izb` →
 * 各消费点要的那四件事 + 本档调参。
 *
 * 为什么要有这张表：改造前"这条阴影路到底跑不跑"散在 6 处消费点各写一遍布尔组合
 * （`shadowEvssm && shadowPass`、`shadowEvssm 优先 / shadowPcss 次之` 的让位链…），
 * 加一档就要改六处、漏一处就是"配置写了、什么都没发生"。枚举 + 单点查表把选路判断
 * 收成一处：两门同开这类**根本不该存在**的组合从此表达不出来（让位链不是被"修好"，是被
 * 消掉）。`gate_lint` / `shader_registry` / `Renderer` 三处从它读，文档不抄（红线 4）。
 *
 * ⚠ **生命周期**：`tuning` 是入参 `cfg` 的引用 ⟹ 调用方必须让 `cfg` 活得比返回值久。
 * 消费点一律传 `shadowConfig()`（进程级单例），天然满足；**别拿临时量调它**。
 */
export struct ShadowFormPlan {
	bool drawAtlas = false;          ///< 图首 shadow0..3 段画不画投影体（= 旧 shadow_pass）
	std::string_view spvSuffix;      ///< "" | "_PCSS_SOFT" | "_EVSSM_SOFT"（采样 frag 变体后缀）
	bool buildEvssmMoments = false;  ///< 构不构造 EvssmShadow 矩图链
	bool consumeIzbMask = false;     ///< light 条目选不选 IZB_CONSUME 变体 / 构不构造 IzbShadow
	/**
	 * 接哪一档**接触阴影**（债-178；= configs/shadow.lua 顶层 `contact_shadow`，三值枚举）。
	 *
	 * 🔴 它在这里而不是让装饰器自己读 `shadowConfig()`：本表是**形态决策表的唯一真相源**
	 * （docs/shadow_routes_plan.md §2 红线 4），装饰链的调用点（`main:graph`）从此与 IZB 那一格
	 * 同形——「这条能力落不落图、落哪一档」只有一个问处。今天它是 `cfg.contactShadow` 的**直通**
	 * （没有让位链、没有按 mode 分支），将来若要求「mode = none 时接触阴影也无意义」就在此处收，
	 * 而不是在装饰器里再判一次。
	 *
	 * ⚠ 带**档位**而不是带布尔：档位决定装配层选哪份 SPV（`_ss` / `_rt`），而「在不在图上」是
	 * 装饰器的事。两者今天同源（off ⟺ 不在图上），分开传是为了让「装饰成功但选错 SPV」这种
	 * 形态在装配层可读，而不是只能靠肉眼看图。
	 */
	ContactShadowMode contactShadow = ContactShadowMode::off;
	/** 接哪档**前向点光阴影**（顶层 `point_shadows`；五档 off/rt/rt_ssp/evssm/hybrid）。与
	 * contactShadow 同形：直通 cfg.pointShadows，不掺 mode/drawAtlas（它是独立的光照遮挡源，
	 * mode=none 时照样可为点光补影）。带档位而不是布尔的理由逐字同上面那条。 */
	PointShadowMode pointShadows = PointShadowMode::off;
	// **刻意没有 `tuning` 字段**（N6b 主 agent 裁决）：调参按档分立靠**消费点各读各的块**
	// （render_list 的 pcss 区读 `shadowConfig().pcss`、evssm 区读 `.evssm`），而不是靠
	// "按当前档挑一块"——两个 scene data 区同时被写、各自只有一个变体会读，"本档的那一块"
	// 这个量在运行期**没有消费者**；而返回 `const ShadowTuning&` 还是把决策表变成了
	// 悬垂引用发生器（`shadowFormPlan(ShadowConfig{})` 即悬空）。死值调参由 gate_lint 的
	// inertNote 喊（`pcss.*` 偏离默认但 mode≠pcss），不靠这里。
};

/**
 * 查形态决策表（纯函数，不读单例 ⟹ `just test` 毫秒级可测）。
 * @param cfg 阴影配置（消费点传 `shadowConfig()`；返回值引用它，见 `ShadowFormPlan` 生命周期条）
 * @return 本形态的五件事 + 本档调参
 */
export ShadowFormPlan shadowFormPlan(const ShadowConfig& cfg);

/**
 * 形态决策表（纯函数重载）：`mode` 来自特性层解析结果，覆盖 `cfg.mode`；
 * `izb / contactShadow / pointShadows` 仍直通 cfg。
 * @param cfg 阴影配置（调参块与直通字段来源）
 * @param mode 装配实际采用的 ShadowMode
 * @return 本形态的四件事 + 本档调参
 */
export ShadowFormPlan shadowFormPlan(const ShadowConfig& cfg, ShadowMode mode);

/**
 * 单例访问器（main setShadowConfig 后，深栈点 shadowConfig() 只读）。
 * 与 `diagnostics()` 同一条理由：消费点散在 render_list / shader_registry / Renderer /
 * main_scene 深处，给这一串签名加参数不值当（AGENTS「单例承载诊断/形态门」范式）。
 * @return 进程级 ShadowConfig 引用
 */
export ShadowConfig& shadowConfig();

/**
 * 填充阴影配置单例（main 启动期调用一次，此后只读——同 setDiagnostics）。
 * @param cfg 解析好的阴影配置
 */
export void setShadowConfig(const ShadowConfig& cfg);

/**
 * S3d：写入解析出的 ShadowMode（进程级装配事实，main 在 ShaderRegistry 之前设一次）。
 * 换 base 配置（setShadowConfig）会 reset，旧解析不作废留到下一档。
 * @param mode 由 `shadowModeOfResolution` 得到的变体
 */
export void setResolvedShadowMode(ShadowMode mode);

/** S3d：当前解析出的装配变体（未设置 = nullopt）。 */
export [[nodiscard]] std::optional<ShadowMode> resolvedShadowMode();

/**
 * S3d：所有生产消费点的唯一入口 = `shadowFormPlan(shadowConfig(), resolved.value_or(cfg.mode))`。
 * 未设置时回落 cfg.mode 只服务测试/早期调用；main 必须在 ShaderRegistry 之前显式设置，
 * 否则那条快捷回落不是装配路径的合法状态（启动期会拒，见 main_impl）。
 */
export [[nodiscard]] ShadowFormPlan activeShadowFormPlan();

/**
 * 解析器键轨迹（同 `DiagnosticsKeyTrace` 的用途：回显覆盖率护栏 + 未知键 lint 输入）。
 * 键名书写与 Lua 路径一致，子表字段用 `表名.字段`（如 `pcss.sun_degrees`）。
 */
export struct ShadowKeyTrace {
	std::vector<std::string> read;     ///< 解析器读过的键（解析器总是全量问一遍）
	std::vector<std::string> present;  ///< 文件里实际出现的键名：顶层 + 固定字段块下钻一层的 `块.子键`（债-129 第三刀；开放 map 只记表名）
};

/**
 * 回显表的全部键名（与 `ShadowKeyTrace::read` 同拼写）——单测据此做覆盖率断言，
 * 表本体在实现单元（格式化要用 fmt，不把 fmt 拉进本模块接口）。
 * @return 键名列表（顺序 = 回显顺序）
 */
export std::vector<std::string> shadowConfigEchoKeys();

/**
 * 门回显：只列**偏离默认值**的键（`key=value` 空格分隔）——启动日志 info 级用。
 * @param cfg 解析后的配置
 * @param defaults 比较基准（调用方传 `ShadowConfig{}`）
 * @return 一行文本；全默认时返回空串（调用方据此跳过打印）
 */
export std::string describeShadowGates(const ShadowConfig& cfg, const ShadowConfig& defaults);

/**
 * 门回显：全量键（`debug` 级用；排障时"这台机器的阴影门到底是什么状态"的一行真相）。
 * @param cfg 解析后的配置
 * @return 一行文本（`key=value` 空格分隔，顺序 = 回显表顺序）
 */
export std::string describeAllShadowGates(const ShadowConfig& cfg);

/**
 * 从 Lua 加载阴影配置（Lua 沙箱同 diagnostics：缺文件 = 回落交付默认 + warn；
 * 脚本/类型错误 = unexpected；`mode` 非法值 = unexpected 并列出合法值）。
 * 纯解析（不回灌任何单例），N6a 的 main 只打日志。
 * @param path 配置文件路径
 * @param trace 可选出参：键轨迹（覆盖率护栏与未知键 lint 的输入；传 nullptr = 不记录）
 * @return 解析好的 ShadowConfig；失败返回 Error
 */
export [[nodiscard]] std::expected<ShadowConfig, Error> loadShadowConfig(
	std::string_view path, ShadowKeyTrace* trace = nullptr);

}  // namespace Knodax
