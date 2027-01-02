module;
module runtime_config:impl;
import kdxfmt;

import runtime_config;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :keys;       // 键名真相源 + 未知键 lint（collectPresentKeys / lintUnknownRuntimeKeys）
import :failfast;   // fail-fast 键链（applyFailFastKeys / applyPresentModeKey）
import kdxstd;
import file_io;  // 文件 IO 唯一出口（探测器 / 整读）
import kdxlogger;
import vkerror;
import lua_config;
import lua_roles_generated;

namespace Knodax {

// loadRuntimeConfig 定义（Lua 解析整体移出接口 TU；本单元是叶子边）。

/**
 * render_scale 解析（Phase 14 批 14.3）：内部渲染分辨率倍率。
 *
 * 非有限值 / 越界 = 回落或钳制 + warn，**不 fail-fast**（与 ui_font_size 同处理：这是偏好量
 * 不是正确性契约，钳制后画面仍可看，而 fail-fast 会让一次笔误毁掉一次长跑）。
 * 缺键 = 保持传入值（即 `RuntimeConfig::renderScale` 的默认 1.0，单一真相源在结构体）。
 *
 * 抽成函数而非内联：`loadRuntimeConfig` 的认知复杂度已贴着规则上限，这段三分支内联会推过线。
 * @param root runtime.lua 根表
 * @param scale 写入目标（传入值 = 当前默认，缺键时原样保留）
 * @param logger 可为空（无日志器时静默按默认处理）
 * @param trace 键轨迹（缺键也记 = 解析器读过它，覆盖率护栏的输入）
 */
static void applyRenderScale(const LuaTable& root, float& scale, KDXLogger* logger,
	RuntimeKeyTrace& trace) {
	trace.read.emplace_back("render_scale");
	std::optional<float> raw = root["render_scale"].asFloat();
	if (!raw)
		return;
	const float v = *raw;
	// 钳制本体在 clampRenderScale（kdxbase）——配置侧与 Swapchain 构造侧共用同一个函数，
	// 所以"这里钳过一次、构造时又钳一次"不可能给出两个答案。本函数只负责**怎么出声**。
	const float clamped = clampRenderScale(v, scale);
	if (clamped != v && logger)
		logger->warn("runtime.lua render_scale = {} 不可用（非有限值或越界 [{}, {}]），回落 {}", v,
			kRenderScaleMin, kRenderScaleMax, clamped);
	scale = clamped;
}

/**
 * imgui 面板字体字段解析（Phase 10b 批 11b.1）：ui_font 空串 = 系统字体探测链；
 * ui_font_size 非正 = 配置笔误/缺省，回落默认 18（纯显示项，不 fail-fast）。
 * 抽成小函数以守住主解析函数的认知复杂度阈值。
 * @param root 配置根表
 * @param cfg 输出（只写 uiFont / uiFontSize 两字段）
 * @param trace 键轨迹（两键**无条件**记 = 覆盖率护栏输入）
 */
static void readUiFont(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("ui_font");
	trace.read.emplace_back("ui_font_size");
	if (std::optional<std::string> uiFont = root["ui_font"].asString())
		cfg.uiFont = *uiFont;
	if (std::optional<double> size = root["ui_font_size"].asDouble(); size && *size > 0.0)
		cfg.uiFontSize = static_cast<float>(*size);
}

/** 读一个可选布尔键（缺键 = 保持默认值）。类型错误 = **也保持默认，不报错**：
 *  `LuaValue::asBool()` 只在类型真是 boolean 时给值，其余（含字符串/数字）一律 nullopt，
 *  与缺键**不可分**（同字符串键的既有边界，`tests/test_scene_config.cppm` 对 `asString()`
 *  记过同类读数）。抽成函数而不是就地 `if`：`loadRuntimeConfig` 的认知复杂度已贴红线。
 *  @param root runtime.lua 顶层表
 *  @param key  键名
 *  @param dst  目标字段（仅在键存在时被写） */
void readBoolKey(const LuaTable& root, const char* key, bool& dst) {
	std::optional<bool> value = root[key].asBool();
	if (value)
		dst = *value;
}

/** 读一个可选浮点键（缺键 = 保持默认值，与 readBoolKey 同形）。
 *  类型错误 = 同样保持默认、不报错（`asFloat()` 非 number 即 nullopt，同 readBoolKey 的边界）。
 *  @param root 配置表（本函数不关心是哪一层，嵌套块传块表即可）
 *  @param key  键名
 *  @param dst  目标字段（仅在键存在时被写） */
void readFloatKey(const LuaTable& root, const char* key, float& dst) {
	std::optional<float> value = root[key].asFloat();
	if (value)
		dst = *value;
}

/**
 * `fsr` 嵌套块解析（批 14.6）：`fsr = { temporal = …, jitter = … }` 两枚调参。
 * 缺块 / 缺键 = 保持结构体默认（true/true = FSR 设计点，理由 → RuntimeConfig 字段注释）。
 * 键的归属就是本函数——**没有**扁平键的兼容双读：两个真相源是本项目反复登记的反模式。
 * 键轨迹在块入口**无条件**记全两枚调参键（覆盖率护栏输入，同 shadow applyTuningBlock 口径）。
 * ⚠ 阶段 5 新增的五枚运行期旋钮住在同一 `fsr` 块的可选子表 `tunables` 里（表结构 →
 *   `FsrTuning` 声明处），走**严格**契约（类型错/非有限/越域/未知字段/平铺旧键 = 启动
 *   fail-fast）⟹ 解析在 `runtime_config_failfast.cppm::readFsrTuningBlock`；本函数只读
 *   宽容的两枚布尔（`tunables` 表名由本函数的未知键放行表覆盖）。
 */
static void readFsrBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("fsr.temporal");
	trace.read.emplace_back("fsr.jitter");
	trace.read.emplace_back("fsr.fixed_frame_time_ms");
	const LuaTable fsr = root.getTable("fsr");
	if (!fsr.valid())
		return;
	readBoolKey(fsr, "temporal", cfg.fsrTemporal);
	readBoolKey(fsr, "jitter", cfg.fsrJitter);
	readFloatKey(fsr, "fixed_frame_time_ms", cfg.fsrFixedFrameTimeMs);
}

