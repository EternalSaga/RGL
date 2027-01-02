module;
/**
 * render_list:scene_tail —— **scene data 尾区填充**（自 :impl 拆出，纯搬移零行为改动；
 * 触发点 = :impl 实测 469/500 代码行贴线，再往尾区加字段即破线。拆的判据见下）。
 *
 * ## 本分区的职责（数据流方向划界）
 * 七个函数全是同一条边：**每帧的上下文与配置调参 → `SceneFrameData` 尾区字节**（@723456 起
 * 的 TAA / SSR / 湿面 / RTGI 各区，加 FSR 的三枚相机输入）。入参是「本帧上下文」
 * （ViewProjection / SceneEnv / TaaState / SceneBounds / SsrTuning / WetTuning /
 * RtgiGridTuning，渲染原点与湿面锚也一律**作参数传入**——接缝不自己读别人的 ctx，
 * 债-152 那条纪律），输出是「后处理 pass 的参数载荷」，**不产 draw、不碰级联几何、
 * 不认识 entity**（七枚的签名里没有一个 entt 类型）。
 *
 * ## 为什么这是一条缝（判据 = 失效形态不同轴，不是文件余量）
 * 本分区出错的样子 = 某个后处理 pass 拿到错参数（TAA 鬼影 / SSR 距离错 / 湿面图案跟相机滑 /
 * GI 整体平移），几何与剔除全对、draw 数一条不少；:impl 其余部分出错的样子 = 画错对象、
 * 影子丢失、CPU/GPU 候选序对账 MISMATCH。两类问题的修复位置与判据互不重叠。
 * 另一条同轴的纪律把七枚绑在一起：尾区**无条件写、门关写 0、CPU 侧不 clamp 不校验**
 * （逐条理由写在各函数头注释里）——「加一枚调参」永远只动这条缝，而它恰好也是
 * tests/test_ssr_params / test_wet_params / test_rtgi_params / test_ssr_viewproj 四份
 * 无 GPU 单测直接打的那批接缝。
 *
 * ## 与主分区 :impl 的关系（单向，无环）
 * :impl `import :scene_tail;` 并是这七枚的**唯一生产调用点**（renderListSystem 的
 * scene data 填充段）；本分区**不** import :impl。七枚不依赖 :impl 的任何私有助手
 * （依赖全是别的模块的导出名：contentShiftPx ← taa_jitter、wetAnchorOffset ←
 * coordinate_rebase、kRtgiSignalScale ← render_graph），所以不需要再拆第三个共享分区。
 * 与兄弟分区 :mdi 也不相干：那条是「阴影段 MDI 行表怎么建、draw 怎么插」，本条是「尾区参数怎么填」。
 *
 * ## 为什么是**实现**分区（`module`，不是 `export module`）
 * 四枚可测接缝（fillSsrViewProj / fillSsrParams / fillWetParams / fillRtgiParams）的
 * `export` 声明**早已在主接口** render_list.cppm，本分区只带定义（定义上再写 export 违反
 * 护栏 §1.1）；另外三枚（fillFsrCameraInput / fillTaaData / fillTuningTail）只在 :impl 内部
 * 调用，跨分区靠 **module 链接**（`namespace Knodax` 下的非导出实体）可见——搬移前后它们都在
 * `namespace Knodax`，一个字符没改（:impl 的匿名 namespace 在 makeOpaqueCall 之后就结束了，
 * 这七枚从来不在里面）。⟹ 公开面零增长：外部 `import render_list;` 的调用方与
 * tests/test_render_list_*.cppm 一行都不用改。先例 = rt_assembly:core / :decorate_helpers（已删）
 * 那两次「兄弟分区之间搬自由函数」，那两次的函数原本住匿名 namespace、必须改挂 module 链接，
 * 本次连那一步都不需要。
 *
 * 🔴 **纯搬移无损**：搬移块 201 行（函数体 + 头注释）**逐字节相同**（sha256 前缀
 * 4d05f8086d81df1e，改前/改后两侧同一枚），唯一新增 = fillRtgiParams 上方三行**指针注释**
 * （0 代码行，理由写在那三行里）；出厂截图锚 a7f66306a94ffb6e 改前改后逐位不变。
 */
module render_list:scene_tail;
import kdxglm;