/**
 * `ssr` 嵌套块解析（批 15.1 总开关 + 同批参数面）：`enabled` 一枚总开关 + 6 枚调参。
 * 缺块 / 缺键 = 保持结构体默认（`ssrEnabled = false` = 图里没有 ssr pass；6 枚系数 =
 * `SsrTuning` 成员初始化值 = **全项目唯一真相源**，shader 侧零 fallback）。与 `aa` 正交
 *（`aa` 管抗锯齿选路，本块管 SSR 特性；组合语义 → RuntimeConfig::ssrEnabled 注释）。
 * 形态先例 = readFsrBlock（嵌套块 + readBoolKey，无扁平键双读兼容）。
 *
 * ## 🔴 两条 shader 侧不变式，配置层**刻意不校验**（判断理由，2026-10-10 拍板）
 *
 * 不变式：`bias_px < thickness_px`（违反 = 命中窗口 `[-thickness, -bias]` 为空 = 永不命中）、
 * `rough_full < rough_cutoff`（违反 = 门控反向：光滑面全关、粗糙面满反射；实测靶上覆盖率
 * 恰 0、泄漏 0，形态是"没反射"而不是 NaN 垃圾画面——NaN 只在 e0 == e1 且 roughness 恰等
 * 于 e0 的像素上出现）。
 *
 * 1. **校验会直接堵死反向消融。** `bias_px >= thickness_px` 正是判据 6 要跑的档（闭式期望
 *    = 凸包内覆盖率**恰为 0**），`thickness_px = 0` 同理。配置层把它当非法值拒了/钳了，
 *    就等于"为了让判据过而改判据"——只是改在配置层，更难查。
 * 2. **配置层校验管不住真正的写入方。** 这两条不变式的语义住在 shader，将来 RPC / imgui
 *    若接进来就是绕过配置层的路径 ⟹ 只在配置层校验 = 给人"已经防住"的错觉（第二个真相源）。
 * 3. **两种违反都是可见失效**（整屏没反射 / 垃圾画面），且 `just ssr-check` 判据 A 直接红
 *    ⟹ 不是本项目最怕的"静默漂移"形态。与之对照：`render_scale` 走"钳制 + warn"是因为越界
 *    值仍想要一张能看的图；这里的"越界"本身就是**档**，钳制 = 静默换档，比笔误更坏。
 *
 * ⟹ 本函数**原样透传**，一条 warn 都不发（warn 会在每次跑消融档时刷屏，教人不信任日志）。
 * 不变式的权威措辞在 `SsrTuning` 字段注释与 `ssr.frag.slang` 参数段。
 *
 * ## 为什么**暂**未往 gate_lint 挂号（2026-10-17 重写：原结论的三条理由已全部失效）
 *
 * gate_lint 的覆盖率护栏 = 单测断言 `gateLintRuleGates()` 与 `diagnosticsEchoKeys() ∪
 * shadowConfigEchoKeys() ∪ runtimeConfigKnownKeys() 的 meshlet. 前缀键` 三方相等 ⟹ 它的
 * 管辖范围 = `configs/diagnostics.lua` 与 `configs/shadow.lua` 两份配置，外加
 * `configs/runtime.lua` 的 **meshlet 块**（债-106 整块接管，不挑键）。**其余** runtime.lua
 * 键（含本块 `enabled`、`aa` / `render_scale` / `fsr.*`）今天仍不在表里，但这**不再是裁决
 * 结论，而是未还的账**（债-129 S2 射程）。原标题写「防后来者顺手补上」——实测方向正好防反了：
 *
 * 1. ❌「其余块没有『子键开而总门关』的孤立形态」——`fsr.temporal` / `fsr.jitter` 开了而
 *    `aa ≠ "fsr"`、`clip_mode`（scene.lua）设了而 `aa ≠ "taa"` **就是这个形态**，且它一直
 *    由工具层替引擎守着（`smoke.py` 的 `guard_flags` 两条 `fail()`）。**工具层的存在即本条反证**。
 * 2. ❌「硬塞要给 runtime.lua 造第三张回显表 = 第二真相源」——那张表**已经有了**：
 *    `kRuntimeKeys[]` / `runtimeConfigKnownKeys()`，meshlet 块吃的就是它。扩射程 = 改测试里
 *    那个前缀过滤，**不新增真相源**。
 * 3. ❌「`enabled` 的前置已由旧 `decorateSsrPass` 自己出 warn，lint 无话可说」——该 warn 已随
 *    债-129 **S3-C 删除**（改为启动期抛 `std::runtime_error`）。本条是 2026-10-17 当天失效的。
 *
 * ✅ **仍然成立的一条**：不该把 runtime.lua 键混进 diagnostics 的**回显语义**（那张表按"诊断
 * 门"组织，画质系数不是）⟹ 要扩的是**规则表 + 前缀过滤**，不是把键塞进 diagnostics 回显行。
 * ⚠ 另有一条**真障碍**：`Ctx` 只吃 diagnostics / shadow / runtime 三份配置，**看不见
 * scene.lua** ⟹ 「`clip_mode` × `aa`」这类**跨文件**矛盾今天结构上就判不了。这是 lint 的
 * 真实盲区、不是借口——`clip_mode` 只会是第一个撞上来的（补 scene 配置进 `Ctx` 是 S2 的一步）。
 * 键轨迹在块入口**无条件**记全七枚键（覆盖率护栏输入，同 shadow applyTuningBlock 口径）。
 * 键轨迹在块入口**无条件**记全七枚键（覆盖率护栏输入，同 shadow applyTuningBlock 口径）。
 */
static void readSsrBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("ssr.enabled");
	trace.read.emplace_back("ssr.max_distance_radii");
	trace.read.emplace_back("ssr.thickness_px");
	trace.read.emplace_back("ssr.bias_px");
	trace.read.emplace_back("ssr.rough_full");
	trace.read.emplace_back("ssr.rough_cutoff");
	trace.read.emplace_back("ssr.blur_scale");
	const LuaTable ssr = root.getTable("ssr");
	if (!ssr.valid())
		return;
	readBoolKey(ssr, "enabled", cfg.ssrEnabled);
	// 6 枚调参 = 每帧量（键名 ↔ scene data 分量的映射唯一落点 = fillSsrParams）
	readFloatKey(ssr, "max_distance_radii", cfg.ssr.maxDistanceRadii);
	readFloatKey(ssr, "thickness_px", cfg.ssr.thicknessPx);
	readFloatKey(ssr, "bias_px", cfg.ssr.biasPx);
	readFloatKey(ssr, "rough_full", cfg.ssr.roughFull);
	readFloatKey(ssr, "rough_cutoff", cfg.ssr.roughCutoff);
	// 批 15.3B：模糊半径系数（@723792.z，ssr_apply 消费）。0 = 合法消融档（纯双线性上采样），
	// 同上面两枚 px 系数一条纪律：不 clamp 不 warn（readSsrBlock 头注释的理由逐字适用）。
	readFloatKey(ssr, "blur_scale", cfg.ssr.blurScale);
}

/**
 * `wet` 嵌套块解析（批 15.2 子步 A 参数面）：6 枚调制系数/空间变化参数，**没有**创建期
 * 开关（湿面调制不是独立 pass，是 deferred_geometry 的 G-buffer 调制，不改图形态；`strength = 0`
 * 就是它的门关档）。缺块 / 缺键 = 保持结构体默认（`WetTuning` 成员初始化值 =
 * **全项目唯一真相源**，shader 侧零 fallback）。形态先例 = readSsrBlock（嵌套块 +
 * readFloatKey，无扁平键双读兼容——两个真相源是本项目反复登记的反模式）。
 *
 * ## 🔴 shader 侧不变式 `rough_lo < rough_hi`，配置层**刻意不校验**（判断同 readSsrBlock）
 *
 * 1. **校验会堵死消融**：`strength = 0` 是合法消融档（因果泄漏恒等式的门关档），配置层
 *    把它当非法值拒了/钳了 = 为了让判据过而改判据，只是改在配置层，更难查。
 * 2. **配置层校验管不住真正的写入方**：不变式语义住在 shader（15.2B 接线后违反的失效
 *    形态由 shader 定义），将来 RPC / imgui 接进来就是绕过配置层的路径 ⟹ 只在配置层
 *    校验 = 给人"已经防住"的错觉（第二真相源）。
 *
 * ⟹ 本函数**原样透传**，一条 warn 都不发（warn 会在每次跑消融档时刷屏，教人不信任日志）。
 * 不变式的权威措辞在 `WetTuning` 字段注释。gate_lint 不挂号的理由与 ssr 块完全同款
 * （runtime.lua 键不在 gate_lint 管辖的两张回显表里，→ readSsrBlock 末段）。
 * 键轨迹在块入口**无条件**记全六枚调参键（覆盖率护栏输入，同 shadow applyTuningBlock 口径）。
 */
static void readWetBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("wet.strength");
	trace.read.emplace_back("wet.dark");
	trace.read.emplace_back("wet.rough_lo");
	trace.read.emplace_back("wet.rough_hi");
	trace.read.emplace_back("wet.ripple_amp");
	trace.read.emplace_back("wet.puddle_freq_radii");
	const LuaTable wet = root.getTable("wet");
	if (!wet.valid())
		return;
	// 6 枚调参 = 每帧量（键名 ↔ scene data 分量的映射唯一落点 = fillWetParams）
	readFloatKey(wet, "strength", cfg.wet.strength);
	readFloatKey(wet, "dark", cfg.wet.dark);
	readFloatKey(wet, "rough_lo", cfg.wet.roughLo);
	readFloatKey(wet, "rough_hi", cfg.wet.roughHi);
	readFloatKey(wet, "ripple_amp", cfg.wet.rippleAmp);
	readFloatKey(wet, "puddle_freq_radii", cfg.wet.puddleFreqRadii);
}

/**
 * 读一个可选的三分量数字表键（`{ a, b, c }` 形态）。
 *
 * 前向声明：`readWaterBlock` 用到本函数，定义在本文件稍后（`readCoordinateBlock` 之前）；
 * 声明与定义逐字同签名，避免为了一个 8 行 helper 把两个配置块上下挪动。
 * @param block 嵌套块表（调用方保证为表）
 * @param key   键名
 * @param dst   三分量目标（逐分量独立可选：给了几个写几个）
 */
static void readDouble3Key(const LuaTable& block, const char* key, std::array<double, 3>& dst);

/**
 * `water` 嵌套块解析（水面 v0，2026-12-09 拍板）：一枚**创建期**门 `enabled` + 一组
 * **每帧**参数（水位/波纹/折射/吸收/浅深色/泡沫）。缺块 / 缺键 = 保持 `WaterTuning`
 * 成员默认（默认值唯一真相源 = 结构体成员初始化器，shader 侧无 fallback）。
 *
 * 形态先例 = readWetBlock（嵌套块 + readBoolKey/readFloatKey/readDouble3Key，无扁平键
 * 双读兼容——两个真相源是本项目反复登记的反模式）。键轨迹在块入口**无条件**记全 15 枚，
 * 块内拼错的键由 lintUnknownRuntimeKeys 出 warn。
 *
 * 值域**不在配置层校验**：`refraction = 0` / `foam_strength = 0` 是合法消融档，
 * 与 readSsrBlock / readWetBlock 同一条纪律（配置层拦不住 RPC/直调，权威判点在消费点）。
 * @param root runtime.lua 顶层表
 * @param cfg 写入目标（缺块/缺键时原样保留默认）
 * @param trace 键轨迹
 */
static void readWaterBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("water.enabled");
	trace.read.emplace_back("water.level");
	trace.read.emplace_back("water.wave_scale");
	trace.read.emplace_back("water.wave_speed");
	trace.read.emplace_back("water.normal_strength");
	trace.read.emplace_back("water.refraction");
	trace.read.emplace_back("water.absorption_distance");
	trace.read.emplace_back("water.absorption_color");
	trace.read.emplace_back("water.shallow_color");
	trace.read.emplace_back("water.deep_color");
	trace.read.emplace_back("water.reflection_color");
	trace.read.emplace_back("water.roughness");
	trace.read.emplace_back("water.reflection_gain");
	trace.read.emplace_back("water.f0");
	trace.read.emplace_back("water.depth_scale");
	trace.read.emplace_back("water.foam_depth");
	trace.read.emplace_back("water.foam_strength");
	trace.read.emplace_back("water.mask_feather");
	trace.read.emplace_back("water.mask_shapes");
	const LuaTable water = root.getTable("water");
	if (!water.valid())
		return;
	readBoolKey(water, "enabled", cfg.water.enabled);
	readFloatKey(water, "level", cfg.water.level);
	readFloatKey(water, "wave_scale", cfg.water.waveScale);
	readFloatKey(water, "wave_speed", cfg.water.waveSpeed);
	readFloatKey(water, "normal_strength", cfg.water.normalStrength);
	readFloatKey(water, "refraction", cfg.water.refraction);
	readFloatKey(water, "absorption_distance", cfg.water.absorptionDistance);
	readDouble3Key(water, "absorption_color", cfg.water.absorptionColor);
	readDouble3Key(water, "shallow_color", cfg.water.shallowColor);
	readDouble3Key(water, "deep_color", cfg.water.deepColor);
	readDouble3Key(water, "reflection_color", cfg.water.reflectionColor);
	readFloatKey(water, "roughness", cfg.water.roughness);
	readFloatKey(water, "reflection_gain", cfg.water.reflectionGain);
	readFloatKey(water, "f0", cfg.water.f0);
	readFloatKey(water, "depth_scale", cfg.water.depthScale);
	readFloatKey(water, "foam_depth", cfg.water.foamDepth);
	readFloatKey(water, "foam_strength", cfg.water.foamStrength);
	readFloatKey(water, "mask_feather", cfg.water.maskFeather);
	// 水体掩码形状数组（E2）：逐项 { ax, az, bx, bz, radius } 可选字段；超过容量 = warn
	// （多出来的形状会被静默丢掉 = 水面边界错，必须出声）。
	const LuaTable shapes = water.getTable("mask_shapes");
	if (shapes.valid() && shapes.size() > cfg.water.maskShapes.size()) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("runtime: water.mask_shapes 有 {} 项，超过容量 {}；多出的被忽略",
				shapes.size(), cfg.water.maskShapes.size());
	}
	for (size_t i = 0; i < cfg.water.maskShapes.size() && i < shapes.size(); ++i) {
		const LuaTable shape = shapes.getTable(static_cast<int>(i));
		if (!shape.valid())
			continue;
		WaterMaskShape& dst = cfg.water.maskShapes[i];
		readFloatKey(shape, "ax", dst.ax);
		readFloatKey(shape, "az", dst.az);
		readFloatKey(shape, "bx", dst.bx);
		readFloatKey(shape, "bz", dst.bz);
		readFloatKey(shape, "radius", dst.radius);
	}
}

/**
 * `bloom` 嵌套块解析（HDR bloom 后处理链，P2-H3/G1）：一枚**创建期**门 `enabled` + 四枚
 * 每帧参数（阈值/过渡半宽/强度/半径）。缺块 / 缺键 = 保持 `BloomTuning` 成员默认
 * （默认值唯一真相源 = 结构体成员初始化器，shader 侧无 fallback）。
 *
 * 形态先例 = readWaterBlock（嵌套块 + readBoolKey/readFloatKey，无扁平键双读兼容）。
 * 键轨迹在块入口**无条件**记全五枚，块内拼错的键由 lintUnknownRuntimeKeys 出 warn。
 *
 * 值域**不在配置层校验**：`knee = 0`（硬阈值）/ `intensity = 0`（精确旁路）/ `threshold <= 0`
 * （全过）都是合法档，与 readSsrBlock / readWaterBlock 同一条纪律（配置层拦不住 RPC/直调，
 * 权威判点在消费点）。`radiusPx` 的 sigma clamp 在 shader/节点体口径里（`BloomTuning` 注释）。
 * @param root runtime.lua 顶层表
 * @param cfg 写入目标（缺块/缺键时原样保留默认）
 * @param trace 键轨迹
 */