import render_list;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式（四枚接缝的声明在那儿）
import kdxstd;
import frame_draw_list;  // FrameDrawList（sceneData 与 fsrNear/fsrFar/fsrFovVertical/fsrJitterPx 的宿主）
import scene_context;    // ViewProjection / SceneEnv / TaaState / SceneBounds / RtgiGridTuning
import runtime_config;   // SsrTuning / WetTuning（configs/runtime.lua 的 ssr/wet 块，fill*Params 入参）
import taa_jitter;       // contentShiftPx（内容位移口径唯一出处；批 13.5 起 fillTaaData 要用）
import coordinate_rebase;  // wetAnchorOffset / originDelta（债-152 湿面锚定偏移；债-219 刀B 原点差）
import coordinate_space;   // Origin<Tag> / Space*（债-219 刀B：原点身份的接缝类型）
import render_graph;     // kRtgiSignalScale（rtgiAoParams.w 的半→全缩放常数）
import scene_data_transmission;  // transmissionViewportOf（透射 viewport 公式唯一出处，P2b）
import shadow_config;  // PointShadowMode / PointShadowPolicy（点光阴影策略填充的入参类型，I2 1b）

namespace Knodax {

/** 批 14.5：填 FSR 的相机输入（执行器侧唯一消费者 = `FsrPassBody`，经 `FrameDrawList` 读取）。
 *
 * near/far 取 `ViewProjection`，**不是** `Camera` 原值：`projectionSystem` 按场景包围球做
 * 自适应 near/far 并把实际生效值写回 ViewProjection（ecs_impl.cppm:349-363），取配置原值
 * 会让 FSR 按错的平面线性化深度。fov 由 proj 矩阵反推（2·atan(1/proj[1][1])，
 * glm::perspective 恒等式）——读的就是本帧真正用了的那个投影，不存在第二套真相源。
 *
 * @param out      本帧绘制列表（写 fsrNear / fsrFar / fsrFovVertical）
 * @param viewProj 本帧实际投影上下文 */
void fillFsrCameraInput(FrameDrawList& out, const ViewProjection& viewProj) {
	out.fsrNear = viewProj.nearPlane;
	out.fsrFar = viewProj.farPlane;
	out.fsrFovVertical = 2.0f * std::atan(1.0f / viewProj.proj[1][1]);
	// 批 14.5 第四批：抖动**取的就是注入投影的那一份**（同一个 ViewProjection 字段，不是
	// 从配置重算）⟹ 「色输入带的抖动」与「申报给 FSR 的抖动」结构上不可能漂移。
	// 门关（TAA 关 + FSR 抖动关）时 taaSystem 不调 applyProjectionJitter ⇒ 本值恒 0。
	out.fsrJitterPx = viewProj.jitterPx;
}

/**
 * 批 12.6 TAA 的 scene data 载荷（尾区 @723456 / @723520 / @723584，生产端在此、
 * 消费端 = taa.frag.slang；字节布局与「两侧口径」见 scene_data.cppm kSceneDataTaa* 注释）。
 *
 * 一句话版：`prevViewProj` = 上一帧**抖动后** proj·view（产出**抖动网格**坐标，
 * 由 taa.frag 减 `prevContentShift` 落回基空间历史网格）；
 * `motion` = prevSpin·inverse(curSpin)
 * （全场景同一旋转 ⇒ 一个 mat4 精确补偿物体运动，spin 关 = 单位阵）；
 * `params` = (feedback, historyValid, **本帧内容位移 c_t** x/y px)，historyValid=0 时
 * taa.frag 直接输出本帧（已 un-jitter 那份）= **逐位旁路**。
 * `skyInvViewProj`（上一行填）与本帧的 prevViewProj 都是**抖动后**口径，只是分别属于
 * 「本帧」与「上一帧」——重建世界坐标的半边是它，投回上一帧的半边是 prevViewProj。
 */

void fillTaaData(FrameDrawList& out, const ViewProjection& viewProj, const SceneEnv& env,
	const TaaState& taa) {
	// 内容位移口径的唯一出处 = `taa_jitter.cppm::contentShiftPx`（逐轴符号推导 + 实测背书
	// 全在那儿；此处**不再重复推导**，重复的推导必然漂移成两个版本）。
	// 门 `taa.base_space` 关 ⇒ 写 0 ⇒ shader 的 `baseUv` 逐位 = `input.uv`（见下方门注释）。
	const glm::vec2 contentShift
		= env.taaBaseSpace ? contentShiftPx(viewProj.jitterPx) : glm::vec2{0.0f};
	out.sceneData.taaPrevViewProj = taa.payloadPrevViewProj;
	out.sceneData.taaMotion = taa.payloadMotion;
	// zw = **本帧内容位移 c_t**。⚠ 批 13.5 起 taa.frag 真读它做输入侧 un-jitter；
	// 此前这里写的是 jitterPx 而 shader 从不读 = 死载荷（口径差一个 y 轴翻号，读了就错）。
	// x = **本帧权重**（= env.taaFeedback，imgui 滑杆写的就是它；批 13.14b 删掉静态机位
	// 权重提升后没有中间镜像，直接取 env）。⚠ 方向红线：taa.frag: lerp(clipped, cur, x)
	// ⟹ **调小 = 更信历史**，别搞反。
	out.sceneData.taaParams = {env.taaFeedback, taa.historyValid ? 1.0f : 0.0f,
		contentShift.x, contentShift.y};
	out.cameraStatic = taa.payloadCameraStatic;
	// B2：事件位集是本函数唯一的「历史 reset」载荷来源（去噪尾/ReSTIR/FSR 经 renderer
	// 的 CPU 快照读同一份）；下面那个 bool 只是它的派生视图（水面消费者）。
	out.historyEvents = taa.historyEvents;
	out.temporalHistoryValid = taa.denoiseHistoryValid;
	// ── 批 13.5 基空间累积（门 `taa.base_space`，**语义已改义**）──
	// 旧义（批 13.2）：在 tonemap 加 `+c_t` 采样偏移把**输出**搬回基空间（只修显示那一半）。
	// 新义（批 13.5）：在 **taa pass 的输入侧**做 un-jitter + 历史 c_{t−1} 修正 ⟹ **累积**
	//   发生在基空间、历史不再每帧被亚像素重采样。tonemap 侧的偏移已删（留着 = 双重 un-jitter）。
	// 门判定**只在这一处**（shader 侧无门逻辑）：门关 ⇒ 两个载荷全写 0 ⇒ `baseUv` 逐位 =
	// `input.uv`、`prevUvBase` 逐位 = `prevUv`（IEEE：`x + 0 = x`、`x − 0 = x`，折成 FMA 亦
	// 成立）⟹ 门关态 = **改前的 `base_space = false` 形态**（输出在抖动空间 + 历史每帧重采样），
	// 是一个**合法的 A/B 对照点**：门开/门关之差 = 本次架构改造的净效果（同构建可测）。
	// 刻意**不**与 historyValid 关联：首帧/跳切那几帧 taa_out 的内容同样已 un-jitter
	// （shader 早退只是「不混历史」，不是「不搬基空间」），下一帧拿它当历史时同样要减
	// c_{t−1}；若此时写 0，同一场画面会一半在基空间一半在抖动空间。
	// TAA 关 / jitter_scale=0 ⇒ jitterPx = 0 ⇒ 门开门关逐位相同（门红线自动成立）。
	const glm::vec2 histShift = env.taaBaseSpace ? taa.payloadPrevContentShift : glm::vec2{0.0f};
	// z = **AO 已由 taa pass 施加**（批 13.6）：tonemap 见 1 就跳过自己的 AO 乘法，见 0 照旧施加。
	// 取 `env.aoAppliedPreTemporal`（= taa plan 落没落图的**实际**结果），**不是** `env.taaEnabled`（配置键）
	// ——自定义 blit 上屏图配置开了 TAA 也装饰失败，用配置派生就会「taa pass 不存在 + tonemap 又
	// 跳过」= AO 一次都不施加。两个分支位精确（lerp(x,1,1)≡1.0 / lerp(x,1,0)≡x）
	// ⟹ TAA 关时 tonemap 逐位不变（门红线）。本函数**无条件调用**，故门关态也保证写对 0。
	// w = **历史拒收诊断门标志**（`taa.diag_reject`，默认 0 = 今天）：1 ⟹ taa.frag 把逐像素
	// 拒收码写进 taa_out.a（RGB 一个 bit 不动；tonemap 与历史采样都只读 rgb ⟹ 交付图不变）。
	// 本槽位原为保留 0，复用 = **零布局变更**（static_assert 不动）。
	out.sceneData.taaPrevContentShift = {histShift, env.aoAppliedPreTemporal ? 1.0f : 0.0f,
		env.taaDiagReject ? 1.0f : 0.0f};
	// x = **输入侧 un-jitter 的重建核选择**（`taa.input_kernel`，批 13.8；0 = 双线性 = 默认）。
	// 本函数**无条件写**（门关 = 0），shader 侧 `k < 0.5` 走的就是改前那条 `SampleLevel`
	// ⟹ 门关逐位不变（门红线）。为什么是配置直传而不是图形态派生：它不是「有没有这条路」
	// 而是「同一条路用哪个核」，没有第二个真相源可对账（与 z/w 两个标志位性质不同）。
	out.sceneData.taaInputKernel = {env.taaInputKernel, 0.0f, 0.0f, 0.0f};
	// x = **历史裁剪消融门**（`taa.clip_mode`，批 13.11；0 = 现行 = 门关），
	// y = **软裁剪 λ**（`taa.clip_soft`，仅 mode=4 读；无量纲 = 每帧最多搬动 λ 份「到盒边界的距离」）。
	// z = **短窗端点**（臂 10 与臂 13 读，其余臂一个 bit 都不读它）。
	// 🔴 批 13.14b 删 boost 后这里**不能再填 `env.taaFeedback`**：那样它就和 `taaParams.x` 是同一个
	// 数，`feedback = a + (max(z,a) − a)·w ≡ a`（`0·w = 0` 精确）⟹ **臂 10 与臂 8 逐位相同**，
	// 逐像素 α 自适应死掉（债-66）。改填 **1.0** = 「盒判历史不可信（w=1）就这一帧完全丢历史」：
	//   w=0（盒说可信）⟹ α = taaParams.x = 长窗；w=1（盒说不可信）⟹ α = 1 = 无历史。
	// 零新常数，且正是本臂立论的极大端点（「接受域说不可信」应当真的能一票否决）。
	// 臂 13（批 13.15b）复用同一个端点，只是自变量从 `w` 换成 `1 − gate`。
	// ⚠ 代价：臂 10 的 boost 时代读数作废——它本来就欠着 doorframe/wetground/doorpanel 三个机位。
	// 与 input_kernel 同理：配置直传，不是图形态派生。门关（0）⟹ taa.frag 走改前那条硬裁剪，
	// 一个 bit 不动（红线 = `just shot` sha256）。档位语义 → `scene_data.cppm` 同槽注释。
	out.sceneData.taaClipControl = {env.taaClipMode, env.taaClipSoft, 1.0f, 0.0f};
}

/** Phase 15 批 15.1：填 SSR 正向矩阵（scene data 尾区 @723712）。与调用点上一帧
 *  skyInvViewProj **同一表达式**，唯一区别是不取逆——为什么不让 shader 自己求逆、
 *  抖动口径推导全在 scene_data.cppm kSceneDataSsrOffset 注释（重复的推导必然漂移成
 *  两个版本，此处不再重复）。可测接缝声明 → render_list.cppm。 */
void fillSsrViewProj(FrameDrawList& out, const ViewProjection& viewProj) {
	out.sceneData.ssrViewProj = viewProj.proj * viewProj.view;
}

/** Phase 15 批 15.1 参数面：填 SSR 的两个参数子区（scene data @723776 系数
 *  vec4 + @723792 门控 vec4）。
 *  · ssrParams = (SceneBounds.radius, maxDistanceRadii, thicknessPx, biasPx)——x 是尺度锚点
 *    （boundsSystem 每帧聚合），yzw 是 configs/runtime.lua `ssr` 块的三枚系数。ssr_trace.frag
 *    的尺度无关参数由它们导出，锚点选择与系数反推 → scene_data.cppm 该区注释。
 *  · ssrGate   = (roughFull, roughCutoff, blurScale, 0)——与场景尺度无关的门控区间 + 模糊
 *    半径系数（blurScale 批 15.3B 占用 z，消费者 = ssr_apply），故分槽。
 *  两槽**一次填、同源同帧**（拆两个接缝 = 允许"系数新、门控旧"的半帧状态）。
 *  无条件写（同尾区纪律：不按门分支、无消费者不改像素）；CPU 侧**不 clamp 不校验**两条
 *  shader 侧不变式（`bias < thickness` / `roughFull < roughCutoff`），理由 → readSsrBlock。
 *  可测接缝声明 → render_list.cppm。 */
void fillSsrParams(FrameDrawList& out, const SceneBounds& bounds, const SsrTuning& tuning) {
	out.sceneData.ssrParams = {bounds.radius, tuning.maxDistanceRadii, tuning.thicknessPx,
		tuning.biasPx};
	out.sceneData.ssrGate = {tuning.roughFull, tuning.roughCutoff, tuning.blurScale, 0.0f};
}

/** Phase 15 批 15.2 子步 A：填湿面尾区的两个参数子区（scene data @723968 身份调制系数
 *  vec4 + @723984 空间变化 vec4）。
 *  · wetParams  = (strength, dark, roughLo, roughHi)——身份调制系数；湿面**身份**不占参数
 *    （= 1 − smoothstep(ssrGate.x, ssrGate.y, roughness)，与 SSR 门控同区间同源，理由 →
 *    scene_data.cppm 湿面区注释）。
 *  · wetSpatial = (rippleAmp, puddleFreqRadii, 锚定偏移 x, 锚定偏移 z)——空间变化参数，与
 *    身份调制系数语义分组不同，故分槽。zw 自债-152 起占用（此前恒 0 的「保留」位）：
 *    🔴 水洼噪声的自变量本该是**世界** xz，而着色器手里的 P 是相对渲染原点的，原点跟相机走
 *    ⟹ 图案整片随相机滑。zw 送「渲染原点 − 场景锚」这个小偏移，着色器算 (P + zw)·freq。
 *    减法在 double 域做（`wetAnchorOffset`，与 toRelative 同一条「最后一步才收窄」纪律）。
 *  两槽**一次填、同源同帧**是刻意的（拆两个接缝 = 允许"系数新、空间参数旧"的半帧状态）。
 *  无条件写（同尾区纪律：不按门分支、无消费者不改像素）；CPU 侧**不 clamp 不校验**
 *  （`strength = 0` 是合法消融档、`roughLo < roughHi` 是 shader 侧不变式），理由 →
 *  readWetBlock。可测接缝声明 → render_list.cppm。 */
void fillWetParams(FrameDrawList& out, const WetTuning& tuning,
	const Origin<SpaceRender>& origin, const Origin<SpaceWet>& anchor) {
	out.sceneData.wetParams = {tuning.strength, tuning.dark, tuning.roughLo, tuning.roughHi};
	const glm::dvec2 offset = wetAnchorOffset(origin, anchor);
	out.sceneData.wetSpatial = {tuning.rippleAmp, tuning.puddleFreqRadii,
		static_cast<float>(offset.x), static_cast<float>(offset.y)};
}

/** 水面 v0：填 scene data 尾区的 `WaterParamsBlock`（P1-E2 起十六个 vec4，binding 53）。
 *
 *  水位在**渲染原点空间**：`tuning.level - origin.y`（与 `worldFromDepth` 的世界点同空间；
 *  减法在 double 域做，最后一步才收窄，同 toRelative / wetAnchorOffset 纪律）。
 *  其余字段是配置直传，CPU 侧不 clamp 不变式（`refraction = 0` / `foam_strength = 0` 是
 *  合法消融档，理由 → readWaterBlock 注释）。生产者 = 本函数（可测接缝），默认值唯一真相源 =
 *  `WaterTuning` 成员初始化器。 */
void fillWaterParams(FrameDrawList& out, const WaterTuning& tuning, const glm::dvec3& origin) {
	const double level = static_cast<double>(tuning.level) - origin.y;
	out.sceneData.waterView = {static_cast<float>(level), tuning.waveScale, tuning.waveSpeed,
		tuning.normalStrength};
	out.sceneData.waterOptics = {tuning.refraction, tuning.absorptionDistance, tuning.foamDepth,
		tuning.foamStrength};
	out.sceneData.waterShallow = {static_cast<float>(tuning.shallowColor[0]),
		static_cast<float>(tuning.shallowColor[1]), static_cast<float>(tuning.shallowColor[2]),
		tuning.f0};
	out.sceneData.waterDeep = {static_cast<float>(tuning.deepColor[0]),
		static_cast<float>(tuning.deepColor[1]), static_cast<float>(tuning.deepColor[2]),
		tuning.depthScale};
	out.sceneData.waterAbsorption = {static_cast<float>(tuning.absorptionColor[0]),
		static_cast<float>(tuning.absorptionColor[1]),
		static_cast<float>(tuning.absorptionColor[2]), tuning.reflectionGain};
	out.sceneData.waterReflection = {static_cast<float>(tuning.reflectionColor[0]),
		static_cast<float>(tuning.reflectionColor[1]),
		static_cast<float>(tuning.reflectionColor[2]), tuning.roughness};
	// E2 水体掩码：形状的世界 XZ 减渲染原点（与水位减 origin.y 同一空间纪律：先 double 做差，
	// 最后一步才收窄）。半径不变；`radius <= 0` = 空槽。扫描数 = 最后一个有效槽 + 1
	// （0 = 全空 = 掩码关闭 = 旧的无限水平面行为）；中间的空槽半径 0，shader 侧贡献恒 0。
	uint32_t scanCount = 0;
	for (size_t i = 0; i < tuning.maskShapes.size(); ++i) {
		const WaterMaskShape& shape = tuning.maskShapes[i];
		out.sceneData.waterMaskShapes[i] = {static_cast<float>(static_cast<double>(shape.ax) - origin.x),
			static_cast<float>(static_cast<double>(shape.az) - origin.z),
			static_cast<float>(static_cast<double>(shape.bx) - origin.x),
			static_cast<float>(static_cast<double>(shape.bz) - origin.z)};
		if (shape.radius > 0.0f)
			scanCount = static_cast<uint32_t>(i) + 1;
	}
	for (size_t i = 0; i < tuning.maskShapes.size(); ++i) {
		const float radius = tuning.maskShapes[i].radius;
		if (i < 4)
			out.sceneData.waterMaskRadii[i] = radius;
		else
			out.sceneData.waterMaskRadii2[i - 4] = radius;
	}
	out.sceneData.waterMaskParams = {static_cast<float>(scanCount), tuning.maskFeather, 0.0f, 0.0f};
}

/** 定义（接口声明与 @param 契约见 render_list.cppm；搬移前本函数在 :impl 里就没有本地注释块，
 *  口径的单一真相源在主接口，此处不复述——doc-check 的「impl 定义处豁免」按文件名匹配
 *  `*_impl.cppm`，本分区不在它的豁免面上，故补这一句指针而不是补一份注释副本）。 */
void fillRtgiParams(FrameDrawList& out, const RtgiGridTuning& tuning,
	const Origin<SpaceRender>& origin, const Origin<SpacePrev>& prevOrigin,
	bool directGt, bool hitDirectLightsEmpty) {
	// 绝对点减原点：aabbMin 是绝对层的点、origin 是渲染原点，两者相减得到的才是渲染相对坐标。
	// 债-219 刀C：减法走 toRelativeDouble 这一个入口（本文件不再手写 `aabbMin - origin.value`），
	// 结果仍是 double（同一条 double 减法、逐位同值），下面再统一收窄进 scene data。
	const glm::dvec3 lo = toRelativeDouble(tuning.aabbMin, origin);
	const glm::dvec3 ext = tuning.aabbMax - tuning.aabbMin;
	out.sceneData.rtgiGrid = {tuning.consume ? 1.0f : 0.0f, static_cast<float>(tuning.res.x),
		static_cast<float>(tuning.res.y), static_cast<float>(tuning.res.z)};
	out.sceneData.rtgiOrigin = {static_cast<float>(lo.x), static_cast<float>(lo.y),
		static_cast<float>(lo.z), 0.0f};
	out.sceneData.rtgiExtent = {static_cast<float>(ext.x), static_cast<float>(ext.y),
		static_cast<float>(ext.z), 0.0f};
	// aoParams：**x = 保留位，恒 0**（旧 AO 通道编码随 SSAO 双通道一起删除；vec4 布局保留
	// 以免改 struct/schema）；**y = directGt**（🔴 debug-only 门 rtgi.direct_gt）；
	// **z = 实时消费门**（tuning.realtimeConsume = 图事实 rtgiTraceDecorate）；
	// **w = kRtgiSignalScale**（rtgi_signal 的半→全缩放，消费者据此折 uv，不在 shader 里写死）。
	// y 默认 false / z 门关 0 / w 常量 ⟹ 出厂 bake 逐位不变；z/w 的语义与「为什么复用本 vec4 的保留位」
	// → scene.slang `RtgiParamsBlock::aoParams` 注释。
	out.sceneData.rtgiAoParams = {0.0f, directGt ? 1.0f : 0.0f,
		tuning.realtimeConsume ? 1.0f : 0.0f, kRtgiSignalScale};
	// surfaceParams（阶段 3，表面探针消费）：x = tuning.surfaceConsume（门 + 装表 + 体网格
	// 可消费三件事在装配层收敛成这一枚位，见 RtgiGridTuning::surfaceConsume 注释）；
	// yzw = **渲染原点 − RT 原点**（探针表住 RT 原点空间 ⟹ shader 查询点 P_rt = P + yzw）。
	// 🔴 减法在 double 域做、最后一步才收窄（同上面 lo 那条；两个大数先在 float 里做差 =
	// 远工作点下小偏移被吃光，GI 整体平移而读数"看着像对的"）。门关写 0（不读）——
	// 原点与原点之差只在 originDelta 里显式发生（两个参数各有身份，传反编译期红）：
	// 门关写 0（不读）——不是"值无所谓"：门关 = 表根本不存在，rtOrigin 是零值哨兵，
	// 算出来的差没有物理含义，写 0 让「门关路径的 scene data 字节」本身可预测（尾区纪律，
	// 同 extent 那条）。
	const glm::dvec3 surfaceShift
		= tuning.surfaceConsume ? originDelta(origin, tuning.rtOrigin) : glm::dvec3{0.0, 0.0, 0.0};
	out.sceneData.rtgiSurfaceParams = {tuning.surfaceConsume ? 1.0f : 0.0f,
		static_cast<float>(surfaceShift.x), static_cast<float>(surfaceShift.y),
		static_cast<float>(surfaceShift.z)};
	// ── reservedGi0.x = 自发光烘焙探针场消费门（`rtgi.emissive_bake` + 烘焙/过滤成功）──
	// y = 主表面抑制位（自发光灯具已导出为真实点光时置 1：`rtgiEmissiveBakeReady` 不再叠加
	// 无影 `rtgiEmissiveDiffuse`，避免与灯具点光的 DI/前向直出双计；`restir_init` 次级 GI 仍
	// 消费自发光场）。z = `hitDirectLightsEmpty`（命中面直接光灯数组无有效非灯具灯时置 1：
	// `rtgiHitRadiance` 跳过整个逐灯循环）。w = `volumeIncludesEmissive`（自发光场已并入
	// 主体体场：消费端不再叠加/采样独立自发光场）。
	// 门关写 +0（构造性逐位不变）；消费点 = rtgi.slang `rtgiEmissiveBakeReady` /
	// rtgi_volume_field.slang `rtgiVolumeIncludesEmissive` / rtgi_hit_lighting.slang。
	out.sceneData.reservedGi0 = {tuning.emissiveBakeConsume ? 1.0f : 0.0f,
		(tuning.emissiveBakeConsume && tuning.emissiveFixtureLights) ? 1.0f : 0.0f,
		hitDirectLightsEmpty ? 1.0f : 0.0f,
		tuning.volumeIncludesEmissive ? 1.0f : 0.0f};
	out.sceneData.reservedGi1 = glm::vec4{0.0f};
	// xyz = 渲染原点 − RT 原点。与 surfaceParams.yzw 是**同一个差**，但 surfaceParams 的门是
	// surfaceConsume（门关写 0 是它有单测钉的既有契约），故本向量自带一份，两扇门不共享字节。
	// 🔴 减法在 double 域做、最后一步才收窄（同上面 lo 那条：两个大数先在 float 里做差 =
	// 远工作点上小偏移被吃光，GI 整体平移而读数"看着像对的"）。
	// 🔴 **「无条件写」≠「无条件正确」**（债-187）：本行的正确性完全取决于 `tuning.rtOrigin`
	// 是不是**真**原点。它由 `buildSceneTlas` 在 TLAS 建成后无条件灌（以前只在
	// `runRtgiSurfaceConsume` 里写 ⟹ 出厂态拿零值哨兵 ⟹ 这里算出的差静默退化成 `origin` 本身
	// ⟹ 接触阴影 rt 档的射线原点偏一整枚 rtOrigin）。门关（没有 TLAS）时 rtOrigin 恒零、
	// 本行退化成 `origin`，但那条路上**没有任何消费者**（接触 rt 档进不了图）；
	// 门开而 rtOrigin 为零 = bug 形态，不是合法尾区。判据 = `tests/test_rtgi_params.cppm`。
	const glm::dvec3 rtgiGridShift = originDelta(origin, tuning.rtOrigin);
	out.sceneData.rtgiGridShift = {static_cast<float>(rtgiGridShift.x), static_cast<float>(rtgiGridShift.y),
		static_cast<float>(rtgiGridShift.z), 0.0f};
	// xyz = **上一帧渲染原点 − RT 原点**（债-211）：历史表面点住上一帧渲染相对空间，
	// shader 用 `prevSceneToScene` 按（当前 shift − 上一帧 shift）= ΔO 把它搬回本帧空间。
	// 同样无条件写、double 域做差后收窄；门关 / 静止机位两枚 shift 相等 ⟹ 搬运算逐位恒等。
	const glm::dvec3 prevRtgiGridShift = originDelta(prevOrigin, tuning.rtOrigin);
	out.sceneData.rtgiPrevGridShift = {static_cast<float>(prevRtgiGridShift.x),
		static_cast<float>(prevRtgiGridShift.y), static_cast<float>(prevRtgiGridShift.z), 0.0f};
	// finalParams（2026-11-11 标准 BRDF final）：x = tuning.restirFinalBrdf（**图事实**
	// `rtgiTraceDecorated`（ReSTIR 是唯一生产段），装配层收敛成一枚位，见 RtgiGridTuning 那条）；
	// y = tuning.diConsume（DI 点光源直出口）；z = tuning.ssgiConsume（SSGI 接管 GI 漫反射门，
	// 图事实 ssgi 落图；读取面 rtgi.slang::readRtgiSsgiConsume）；w 保留。
	// 🔴 这一位决定消费者走哪条 GI 分支：1 = 直接加 `rtgi_diffuse_full`（出射 radiance），
	//   0 = 走 `rtgiDiffuse`（入射 L → 乘 π 与 albedo/π）。两条**互斥且不可双乘**，
	//   所以它的真值必须与「resolve 那条 pass 到底在不在图里」同真同假 —— 取图事实不取配置。
	// 门关（realtime=false）= 0 ⟹ 分支不进，交付图逐位不变（红线）。
	// y = ReSTIR DI 点光源直出门（图事实 rtgiDiDecorated；读取面 rtgi.slang::readRtgiDiConsume）。
	// z = SSGI 消费门（图事实 ssgi 落图）：light.frag 不叠加 RTGI 漫反射（零双计）。
	out.sceneData.rtgiFinalParams = {tuning.restirFinalBrdf ? 1.0f : 0.0f,
		tuning.diConsume ? 1.0f : 0.0f, tuning.ssgiConsume ? 1.0f : 0.0f, 0.0f};
}

/** 每帧填 SSR + 湿面调参的 scene data 尾区（批 15.1 参数面 + 批 15.2 子步 A 湿面参数）：
 *  两个 fill*Params 各自是**可测接缝**（tests/test_ssr_params / tests/test_wet_params），
 *  本函数只是它们在 renderListSystem 里的**唯一调用点**——该函数已在 120 行代码红线
 *  （每新增一枚调参加一行必破线，main_impl wireSceneSpinContext 同款抽法）。两份调参
 *  都是每帧量、都由 main 启动期灌 ctx（同一 ctx 约定），口径与不变式 → scene_data.cppm
 *  各区注释。
 *  🔴 债-152 起多带两个坐标参数（origin / anchor）走同一条「参数传进来，接缝不自己读别人」
 *  的纪律；两者都**不**在本函数做减法之外的任何加工。 */
void fillTuningTail(FrameDrawList& out, const SceneBounds& bounds, const SsrTuning& ssr,
	const WetTuning& wet, const WaterTuning& water, const Origin<SpaceRender>& origin,
	const Origin<SpaceWet>& anchor, glm::uvec2 renderExtent) {
	fillSsrParams(out, bounds, ssr);
	fillWetParams(out, wet, origin, anchor);
	fillWaterParams(out, water, origin.value);  // 水面签名未打 tag（本刀不作迁移）：接缝处拆
	// P2b：透射参数区的 viewport（binding 56）= (宽, 高, 1/宽, 1/高)。
	// 🔴 单一真相源 = 调用方传进来的 RenderExtent（渲染网格，与投影 / TAA 抖动同口径）；
	// shader 用它把 SV_Position.xy 折成屏幕 uv，因此这里**不许**再出现第二个分辨率来源。
	// 公式本体 = scene_data_transmission::transmissionViewportOf（同一份给单测）。
	// 无条件写（同尾区纪律：特性关 = 这枚 UBO 没人读，写它不改像素）；0 尺寸有守卫。
	out.sceneData.transmissionViewport
		= transmissionViewportOf(renderExtent.x, renderExtent.y);
}

/**
 * I2 Phase 1b：点光阴影策略块（scene data 尾区 kSceneDataPointShadowPolicyOffset，
 * binding 73 的 `PointShadowPolicyBlock`）。
 *
 * 本函数只是「每帧写一次」这条调用边；编码的唯一产地 =
 * `frame_draw_list::pointShadowPolicyBlockOf`（配置 → 线上字节）。旧档 `off`/`rt` 得到
 * **全零块**（policyActive = 0）= shader 不读 = 构造性逐位不变；其余三档带码。
 * 无条件写（同尾区纪律：旧档没人读这枚 UBO，写它不改像素）。
 * @param out    出参：本帧 draw list（写 sceneData.pointShadowPolicy）
 * @param mode   点光阴影档位（`ShadowConfig::pointShadows`）
 * @param policy 策略块（`ShadowConfig::pointShadowPolicy`，解析器已校验取值域）
 */
void fillPointShadowPolicy(FrameDrawList& out, PointShadowMode mode,
	const PointShadowPolicy& policy) {
	out.sceneData.pointShadowPolicy = pointShadowPolicyBlockOf(mode, policy);
}

}  // namespace Knodax