static void readBloomBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("bloom.enabled");
	trace.read.emplace_back("bloom.threshold");
	trace.read.emplace_back("bloom.knee");
	trace.read.emplace_back("bloom.intensity");
	trace.read.emplace_back("bloom.radius_px");
	const LuaTable bloom = root.getTable("bloom");
	if (!bloom.valid())
		return;
	readBoolKey(bloom, "enabled", cfg.bloom.enabled);
	readFloatKey(bloom, "threshold", cfg.bloom.threshold);
	readFloatKey(bloom, "knee", cfg.bloom.knee);
	readFloatKey(bloom, "intensity", cfg.bloom.intensity);
	readFloatKey(bloom, "radius_px", cfg.bloom.radiusPx);
}

/**
 * `vfx` 嵌套块解析（VFX 粒子特效，P2 图形侧）：首版只有一枚**创建期**门 `enabled`。
 * 缺块 / 缺键 = 保持 `VfxTuning` 成员默认（默认值唯一真相源 = 结构体成员初始化器）。
 *
 * 形态先例 = readWaterBlock / readBloomBlock（嵌套块，无扁平键双读兼容）。类型错误
 * **fail-fast**（返回错误消息，调用方拒启动）：门写错类型被静默当缺键，等于「以为开了
 * 其实没开」而日志零行——meshlet 块 readStrictBoolKey 注释里那条实测纪律同样适用。
 * 块内拼错的键由 lintUnknownRuntimeKeys 出 warn（键表已登记 `vfx.enabled` ⟹ 下钻一层）。
 * @param root runtime.lua 顶层表
 * @param cfg 写入目标（缺块/缺键时原样保留默认）
 * @param trace 键轨迹
 * @param path 配置路径（错误消息用）
 * @return nullopt = 缺键或类型正确；有值 = 错误消息（调用方 fail-fast）
 */
static std::optional<std::string> readVfxBlock(const LuaTable& root, RuntimeConfig& cfg,
	RuntimeKeyTrace& trace, std::string_view path) {
	trace.read.emplace_back("vfx.enabled");
	const LuaTable vfx = root.getTable("vfx");
	if (!vfx.valid())
		return std::nullopt;
	const LuaValue value = vfx["enabled"];
	const LuaType type = value.get_type();
	if (type == LuaType::Nil)
		return std::nullopt;  // 缺键 = 出厂默认（门关）
	if (type != LuaType::Boolean)
		return fmt::format("runtime config ({}): vfx.enabled must be a boolean, got {}",
			path, luaTypeName(type));
	cfg.vfx.enabled = value.asBool().value_or(false);
	return std::nullopt;
}

/**
 * `coordinate` 嵌套块解析（相对坐标计划批 3：原点 rebase 门）。只有一枚布尔
 * `rebase`，缺块 / 缺键 = 保持结构体默认（**`coordinateRebase = true` = 门开**，2026-10-26
 * 随批 5 的两条图像判据转绿而翻；门关 = 显式写 `rebase = false`）。形态先例 = readFsrBlock
 * （嵌套块 + readBoolKey，无扁平键双读兼容——两个真相源是本项目反复登记的反模式）。
 *
 * 🔴 与 ssr/wet 的**每帧调参块**不同，本块只有一枚**创建期**门：它不搬系数，
 * 门经 main 启动期 emplace 进 `RenderOrigin` ctx，运行期由 projectionSystem 每帧写
 * position（门关 = 恒 0；门开 = 相机位置 snap 到级联纹素粒度，批 5 第 1 刀）。
 * 配置层**不拦** true（拦了 = 「写了 true 什么都不知道」的静默形态；交给
 * system 点名本键的响亮失败——粒度 NaN 才抛，tests 钉住那条）。
 * 键轨迹在块入口**无条件**记一枚键（覆盖率护栏输入，同 shadow applyTuningBlock 口径）。
 * @param root runtime.lua 顶层表
 * @param cfg 写入目标（缺块/缺键时原样保留默认）
 * @param trace 键轨迹
 */
static void readCoordinateBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("coordinate.rebase");
	const LuaTable coordinate = root.getTable("coordinate");
	if (!coordinate.valid())
		return;
	readBoolKey(coordinate, "rebase", cfg.coordinateRebase);
}

/**
 * 读一个可选的三分量数字表键（`{ a, b, c }` 形态，同 headless_size/win_size 的表读法）；
 * 缺键/缺分量 = 保持默认（不回落别的数——默认值真相源在成员初始化）。
 * @param block 嵌套块表（调用方保证为表）
 * @param key   键名
 * @param dst   三分量目标（逐分量独立可选：给了几个写几个——与 size 的 [1][2] 同形）
 */
static void readDouble3Key(const LuaTable& block, const char* key, std::array<double, 3>& dst) {
	const LuaTable t = block.getTable(key);
	if (!t.valid())
		return;
	for (size_t i = 0; i < dst.size(); ++i) {
		std::optional<double> v = t[static_cast<int>(i)].asDouble();  // lua 下标从 0 起
		if (v)
			dst[i] = *v;
	}
}

/**
 * 读一个可选的三分量非负整数表键（`res = { 8, 4, 8 }` 形态，同 readDouble3Key 的读法）。
 * 值域（每维 ≥ 2）刻意**不在配置层校验**——理由同 readWetBlock：配置层拦了消融/调试形态、
 * 又管不住 RPC/直调的写入方，权威校验在唯一消费点 `RtgiBake::run`（非法 = Error 出声）。
 */
static void readUInt3Key(const LuaTable& block, const char* key, std::array<uint32_t, 3>& dst) {
	const LuaTable t = block.getTable(key);
	if (!t.valid())
		return;
	for (size_t i = 0; i < dst.size(); ++i) {
		std::optional<uint32_t> v = t[static_cast<int>(i)].asUint32();
		if (v)
			dst[i] = *v;
	}
}

/**
 * `animation` 嵌套块解析（骨骼动画 B1b/B2）：四枚**创建期**量（`enabled` 总门 + B2 的
 * `clip`/`speed`/`frame_driven`/`frame_seconds`），缺省保持 RuntimeConfig 成员默认。
 * 形态先例 = readCoordinateBlock（嵌套块 + readBoolKey/readFloatKey，无扁平键双读兼容）。
 * 键轨迹在块入口**无条件记全五枚**（覆盖率护栏输入，同 shadow applyTuningBlock 口径）；
 * `animation.` 前缀已在键表登记 ⟹ 块内拼错的键由 lintUnknownRuntimeKeys 出 warn。
 * @param root runtime.lua 顶层表
 * @param cfg 写入目标（缺块/缺键时原样保留结构体默认）
 * @param trace 键轨迹
 */
static void readAnimationBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("animation.enabled");
	trace.read.emplace_back("animation.clip");
	trace.read.emplace_back("animation.speed");
	trace.read.emplace_back("animation.frame_driven");
	trace.read.emplace_back("animation.frame_seconds");
	const LuaTable animation = root.getTable("animation");
	if (!animation.valid())
		return;
	readBoolKey(animation, "enabled", cfg.animationEnabled);
	readBoolKey(animation, "frame_driven", cfg.animationFrameDriven);
	readFloatKey(animation, "speed", cfg.animationSpeed);
	readFloatKey(animation, "frame_seconds", cfg.animationFrameSeconds);
	// 字符串键与 readBoolKey/readFloatKey 同边界：类型不匹配 = nullopt = 保持默认，
	// 不报错、不吞掉别的键（"字符串键不吞"由 tests/test_scene_config.cppm 钉住）。
	if (std::optional<std::string> clip = animation["clip"].asString())
		cfg.animationClip = *clip;
}

/**
 * `velocity` 嵌套块（D 批收尾）：仅一枚创建期布尔门 `object_motion`。
 * 🔴 语义从「缺键 = false」改成「缺键 = 由 aa 蕴含」：本函数只负责**显式值**，并把
 * 「键是否真是 boolean」带出去给 `deriveVelocityObjectMotion`；返回值 true = 配置说了算，
 * false = 交给 aa 推导（缺块/缺键/类型不匹配三者等价，与 readBoolKey 的既有边界一致）。
 * 用 `get_type()` 而不是 `asBool().has_value()` 之外的手段判在场：`nil`/字符串/数字都不可当
 * 「显式 false」，否则 A/B 臂里一个笔误就会静默关掉物体速度而日志仍显示「配置」来源。
 * 键表已登记 `velocity.object_motion` ⟹ 块内拼错的键由 lintUnknownRuntimeKeys 出 warn。
 * @return 是否由配置显式指定（true = 用 cfg.velocityObjectMotion 的值，不再推导）
 */
static bool readVelocityBlock(const LuaTable& root, RuntimeConfig& cfg, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("velocity.object_motion");
	const LuaTable velocity = root.getTable("velocity");
	if (!velocity.valid())
		return false;
	const LuaValue raw = velocity["object_motion"];
	if (raw.get_type() != LuaType::Boolean)
		return false;
	cfg.velocityObjectMotion = raw.asBool().value_or(false);
	return true;
}

/**
 * 解析 `rtgi.specular` 子表（C2c 镜面探针参数）：缺块/缺键 = 保持 RuntimeConfig 成员默认；
 * 合法域由 `specularParamsIssue` 在唯一消费点拒启动并点名（本函数不 clamp）。
 */
static void readRtgiSpecularBlock(const LuaTable& rtgi, RuntimeConfig& cfg) {
	const LuaTable spec = rtgi.getTable("specular");
	if (!spec.valid())
		return;
	readBoolKey(spec, "enabled", cfg.rtgiSpecularEnabled);
	if (std::optional<uint32_t> v = spec["face_size"].asUint32(); v)
		cfg.rtgiSpecularFaceSize = *v;
	if (std::optional<uint32_t> v = spec["mips"].asUint32(); v)
		cfg.rtgiSpecularMipCount = *v;
	if (std::optional<uint32_t> v = spec["rays_per_texel"].asUint32(); v)
		cfg.rtgiSpecularRaysPerTexel = *v;
	if (std::optional<uint32_t> v = spec["prefilter_samples"].asUint32(); v)
		cfg.rtgiSpecularPrefilterSamples = *v;
}

/**
 * `rtgi` 嵌套块解析：刀 5 的 `grid` 子表（SH9 探针网格参数，缺子表 = 保持成员默认）
 * 与各功能门。RTGI 设备能力自「砍旧退化链」起是**硬前置**（无配置门、无退化档）：
 * 设备构造无条件请求三条 RT 扩展，能力不齐由 `features.cppm` 的 `rtgiSupported` 在
 * `DeviceContext` 构造期硬失败（配置层也判不了——那时物理设备还没选）。
 *
 * 与 coordinate 块同族（创建期门、不搬每帧系数），与 ssr/wet 的每帧调参块不同。
 * 键轨迹在块入口**无条件**记全部键（枚数不在这里抄：本函数开头那份 `trace.read` 名单就是真相源，
 * 抄一次漂一次）。覆盖率护栏输入，同 shadow applyTuningBlock 口径；
 * `rtgi.grid` 表名一条 = present 采集会记它，键表必须有它——**表形态块的键口径由本键确立**：
 * 表名一条 + `表.子键` 各一条）。
 * @param root runtime.lua 顶层表
 * @param cfg 写入目标（缺块/缺键时原样保留默认）
 * @param trace 键轨迹
 */
static std::optional<std::string> readRtgiBlock(const LuaTable& root, RuntimeConfig& cfg,
	RuntimeKeyTrace& trace) {
	trace.read.emplace_back("rtgi.reference");  // GT 门（刀 6-A），键表必须有它（否则未知键 lint 反向误报）
	trace.read.emplace_back("rtgi.direct_gt");  // debug-only 门（2AFC 真 GT 渲染），键表必须有它
	trace.read.emplace_back("rtgi.grid");  // 表名一条：present 采集会记它，键表必须有它
	trace.read.emplace_back("rtgi.grid.aabb_min");
	trace.read.emplace_back("rtgi.grid.aabb_max");
	trace.read.emplace_back("rtgi.grid.res");
	trace.read.emplace_back("rtgi.grid.rays_per_probe");
	trace.read.emplace_back("rtgi.grid.iterations");
	trace.read.emplace_back("rtgi.specular");  // C2c 镜面探针子表（表名一条 + 子键各一条）
	trace.read.emplace_back("rtgi.specular.enabled");
	trace.read.emplace_back("rtgi.specular.face_size");
	trace.read.emplace_back("rtgi.specular.mips");
	trace.read.emplace_back("rtgi.specular.rays_per_texel");
	trace.read.emplace_back("rtgi.specular.prefilter_samples");
	trace.read.emplace_back("rtgi.debug_emit_rgb_cycle");  // 验证通道（刀 5b），键表必须有它
	trace.read.emplace_back("rtgi.emissive_bake");  // 自发光发射面烘焙探针场门，键表必须有它
	trace.read.emplace_back("rtgi.emissive_scale");  // 自发光全局倍率
	trace.read.emplace_back("rtgi.emissive_range");  // 自发光烘焙可选范围（米，0 = 不截断）
	trace.read.emplace_back("rtgi.surface_probes");  // 表面探针播种门（阶段 1，只播种不消费），键表必须有它
	trace.read.emplace_back("rtgi.surface_probes_consume");  // 表面探针消费门（阶段 3），键表必须有它
	trace.read.emplace_back("rtgi.realtime");  // 实时链 trace 门（compute pass 档第三刀），键表必须有它
	trace.read.emplace_back("rtgi.dynamic_tlas");  // 逐帧 refit TLAS 门（拍板 ⑥ 的一小步），键表必须有它
	trace.read.emplace_back("rtgi.restir_candidates");  // ReSTIR GI 第 1 段门（restir_init + restir_resolve），键表必须有它
	trace.read.emplace_back("rtgi.restir_spatial");  // ReSTIR 第 3 段门（restir_spatial pass），键表必须有它
	trace.read.emplace_back("rtgi.restir_spatial_samples");  // spatial 邻居样本数（默认 2 = 规格 §5.2），键表必须有它
	trace.read.emplace_back("rtgi.restir_spatial_radius");  // spatial 邻居半径（默认 32 = 规格 §5.2），键表必须有它
	trace.read.emplace_back("rtgi.restir_history");  // ReSTIR 时域窗长（push 进 temporal），键表必须有它
	// `rtgi.boiling_filter` / `rtgi.boiling_filter_strength` 已删除（2026-11-13），键表同步移除。
	trace.read.emplace_back("rtgi.denoise_shape");  // denoise 形状去噪尾门（两条恒等 pass），键表必须有它
	trace.read.emplace_back("rtgi.denoise_split_tail");  // 自研尾分通道档门（P2a：三出 + 矩搬家），键表必须有它
	trace.read.emplace_back("rtgi.di");  // ReSTIR DI 门（Stage 2 = 独立灯 buffer），键表必须有它
	trace.read.emplace_back("rtgi.di_pairwise");  // DI spatial 的 pairwise MIS 档（非默认 mode）
	trace.read.emplace_back("rtgi.di_raytraced");  // DI temporal+spatial 的 ray-traced 档（非默认 mode）
	// `rtgi.di_visibility_shortcut` 键已删除（2026-11-13）：可见性复用/写回整套下线，
	// final 每帧无条件追一根（判决 = scope cut，规格 §9 第 31 行）。
	const LuaTable rtgi = root.getTable("rtgi");
	if (!rtgi.valid())
		return std::nullopt;
	// GT 参考路径追踪的门（刀 6-A）：嵌在 RTGI 硬前置之内（RT pipeline 依赖
	// acceleration_structure），单独一枚门的理由 → runtime_config.cppm `rtgiReference` 声明处。
	readBoolKey(rtgi, "reference", cfg.rtgiReference);
	// 🔴 debug-only 门（2AFC 真 GT 渲染）：开 = light.frag 的 GI 项采屏幕空间逐像素直接辐照度
	// （`/gt-direct` 产出）。语义与"为什么不做静默回落"→ runtime_config.cppm `rtgiDirectGt` 声明处。
	readBoolKey(rtgi, "direct_gt", cfg.rtgiDirectGt);
	// 🔴 验证通道（刀 5b）：开 = 发射色无视资产、按 instanceIndex%3 循环成红/绿/蓝。
	// 用途与"为什么默认关"的全文 → runtime_config.cppm `rtgiGridDebugEmitRgbCycle` 声明处。
	readBoolKey(rtgi, "debug_emit_rgb_cycle", cfg.rtgiGridDebugEmitRgbCycle);
	// P2 自发光发射面烘焙进独立 SH9 探针场（默认 false）：语义/蕴含 → RuntimeConfig::rtgiEmissiveBake。
	readBoolKey(rtgi, "emissive_bake", cfg.rtgiEmissiveBake);
	readFloatKey(rtgi, "emissive_scale", cfg.rtgiEmissiveScale);
	readFloatKey(rtgi, "emissive_range", cfg.rtgiEmissiveRange);
	// 表面探针播种门（阶段 1）：开 = 启动期多跑一条播种 pass 落 rtgi_surface_probes.bin。
	// 语义与"为什么独立成门 / 门关连对象都不构造"→ runtime_config.cppm `rtgiSurfaceProbes` 声明处。
	readBoolKey(rtgi, "surface_probes", cfg.rtgiSurfaceProbes);
	// 表面探针消费门（阶段 3）：开 = GI 项改从表面探针查找求值。语义与"为什么 consume 无
	// surface_probes = 启动期硬失败（不静默回落）"→ runtime_config.cppm `rtgiSurfaceProbesConsume` 声明处。
	readBoolKey(rtgi, "surface_probes_consume", cfg.rtgiSurfaceProbesConsume);
	// 动态 GI 门：开 = ReSTIR 生产段 + 共享去噪尾落图。语义与"为什么失败即抛、
	// 不静默回落"→ runtime_config.cppm `rtgiRealtime` 声明处。
	readBoolKey(rtgi, "realtime", cfg.rtgiRealtime);
	// 逐帧 refit TLAS 门（拍板 ⑥ 的一小步）：默认 false。语义与"为什么蕴含 enabled && realtime
	// 且失败即抛、不静默回落"→ runtime_config.cppm `rtgiDynamicTlas` 声明处。
	readBoolKey(rtgi, "dynamic_tlas", cfg.rtgiDynamicTlas);
	// ReSTIR 初始候选数 K：默认 4。缺键/非整数 = 保持成员默认（逐字同上面 `rays_per_probe`
	// 那条 inline `asUint32()` 形态，本文件没有通用的 readUintKey，不为一个键新造一份）。
	// 🔴 这里**不校验合法域**（1..8 的权威判点在唯一消费点 `RtgiRestirInit`，配置层拦不住
	// RPC/直调那条路，只校验一层 = 假防线）。全文 → `RuntimeConfig::rtgiRestirCandidates` 声明处。
	if (std::optional<uint32_t> k = rtgi["restir_candidates"].asUint32(); k)
		cfg.rtgiRestirCandidates = *k;
	// ReSTIR 第 3 段（同帧空间重采样）门：默认 false。为什么必须与 `restir` 分家（用户实测
	// 满屏黄色大斑块 = 开 restir 被动拿到了 spatial）→ runtime_config.cppm `rtgiRestirSpatial`
	// 声明处。蕴含判点在图侧 computeFeatureActivation。
	readBoolKey(rtgi, "restir_spatial", cfg.rtgiRestirSpatial);
	// spatial 的**邻居图案**两枚（样本数 + 半径）：默认 **2 / 32** = 规格 §5.2 的
	// 空间复用组，不是本仓调出来的数。
	// 缺键/类型错 = 保持成员默认（逐字同上面 `restir_candidates` 那条 inline `asUint32()` 形态，
	// 以及下面 `restir_history` 那条）。
	// 🔴 这里**不校验合法域**（samples 的 1..8 与 radius 的 >0 且有限，权威判点在唯一消费点
	// `RtgiRestirSpatial`；配置层拦不住 RPC/直调那条路，只校验一层 = 假防线）。
	// ⚠ 旧的整数 3×3 档**不能**用 `8 / 1` 配回来（归一化表乘 1 会把全部偏移截成 0），
	// 语义与实测读数 → runtime_config.cppm 那两条声明处。
	if (std::optional<uint32_t> n = rtgi["restir_spatial_samples"].asUint32(); n)
		cfg.rtgiRestirSpatialSamples = *n;
	readFloatKey(rtgi, "restir_spatial_radius", cfg.rtgiRestirSpatialRadius);
	// ReSTIR 时域窗长：默认 8（= 规格 §5.2 的 `maxHistoryLength`；0 = k4n 运动对照臂）。缺键/非整数 = 保持成员默认
	// （逐字同上面 restir_candidates 那条 inline `asUint32()` 形态，本文件没有通用 readUintKey）。
	// 🔴 这里**不校验合法域**（0..20 的权威判点在唯一消费点 RtgiRestirTemporal）。
	// ⚠ shader 侧那个 `kMaxHistoryLength` 常量已删 ⟹ 本字段是唯一真相源，走 push 进 shader。
	if (std::optional<uint32_t> hw = rtgi["restir_history"].asUint32(); hw)
		cfg.rtgiRestirHistory = *hw;
	// `rtgi.boiling_filter` / `rtgi.boiling_filter_strength` 已删除（2026-11-13）：沸腾过滤不在
	// 公开论文里，整条机制下线（判决 = scope cut，规格 §9 第 30 行）。键若还留在 lua 里，
	// `gate_lint` 的未知键 lint 会报出来（`trace.read` 不再登记它，`runtimeConfigKnownKeys()`
	// 也没有它）。
	// denoise 形状去噪尾门：默认 false。图侧两条恒等 pass 与蕴含判点已接好（`rtgi.denoise_shape`
	// 而 `restir` 关 = `computeFeatureActivation` 拒启动），本处只解析。
	// 语义与"为什么承载形状而不是厂商去噪库 / 为什么蕴含 restir / 门关为什么逐位不变"→
	// runtime_config.cppm `rtgiDenoiseShape` 声明处。
	readBoolKey(rtgi, "denoise_shape", cfg.rtgiDenoiseShape);
	// 自研尾分通道档（P2a）：默认 false。蕴含 restir + denoise_shape，
	// 判点在装配前置（`main_gi.cppm` 拒启动）。语义 → runtime_config.cppm `rtgiDenoiseSplitTail`。
	readBoolKey(rtgi, "denoise_split_tail", cfg.rtgiDenoiseSplitTail);
	// ReSTIR DI 门（独立灯 buffer 的分配/每帧更新 + 四条 pass + light.frag binding 57 消费）。
	// 默认 false；不蕴含 restir / denoise。语义 → runtime_config.cppm `rtgiDi` 声明处。
	readBoolKey(rtgi, "di", cfg.rtgiDi);
	// DI 的**非默认档**（默认 false = 规格默认 mode；语义 → runtime_config.cppm）。
	readBoolKey(rtgi, "di_pairwise", cfg.rtgiDiPairwise);
	// DI 的 ray-traced 非默认档（默认 false = Basic；只选 mode，不蕴含 rtgi.di）。
	// 互斥/蕴含判点在 rtgi_di 装配层（那里才同时握有烘焙事实与两个 mode 的生效值）。
	readBoolKey(rtgi, "di_raytraced", cfg.rtgiDiRaytraced);
	// `rtgi.di_visibility_shortcut` 已删除（2026-11-13）：final 不再有 visibility shortcut
	// 的消费面（可见性复用整套下线）。键若还留在 lua 里，`gate_lint` 的未知键 lint 会报出来。
	// rtgi.grid（刀 5，决定 F）：网格参数进配置、不进数据档；缺块/缺键 = 保持成员默认。
	// 🔴 默认值唯一真相源 = RuntimeConfig 成员初始化（本函数不写 fallback 常量）。
	const LuaTable grid = rtgi.getTable("grid");
	if (grid.valid()) {
		const bool minPresent = grid["aabb_min"].get_type() != LuaType::Nil;
		const bool maxPresent = grid["aabb_max"].get_type() != LuaType::Nil;
		if (minPresent != maxPresent)
			return std::string{"rtgi.grid 的 aabb_min/aabb_max 必须成对出现（只写其中一枚 = "
			                   "配置错误，不静默回落；两者都不写则由模型资产 AABB 自动推导）"};
		cfg.rtgiGridAabbMinPresent = minPresent;
		cfg.rtgiGridAabbMaxPresent = maxPresent;
		readDouble3Key(grid, "aabb_min", cfg.rtgiGridAabbMin);
		readDouble3Key(grid, "aabb_max", cfg.rtgiGridAabbMax);
		readUInt3Key(grid, "res", cfg.rtgiGridRes);
		if (std::optional<uint32_t> rays = grid["rays_per_probe"].asUint32(); rays && *rays > 0u)
			cfg.rtgiGridRaysPerProbe = *rays;
		// 多弹射修正轮数：缺键/负值/小数 = 保持默认 0（`asUint32` 自己拒脏值）。**不在这里 clamp**
		// 上界：> kMaxGridFieldIterations 由烘焙输入校验硬失败并点名（静默截断 = 配置写了 4 却按 3
		// 跑，读数"看起来收敛"而配置从未生效）。
		if (std::optional<uint32_t> iterations = grid["iterations"].asUint32(); iterations)
			cfg.rtgiGridFieldIterations = *iterations;
	}
	readRtgiSpecularBlock(rtgi, cfg);
	return std::nullopt;
}

/**
 * 速度场门的**唯一派生点**（债-129 S2.5-C 撤并 `velocity_field` 键之后的形态；B2 起点扩成多消费者）。
 *
 * `velocityField` 是纯派生件，消费者位集见 `VelocityConsumer`：
 *   ① `aa = "fsr"` —— FSR 的 motionVectors 输入就是那张图；
 *   ② `rtgi.denoise_shape = true` —— 自研去噪尾的 temporal 要真 MV 重投影历史。它不经过 FSR、
 *      不做升频，所以 `aa=off` / `aa=taa` 下也要有这张图；
 *   ③ `gi_producer = "ssgi"` —— SSGI 时域重投影要真 MV（V16：`aa=off` + SSGI 也自动拉起
 *      velocity）。注意只有显式 `"ssgi"` 走这一位；`"auto"` 派生的是 realtime/baked，不吃这枚位。
 * 派生式本身在 `runtime_config.cppm::velocityConsumers`（纯函数，8 组组合有单测）；
 * 本函数只负责把配置读成三个 bool。
 *
 * 🔴 必须在**所有**键解析完之后调用一次：`aa` 与 `rtgi.denoise_shape` 分属两个解析段，任何一个
 * 提前置点都会让另一个来源失效——症状不是报错，而是去噪器的 motion 静默退回假 0（运动机位
 * 拖影）/ FSR 拿不到速度场（vendor 每帧 reset）。调用点只有 `loadRuntimeConfig` 一处。
 * @param cfg 解析完成的配置（只写 `velocityField` 一个字段）
 */
static void deriveVelocityField(RuntimeConfig& cfg) {
	cfg.velocityField = velocityConsumers(cfg.aaWantsFsr(), cfg.rtgiDenoiseShape,
		cfg.giProducer == "ssgi") != 0u;
}

/** 生产/选路字符串解析器定义（声明见主接口；runtime.lua 与 profile 覆盖共用单源）。 */
std::expected<std::string, Error> parseAoProducer(std::string_view name) {
	if (name == "ray" || name == "gtao")
		return std::string{name};
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("ao_producer must be \"ray\" or \"gtao\", got \"{}\"", name)});
}

std::expected<std::string, Error> parseGiProducer(std::string_view name) {
	if (name == "auto" || name == "baked" || name == "realtime" || name == "ssgi")
		return std::string{name};
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("gi_producer must be \"auto\", \"baked\", \"realtime\" or \"ssgi\", got \"{}\"",
			name)});
}

std::expected<std::string, Error> parseDiProducer(std::string_view name) {
	if (name == "auto" || name == "raster" || name == "restir")
		return std::string{name};
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("di_producer must be \"auto\", \"raster\" or \"restir\", got \"{}\"", name)});
}

void refreshRuntimeDerivedFields(RuntimeConfig& cfg) { deriveVelocityField(cfg); }

/**
 * D 批收尾：`velocity.object_motion` 未显式配置时的唯一派生点（先例 = deriveVelocityField 的
 * aa 蕴含形态，但这里配置显式值赢）。
 *
 * 为什么默认跟 aa 走：`aa="fsr"` 是唯一「缺物体速度就会拖尾」的模式，它已经隐含打开速度场；
 * 而 `aa="off"` 时速度场只给去噪尾，物体速度对去噪尾的收益远小于 384 KB 历史 buffer + 每帧
 * 393344 B `vkCmdCopyBuffer` + 一次 prepass 的成本。默认值跟着 aa 走 ⟹ 出厂 off 档零分配
 * 零命令（锚 35a0a30d2c01cddd 逐位不变），fsr 档一开就拿到正确速度，不需要手配第二枚键。
 * 显式写 true/false 仍然赢（A/B 臂要能在 fsr 下关掉它对照）——来源由启动日志那行出声。
 *
 * 🔴 必须在 `applyFailFastKeys`（解析 aa）之后调用；本函数只写 `velocityObjectMotion` 一个字段。
 * @param cfg 解析完成的配置
 * @param explicitValue readVelocityBlock 的返回值（true = 配置显式指定，本函数不写）
 */
static void deriveVelocityObjectMotion(RuntimeConfig& cfg, bool explicitValue) {
	if (!explicitValue)
		cfg.velocityObjectMotion = cfg.aaWantsFsr();
}

/** `velocity.object_motion` 生效值回显（来源 = 配置 / aa 蕴含；抽 helper 守 loadRuntimeConfig 复杂度）。 */
static void logVelocityObjectMotion(const RuntimeConfig& cfg, bool explicitValue, KDXLogger* logger) {
	if (logger)
		logger->info("velocity.object_motion 生效值 = {}（来源 = {}）",
			cfg.velocityObjectMotion ? "true" : "false",
			explicitValue ? "配置" : "aa 蕴含");
}

/** loadRuntimeConfig 定义（接口注释见 runtime_config.cppm）：headless/headless_size/win_size/show_after/present_mode/ui_font 逐一可选解析。键轨迹 + 未知键 lint 同 diagnostics（债-11）。 */
[[nodiscard]] std::expected<RuntimeConfig, Error> loadRuntimeConfig(
	std::string_view path, RuntimeKeyTrace* trace) {
	auto* logger = KDXLogger::getInstance();
	// 键轨迹**总是**记录（未知键 lint 在启动期就要工作，main 传 nullptr 也不例外）；
	// 调用方给了出参就带出去，没给就落在本地局部量（diagnostics 同口径）。
	RuntimeKeyTrace fallback;
	if (!trace)
		trace = &fallback;

	{
		if (!file_io::readable(path)) {
			if (logger)
				logger->warn("Runtime config not found ({}), using defaults (interactive window)",
					std::string(path));
			return RuntimeConfig{};
		}
	}

	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("runtime config ({}): {}", path, loaded.error())});
	const LuaTable root = *loaded;

	{
		RuntimeConfig cfg;
		collectPresentKeys(root, *trace);

		trace->read.emplace_back("headless");
		readBoolKey(root, "headless", cfg.headless);
		// headless 后端选路（auto/surface/offscreen）：未知值 = 启动失败（与 present_mode 同级）。
		if (auto err = applyHeadlessBackendKey(root, cfg, path, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed, *err});
		// 数组形尺寸表（{w, h}）无字段键名 ⟹ 键轨迹只记表名一个键（口径见 kRuntimeKeys 注释）
		trace->read.emplace_back("headless_size");
		trace->read.emplace_back("win_size");
		auto readSize = [&](const char* key, uint32_t& w, uint32_t& h) {
			const LuaTable t = root.getTable(key);
			if (t.valid()) {
				std::optional<uint32_t> vw = t[0].asUint32();
				std::optional<uint32_t> vh = t[1].asUint32();
				if (vw)
					w = *vw;
				if (vh)
					h = *vh;
			}
		};
		readSize("headless_size", cfg.headlessWidth, cfg.headlessHeight);
		readSize("win_size", cfg.winWidth, cfg.winHeight);

		applyRenderScale(root, cfg.renderScale, logger, *trace);  // 批 14.3：内部渲染分辨率倍率
		// 共享 Hi-Z 深度金字塔总开关（批 1C，顶层键 `hi_z`，缺键 = false = 图里没有 hi_z pass）。
		trace->read.emplace_back("hi_z");
		readBoolKey(root, "hi_z", cfg.hiZ);
		// velocityField 不从键读：velocity_field 键已随债-129 S2.5-C 撤并，它是纯派生件，
		// 唯一置重点 = `deriveVelocityField`（本函数末尾调一次；来源 = VelocityConsumer 位集：
		// aa=fsr / rtgi.denoise_shape / 未来 SSGI）。
		// fail-fast 键链（aa 三态 + ★0.5-b2 meshlet.coplanar 三态；未知值 = 启动报错退出，
		// 不静默回落——四臂主判据的假绿防线，→ applyFailFastKeys 注释）
		if (auto err = applyFailFastKeys(root, cfg, path, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed, *err});
		readFsrBlock(root, cfg, *trace);  // 批 14.6：FSR 调参收进嵌套块（无扁平键双读兼容）
		readSsrBlock(root, cfg, *trace);  // 批 15.1：SSR 总开关（嵌套块，缺块/缺键 = false = 图里没有 ssr pass）
		readWetBlock(root, cfg, *trace);  // 批 15.2：湿面参数（嵌套块，缺块/缺键 = WetTuning 默认；消费者 = deferred_geometry 湿面调制）
		readWaterBlock(root, cfg, *trace);  // 水面 v0（嵌套块，缺块/缺键 = WaterTuning 默认；enabled = 创建期门）
		readBloomBlock(root, cfg, *trace);  // HDR bloom 后处理链（嵌套块，缺块/缺键 = BloomTuning 默认；enabled = 创建期门）
		if (auto err = readVfxBlock(root, cfg, *trace, path); err)  // VFX 粒子（嵌套块；enabled = 创建期门，类型错 fail-fast）
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed, *err});
		// 相对坐标批 3：coordinate.rebase 门（嵌套块，缺块/缺键 = **true = 门开**，2026-10-26 翻；
		// 门关 = 显式 false = projectionSystem 把原点钉零；门开 = projectionSystem 每帧算动态原点，
		// 配置层不拦——理由 → readCoordinateBlock 注释）
		readCoordinateBlock(root, cfg, *trace);
		// 骨骼动画 B1b（animation.enabled，缺块/缺键 = false = 门关，绑定姿态也不算）——
		// 创建期量，main 启动期经 wireStartupContexts emplace SceneAnimation ctx。
		readAnimationBlock(root, cfg, *trace);
		// D 批收尾：velocity.object_motion（嵌套块；缺块/缺键 = 由 aa 蕴含，显式值赢）。
		// aa 已在上面的 applyFailFastKeys 段解析，这里可以当场推导；日志把「配置写了但没人读」
		// 这种形态变成不可能静默：生效值与来源都在启动日志里逐字可读。
		const bool objectMotionExplicit = readVelocityBlock(root, cfg, *trace);
		deriveVelocityObjectMotion(cfg, objectMotionExplicit);
		logVelocityObjectMotion(cfg, objectMotionExplicit, logger);
		// RTGI 参数/功能门（rtgi.reference、rtgi.grid、restir 各门…）。设备能力是硬前置：
		// 无配置门，判定见 features.cppm 的 rtgiSupported（理由 → readRtgiBlock 注释）
		if (auto err = readRtgiBlock(root, cfg, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("runtime config ({}): {}", path, *err)});
		// 🔴 速度场派生必须在**所有**键解析完之后、且只有这一处：`aa`（applyFailFastKeys 段）
		// 与 `rtgi.denoise_shape`（上面这段）分属两个解析段，任一提前置点都会让另一来源静默失效。
		deriveVelocityField(cfg);
		trace->read.emplace_back("show_after");
		std::optional<int> showAfter = root["show_after"].asInt();
		if (showAfter)
			cfg.showAfter = *showAfter;

		// present_mode：窗口 present 模式偏好（PresentModePref；headless 忽略）。
		// 未知值 = 配置笔误，fail-fast（与类型错误同级，不静默回落；抽函数 = 认知复杂度红线）。
		if (auto err = applyPresentModeKey(root, cfg, path, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed, *err});

		readUiFont(root, cfg, *trace);  // imgui 面板字体（Phase 10b 批 11b.1）

		// 未知键 lint（债-11：runtime.lua 里拼错的键此前完全静默）
		lintUnknownRuntimeKeys(*trace);
		return cfg;
	}
}

}  // namespace Knodax
