module;
#include <SDL3/SDL.h>
#include <SDL3/SDL_events.h>
#include <ranges>
module ecs:impl;
import kdxentt;
import kdxglm;

import ecs;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :frame_input;  // 帧首外部状态入册分区（事件翻译 / resize / 配置热重载 / picking）
import :frame_diag;  // 批 14.3：FrameStatsTracker（帧时间统计旁路，兄弟分区）
import :frame_sim;   // T1b-1：本帧步号解析 + 丢步限频记账（调度旁路，兄弟分区）
import kdxstd;
import vkerror;
import vk_swapchain;
import vk_resources;
import asset_table;  // AssetTable（renderSystem 参数透传；F 拆出）
import sim_config;   // SimTuning（T1a：帧 dt 限幅的唯一来源；T1b-1 增 mode）
import sim_clock;    // T2a：SimControl（会话控制，住 registry ctx）
import vk_renderer;
import frame_draw_list;
import render_list;
import frame_hooks;     // 两个通用帧槽（preCamera / postCamera）+ 帧相顺序唯一真相源（本分区不认识物理）
import diagnostics;     // texel_canary 诊断单例（configs/diagnostics.lua）
import profiler;        // Phase 9 帧相 zone（frameBegin + 帧循环拦截点，git:docs/archive/phase9_plan.md）
import gpu_canary;
import device_fault;  // GPU fault masked 轮询（diagnostics.fault_poll 门，默认关 = 零调用）
import shutdown_ledger;  // 诊断账注册表（device-lost 之路上也要结算，见 faultCaptureOnLost）
import scene_context;
import rigid_motion;  // D 批：逐帧刚性平移激励（从本文件拆出，职责缝见其头注释）
import velocity_motion;  // 债-212：逐帧判非蒙皮刚体 moved（从本文件拆出，职责缝见其头注释）
import scene_data;  // 骨骼动画 B1b：kSceneDataJointPaletteCapacity（运行期容量兜底）
import animation;  // 骨骼动画 B1b：AnimationClip 名字（求值本体已拆到 animation_instance）
import animation_instance;  // P3-play：**逐实例**动画求值接缝（clip 解析 / 时间 / 调色板采样 /
                            // CPU 蒙皮 position）。拆的触发 = 加"有组件走实例、没组件走全局"这条
                            // 分支前本文件实测 493/500 代码行，按 rigid_motion / velocity_motion 先例拆
import taa_jitter;  // 批 12.6 TAA：halton 抖动 / jitter→投影 / 跳切判据（纯函数层）
import history_events;  // B2：HistoryEvents 位集（taaSystem 算一次，全消费者同源）
import coordinate_rebase;  // 批 4 第一刀：motionWithOriginShift（跨帧原点差复合）
import coordinate_space;   // 债-219 刀B：Origin<Tag> / Space*（prevOrigin 与渲染原点是两个身份）
import restir_window_tick;  // 债-215：帧循环唯一的重投影位移生产点（systems 链后写活值载体）
import camera;
import frame_time;  // 唯一帧时间入口（T0：帧号 + 限幅 dt，墙钟只在本文件采样一次）
import frame_perf;  // 引擎侧高频帧时长测量源（唯一口径；ctx 未装配 = 零行为）
import timing_util;  // steadyNowNs（帧尾采样与 FramePerfTracker 同域）
import sim_schedule;  // T1b-2b：每帧调度环（随 registry ctx 存活，RPC 读面的数据源）
import kdxlogger;

namespace Knodax {

// 帧循环各 system + renderSystem 定义（2026-09-02 编译提速 A 方案）：system 体移出
// 接口 TU——BMI 只含 renderSystem 声明与 context struct；本单元是叶子边。
// 🔴 本单元只认识 `frame_hooks` 的**两个通用槽**（preCamera / postCamera），不认识物理
// （阶段 2 前这里是硬编码的 `physics_input` / `physics` 两条 + `import physics_scene;`，
//  那条边就是 docs/物理模块化_plan.md §3 第一行闭包规则要守的东西）。谁占槽由组合根决定。

/**
 * 场景整体时间旋转（SceneSpin）：angle += dt * speed；matrix = rotate(axis, angle)。
 * speed = 0 → 直接返回，matrix 不更新（configs/scene.lua 的 spin 开关，main
 * 启动期转成 speed）。现状承载"全场景同一旋转"（renderListSystem 乘进各
 * MVP）；per-entity 旋转需求出现时改写 Transform 组件，结构同构，无需二次重构
 *（ecs_compliance_review E4.1）。
 *
 * 帧驱动门（`spin_frame_angle` ≠ 0，默认关）：门开走 angle = 帧号纯函数
 * （frameDrivenSpinAngle，单测钉），dt 累积停用——时域判据要跨进程渲染**同一帧序列**，
 * dt 累积随帧时长漂、测不出可复现的数（tools/imgqa/temporal.cpp 头注释）。
 * 门红线：frameAngle = 0（默认）时本分支不进，门关路径与今天逐位相同。
 * T1b-1：帧驱动路径不再各自 ++，一律只读 `ft.stepIndex`（帧内唯一模拟步号）；
 * dt 累积路径仍吃 `ft.dtSeconds`（deterministic 档已是固定步长）。
 * @param rg registry（读写 SceneSpin / SceneLightClock / SceneAnimation）
 * @param ft 本帧唯一时间输入（读 stepIndex / dtSeconds）
 */
void animationSystem(entt::registry& rg, const Knodax::FrameTime& ft,
	const Knodax::AssetTable& assets, Knodax::RenderListState& state) {
	const uint64_t stepIndex = ft.stepIndex;
	auto& spin = rg.ctx().get<SceneSpin>();
	// SceneSpin 更新（两条互斥路径都不 return）——B1b 后面还有调色板装配，不能在
	// spin.speed==0（出厂静止档）时提前退出。
	if (spin.frameAngle != 0.0f) {  // 帧驱动门（默认 0 = 关）
		spin.stepIndex = stepIndex;
		spin.angle = frameDrivenSpinAngle(spin.frameAngle, spin.stepIndex);
		spin.matrix = glm::rotate(glm::mat4(1.0f), spin.angle, spin.axis);
	} else if (spin.speed != 0.0f) {
		spin.angle += spin.speed * ft.dtSeconds;
		spin.matrix = glm::rotate(glm::mat4(1.0f), spin.angle, spin.axis);
	}

	// 点光绕圈：帧号驱动（与墙钟无关），同一帧号同一位置。放在任何 return 之前，
	// 这样后面动画门关的早退不会跳过它。带 orbit 的灯直接改写 Light.position，
	// 下游每帧从 Light 组件填 GpuLight，因此无需改渲染路径。没有绕圈灯时只是空循环。
	auto& clock = rg.ctx().get<SceneLightClock>();
	clock.stepIndex = stepIndex;  // 只刷新读取面，不再自增
	updateRigidMotions(rg, stepIndex);  // D 批刚性激励（接缝在 rigid_motion 模块）
	rg.view<Light>().each([&](Light& L) {
		if (L.orbit)
			L.position = lightOrbitPosition(*L.orbit, stepIndex);
		// 跳变激励：到达该步就换成新位置，之后不再动（解析期保证与 orbit 互斥）。
		if (L.step)
			L.position = lightSteppedPosition(L.position, *L.step, stepIndex);
	});

	const auto* tlasSnapshot = rg.ctx().find<RtgiTlasSnapshot>();
	const bool rtPositionsNeeded = tlasSnapshot != nullptr && tlasSnapshot->refitActive;
	const uint32_t slotCount = rg.ctx().get<NextObjectSlot>().next;
	auto* anim = rg.ctx().find<SceneAnimation>();
	// D 批（债-35 ②）：在清空**之前**把上一帧调色板/偏移搬到 prev*，并快照对象矩阵。
	// 本函数位于 animation 相位、renderListSystem 位于其后的 renderlist 相位 ⟹ 此刻
	// state.matrices / jointPalettes / paletteOffsetBySlot 里还装着**上一帧**的值，正是 prepass
	// 要的"上一帧"形态。palette 走 swap（O(1)、零新分配），矩阵一次 assign（仅门开）。
	// 门关（默认）= 三件不碰、保持空 ⟹ 零分配零命令（逐位不变的构造性保证）。
	// 🔴 债-212：快照的总门是 velocityObjectMotion **单独**，不再 ⊗ animation.enabled。
	// 物理球 / RigidMotion 箱子没有骨骼，animation.enabled=false 时照样需要物体速度；
	// 旧写法把它们排除在外，等价于「非蒙皮动对象永远只有相机速度」。
	if (anim != nullptr && anim->velocityObjectMotion) {
		state.prevJointPalettes.swap(state.jointPalettes);
		state.prevPaletteOffsetBySlot.swap(state.paletteOffsetBySlot);
		state.prevMatrices = state.matrices;
		// absolute 世界矩阵 = moved 判据的真相源（不随渲染原点跳；理由见 render_list.cppm）。
		// 🔴 时序：physics 钩子在 postCamera（本 system 之前）已写好本帧 tf.absolute，而
		//   prevAbsoluteMatrices 此刻还装着**上一帧**的值 ⟹ 先比后换，顺序反了就恒判 moved=false。
		snapshotMovedObjects(rg, slotCount, state.prevAbsoluteMatrices, state.movedSlots);
	}
	// 骨骼动画 B1b：本帧调色板状态每帧清空/重填。门关（无 SceneAnimation ctx / enabled=false）
	// 只做清空 ⟹ 写端把整区清 0、ObjectSkin.jointCount 保持 0，逐位不变。
	state.jointPalettes.clear();
	// C1：CPU 蒙皮 position 列表每帧清空；只有「动画门开 ∧ TLAS refit 在场」才有消费者，
	// 门关/无蒙皮 = 空 vector，零分配（逐位不变的构造性保证，同 jointPalettes 的纪律）。
	state.skinnedPositions.clear();
	state.paletteOffsetBySlot.assign(slotCount, Knodax::kNoPaletteOffset);
	if (anim == nullptr || !anim->enabled)
		return;

	// 时间推进（两条互斥路径，与 SceneSpin 同 discipline；本体在 animation_instance）：
	//   frameDriven → 步号纯函数，跨进程同步号同一姿态（时域截图判据的前提）；
	//   否则       → dt 累积 × speed（交互档，墙钟相关）。
	// 🔴 一帧一次，**不**挪进下面的实体循环：dt 路径每条实例各推一次会让全局时间随实例数漂。
	advanceAnimationClock(*anim, ft);

	auto* logger = KDXLogger::getInstance();
	rg.view<Knodax::MeshRef>().each([&](const entt::entity e, const Knodax::MeshRef& ref) {
		if (ref.objectSlot >= slotCount)
			return;
		const auto& asset = assets.get(ref.asset);
		if (asset.skeletalIndex == kInvalidIndex || asset.jointCount == 0 || asset.skinIndex < 0)
			return;  // 非蒙皮实例：paletteOffsetBySlot 保持哨兵 ⟹ jointCount=0
		const auto& bundle = assets.getSkeletalData(asset.skeletalIndex);
		// 切片简化：同一模型多 primitive 会各算一份调色板（Fox 只有 1 个 primitive）。
		// 按 (skeleton, clip, time) 缓存可去重，本批不优化。
		if (static_cast<size_t>(asset.skinIndex) >= bundle.skeletons.size()) {
			if (logger) logger->error("animation: objectSlot {} asset {} skinIndex {} 越骨架表",
				ref.objectSlot, ref.asset, asset.skinIndex);
			return;
		}
		// 逐实例取值（P3-play）：缺 AnimationState 组件 ⟹ 全局 clipName/time/loop=true，
		// 与本刀之前的算式逐字相同（旧场景不挂组件 = 分岔点根本不命中）。
		const InstanceAnim ia = resolveInstanceAnimation(rg, e, *anim, ft);
		// clip 解析：空名 = 第一个 clip；按名字找不到 = 点名错误 + 该实例退回 rest（启动
		// 预检本应先拦下，这里仍防御，不崩、不静默画成另一段动画）。
		const AnimationClip* clip = pickAnimationClip(bundle, ia.clipName);
		if (clip == nullptr) {
			if (logger) logger->error("animation: objectSlot {} asset {} 找不到 clip '{}'，退回绑定姿态",
				ref.objectSlot, ref.asset, ia.clipName);
			return;
		}
		markInstanceFinished(ia, *clip);  // 一次性片段（loop=false）越过末帧 ⟹ 组件 finished=true
		auto palette = sampleInstancePalette(bundle, bundle.skeletons[asset.skinIndex], *clip,
			ia.time, ia.loop, ref.objectSlot, ref.asset, logger);
		if (!palette)
			return;  // 采样/合成失败已由 sampleInstancePalette 点名，该实例整只退回无蒙皮
		if (state.jointPalettes.size() + palette->size() > kSceneDataJointPaletteCapacity) {
			// 不半蒙皮：该实例保持哨兵（jointCount=0），整实例退回无蒙皮路径；响亮点名。
			if (logger) logger->error(
				"animation: 关节调色板容量 {} 溢出——objectSlot {} 需 {} 条，当前已占 {}；"
				"启动预检应拦下，请检查场景实体×关节数",
				kSceneDataJointPaletteCapacity, ref.objectSlot, palette->size(),
				state.jointPalettes.size());
			return;
		}
		const uint32_t offset = static_cast<uint32_t>(state.jointPalettes.size());
		state.paletteOffsetBySlot[ref.objectSlot] = offset;
		state.jointPalettes.insert(state.jointPalettes.end(), palette->begin(), palette->end());
		// C1：CPU position-only 蒙皮，与光栅蒙皮吃**同一份** palette（只是第二份公式，
		// 单测钉住）。没有 RT 消费者 / 没有 CPU 平行数组 = 不分配、不上传。
		appendCpuSkinPositions(ref.objectSlot, ref.asset, asset, *palette, rtPositionsNeeded,
			state, logger);
	});
}

/**
 * 聚合全部 Bounds 组件 → SceneBounds context（unionBoundsSphere 逐个合并，空场景 =
 * radius 0）。现状场景静态（Bounds 仅导入期写入），每帧重聚合为未来动态场景
 * 变更留接缝。
 * @param rg registry（遍历 Bounds view，写 SceneBounds）
 */
void boundsSystem(entt::registry& rg) {
	rg.ctx().get<SceneBounds>() = aggregateSceneBounds(rg);
}

/**
 * 投影 system 定义（接口声明、搬家理由与门红线 → ecs.cppm）。
 *
 * 🔴 函数体内的**语句顺序就是本批的裁决**（near/far → proj → 粒度 → 原点 → view），
 * 它把「先有粒度、再有原点、再有 view」从注释契约变成词法顺序。调换任意两段的后果
 * 不是「图变」而是「门关照绿、门开静默错位」，所以判据住在 tests/test_render_origin.cppm
 * 的闭式用例（不是截图锚）。
 * @param rg registry（读 Camera/SceneBounds/RenderExtent，写 RenderOrigin / ViewProjection）
 */
void projectionSystem(entt::registry& rg) {
	// 批 14.3：宽高比取**渲染**网格。按窗口比例算投影、按渲染网格铺像素 = 各向异性拉伸。
	auto& extent = rg.ctx().get<RenderExtent>();
	const auto& camera = rg.ctx().get<Camera>();
	const auto& sceneBounds = rg.ctx().get<SceneBounds>();
	// 渲染原点：本 system 是它的**生产者**（批 5 第 1 刀，原 originSystem 搬进来），
	// 消费者（本 system 自己的 view、后面的 taaSystem / renderListSystem）读的都是本帧这份。
	auto& origin = rg.ctx().get<RenderOrigin>();
	auto& viewProj = rg.ctx().get<ViewProjection>();

	// ── ① 自适应 near/far ──
	// 距离判据的**输出**是 float 深度界（near/far 住 float），但**减法必须在 double 域**
	//（债-151 同族，2026-10-26）：`camera.position` 是绝对层 double，旧写法先把它收窄成
	// float32 再减 `sceneBounds.center` ⟹ 一个几米长的距离被掺进 0.0625 m 的量化误差
	//（|p| = 1e6 处 float32 的 ULP），而 near/far 正是要**贴着**场景包围球收的。
	// 债-219 刀D 起 `SceneBounds::center` 的生产路径（`registerScene` → `unionBoundsSphere`）
	// 也全程 double（不再收窄 float）⟹ 这里减的是真 double 世界坐标；本条同时保证距离
	// 运算本身不再额外收窄。
	// 🔴 两项都是**绝对量**、rebase 根本不碰它们 ⟹ 开/关两态 near/far 逐位相同
	// （裁决与凭据 → docs/相对坐标地基_plan.md §3 批 4「裁决一」；不许顺手减原点，
	//  反向半边由 tests/test_view_light_rebase.cppm 的 near/far 不变性断言守着）。
	float nearPlane = camera.nearPlane;
	float farPlane = camera.farPlane;
	if (sceneBounds.radius > 0.0f) {
		const double dist = glm::length(camera.position - sceneBounds.center);
		// 🔴 **下限 = 5 m，是旧世界物理值的 ×100**（2026-11-17 世界归一到米 + 实测修正，
		//    `docs/world_units_plan.md` §6.3）。旧 1:100 微缩世界里 `0.05 单位` 的实际近平面
		//    就是 **5 m**，而那一档的深度精度是整条 GI 链的调参基准；归一后先按"5 cm 本意"留
		//    0.05，实测**深度精度掉 100 倍**：W 机位交付面 GI 的 dcr 0.0182→0.0021（−88%），
		//    单变量把近平面回 5 m 后回到 0.0088，再把 tMin 回 10 cm 才逐项到 0.0183 ⟹ 5 cm
		//    在本景不可用。近平面 5 m 对 174 m 外景是合理值（相机高 4–6 m；<5 m 的近处道具被裁，
		//    这是与旧图一致的取舍）。
		//    ⚠ 想真正打开近平面（<5 m）需要**换深度约定**（reversed-Z），不是调这枚数；那是另一批，
		//      不在世界单位归一里做。
		//    ⚠ 不许为了"看起来更物理"把它改回 0.05：实测那份的 GI 是坏的（见上面读数）。
		//    5 m 是**本景物理值**，不是普适常数：按场景半径比例表达（0.05 单位 / 1.1626 = 0.043），
		//    否则半径 <5 m 的合成场景会 near>far（test_render_origin 当场红）。
		constexpr float kNearFloorRadii = 0.043f;  // 5 m / 116.26 m（旧世界 0.05 单位 / 1.1626）
		nearPlane = std::max(kNearFloorRadii * sceneBounds.radius,
			static_cast<float>(dist - sceneBounds.radius));
		farPlane = static_cast<float>(dist + sceneBounds.radius);
	}
	// ── ② 投影矩阵 + 实际生效深度界写回（级联切分用；自适应值不等于 camera.nearPlane/farPlane，
	// 外部若直接拿 camera 的会切错分界）──
	// 唯一构造 = camera::composeProj（编辑器拾取吃同一枚，见该函数注释；本行只是换调用形式，
	// 参数与 glm::perspective 逐位相同）。
	viewProj.proj = composeProj(camera.fov,
		static_cast<float>(extent.width) / static_cast<float>(extent.height),
		nearPlane, farPlane);
	viewProj.nearPlane = nearPlane;
	viewProj.farPlane = farPlane;

	// ── ③ 渲染原点（门关早退；门开 = 期望原点 snap 到粒度）──
	if (origin.enabled) {
		// 粒度 = rebaseSnapGranularity(本帧四级纹素)，三个环节全吃现成函数（接缝注释里写了
		// 为什么不许另推闭式、为什么喂单位 view）。期望原点 = 相机位置本身（债-85 ①：决定
		// float32 抖动量级的是相机离原点多远 ⟹ 把原点搬到相机就是这笔工作的全部收益）。
		const double granularity = rebaseOriginGranularity(viewProj.proj, nearPlane, farPlane);
		// 🔴 NaN 必须响亮 throw：NaN 原点会一路灌进 cameraView 的平移列 ⟹ 整个场景被裁掉、
		// 不报任何错（相机凭空消失），那是本项目最难查的形态。判据取「非正 / 非有限」而不是
		// `== NaN`：rebaseSnapGranularity 的非法输入语义就是 NaN，而 0 粒度会让 snap 退化成
		// 不 snap（正是那条护栏点名要拦的静默退化），两者都不许往下走。
		if (!(granularity > 0.0) || !std::isfinite(granularity))
			throw std::runtime_error(
				"coordinate.rebase = true 但本帧算不出原点吸附粒度（rebaseSnapGranularity 给出 "
				"NaN / 非正值 ⟹ 级联纹素坏到选不出格距，通常是 near/far 退化）——宁可进程退出，"
				"也不拿 NaN 原点渲染（相机凭空消失、无报错）；关掉 configs/runtime.lua 的 "
				"coordinate.rebase 即回到门关态（出厂默认已是门开，门关是归因对照态）");
		origin.position = snapOriginToGranularity(camera.position, granularity);
	} else {
		origin.position = glm::dvec3{0.0};  // 门关：减法恒等，交付图逐位不变
	}

	// ── ④ view（🔴 必须在 ③ 之后：它吃的就是刚写好的那份原点）──
	viewProj.view = cameraView(camera, origin.position);
}

/** 本帧投影抖动的来源与数值（TAA / FSR / dev-only GT 参考采样 / 关）。 */
struct FrameJitter {
	glm::vec2 px{0.0f};
	bool active = false;
};

/**
 * 按优先级选本帧子像素抖动来源（拆出 = `taaSystem` 的认知复杂度余量，且把「谁提供抖动」
 * 这条判据收在一处）：TAA 在 = 原路径（周期 16 / `taa.jitter_scale`）；否则 FSR 要抖动 =
 * vendor 周期 + 满幅；否则 `taa.jitter_only_period > 0` = dev-only GT 参考采样（同满幅、
 * 周期 = 该值）；都没开 = 不抖（`active=false`，调用方连 `applyProjectionJitter` 都不调）。
 * @param env 本帧 SceneEnv（读 taaEnabled / fsrJitter / fsrJitterPeriod / taaJitterOnlyPeriod / taaJitterScale）
 * @param frameIndex 渲染帧号（`ft.frameId`；相位跟渲染帧）
 * @return 抖动像素量 + 是否启用
 */
FrameJitter frameJitterFor(const SceneEnv& env, uint32_t frameIndex) {
	if (env.taaEnabled)
		return {taaJitterPixels(frameIndex, env.taaJitterScale), true};
	if (env.fsrJitter)
		return {taaJitterPixels(frameIndex, 1.0f,
			env.fsrJitterPeriod ? env.fsrJitterPeriod : kTaaJitterPeriod), true};
	if (env.taaJitterOnlyPeriod > 0u)
		return {taaJitterPixels(frameIndex, 1.0f, env.taaJitterOnlyPeriod), true};
	return {};
}

/** 4×4 矩阵逐元素相等（un-jittered camera 静止判据；NaN 也按不等处理）。 */
bool sameMat4(const glm::mat4& a, const glm::mat4& b) {
	for (int c = 0; c < 4; ++c)
		for (int r = 0; r < 4; ++r)
			if (!(a[c][r] == b[c][r]))
				return false;
	return true;
}

/**
 * TAA 帧间 system（批 12.6；顺序 = projection 之后、renderlist 之前）。
 *
 * 干三件事：① 把亚像素抖动注进 `ViewProjection::proj`（未抖那份存 projUnjittered）；
 * ② 判本帧历史可用性（首帧 / resize / 相机跳切 ⇒ false ⇒ shader 逐位旁路）；
 * ③ 算本帧 scene data 载荷（上一帧**抖动后** viewProj + 全场景刚体运动补偿矩阵）并推进簿记。
 *
 * 批 4 第一刀改的是 ③ 里那条运动补偿：它现在除了自旋比，还**精确复合两帧渲染原点之差**
 * （`RenderOrigin::position` 与本 system 上帧尾记的 `TaaState::prevOrigin`）。原因与
 * 「为什么修 motion 而不是修 prevViewProj」的裁决写在下面 ③ 的注释里，闭式推导在
 * coordinate_rebase.cppm::motionWithOriginShift。
 *
 * **门红线**：`env.taaEnabled == false` 时完全不碰 `proj`（不是「加 0」而是不调用）
 * ⇒ 下游 objectMvps / @64 / 剔除 逐位不变。
 * **门关（`coordinate.rebase = false`，需显式 `--set` 才到达）红线**：原点恒 (0,0,0) ⇒ 原点差恰为零 ⇒
 * motionWithOriginShift 逐位返回自旋比 ⇒ 载荷与改前逐位相同。出厂默认已是门开（2026-10-26 翻），
 * 这条早退分支因此**不是出厂路径**——它是阴影/时域归因的对照态，别当死码删。
 *
 * 抖动为什么加在 proj 而不是各消费方：见 ViewProjection::jitterPx 注释（一处抖，
 * 深度缓冲与所有重建该深度的消费者自动同口径）。
 *
 * T1b-1：抖动相位仍跟**渲染帧** `ft.frameId`（每渲染帧必须换相位，跟步号会退化）；
 * 因此顶部 `taa.frameIndex = ft.frameId`，末尾不再 ++。
 * @param rg registry（读 SceneEnv/SceneSpin/Camera/WindowExtent/SceneBounds/ViewProjection/
 *        RenderOrigin，读写 TaaState）
 * @param ft 本帧唯一时间输入（只读 frameId）
 */
void taaSystem(entt::registry& rg, const Knodax::FrameTime& ft) {
	auto& viewProj = rg.ctx().get<ViewProjection>();
	auto& taa = rg.ctx().get<TaaState>();
	taa.frameIndex = ft.frameId;  // 抖动相位跟帧，不跟步号
	const auto& env = rg.ctx().get<SceneEnv>();
	const auto& spin = rg.ctx().get<SceneSpin>();
	const auto& camera = rg.ctx().get<Camera>();
	// 批 14.3：jitter 幅度按像素计、历史可用性的"尺寸变了没"，两者都必须落在**渲染**网格上。
	const auto& extent = rg.ctx().get<RenderExtent>();
	const auto& bounds = rg.ctx().get<SceneBounds>();
	// 渲染原点（相对坐标批 4 第一刀）：**本帧**那份。批 5 第 1 刀起生产者是 projectionSystem
	// 自己（帧序 camera→…→projection→taa，本 system 排在它之后 ⟹ 读到的必是本帧终值；
	// 原点在 projectionSystem 内部还要晚于 view 吗？不 —— view 也在那函数里、写完原点才算，
	// 所以本 system 看到的 view 与本帧原点是同一份）。
	// 门关恒 (0,0,0) ⟹ 下面 motion 的原点差项恰为零 ⟹ 逐位退化回纯旋转式子。
	const auto& origin = rg.ctx().get<RenderOrigin>();

	viewProj.projUnjittered = viewProj.proj;  // projectionSystem 刚写的就是未抖那份
	const glm::ivec2 now{static_cast<int>(extent.width), static_cast<int>(extent.height)};
	// TAA 的簿记与跳切判据住在 float 域（TaaState::prevCamPos 是 vec3、cameraJumps 的
	// 位移阈值是 float 容差）：绝对层相机位在这里**显式收窄**后交给它，算式与收窄前逐位
	// 相同。⚠ 这里收窄的是**相机位姿**（绝对层数值，与原点无关），不是世界坐标 ——
	// 「上一帧的世界与本帧不是同一个空间」那件事由下面的 payloadMotion 承担
	// （docs/相对坐标地基_plan.md §4 表首行）。
	const glm::vec3 camPos{camera.position};
	const auto forward = cameraForward(camera);

	// ① 抖动注入（关 = 不调用 applyProjectionJitter ⇒ proj 逐位不变）
	//
	// 批 14.5 第四批：抖动与「谁做时域滤波」**解耦**——此前它和 AO 施加点一样被硬编码成
	// TAA 专属（`env.taaEnabled` 一关投影就不抖），而 FSR3-upscaler 是**抖动相机**升频器，
	// 无抖动的输入不在它的设计点上。
	//
	// **TAA 在 = 一切走原路**（周期 kTaaJitterPeriod=16、幅度 env.taaJitterScale）
	// ⟹ TAA 档逐位不变（本文件头那条门红线的加强版：不只是关的时候不变，开着也不能被我改坏）。
	// 只有「TAA 不在而 FSR 要抖动」才用 vendor 的相位数与**满幅**（±0.5px = 设计点，
	// 不是 taa_jitter_scale——那个是 TAA 的调参旋钮，拿它当 FSR 的实验变量等于两个旋钮互相决定）。
	const auto jitter = frameJitterFor(env, taa.frameIndex);
	viewProj.jitterPx = jitter.px;
	if (jitter.active)
		viewProj.proj = applyProjectionJitter(viewProj.proj, viewProj.jitterPx,
			{static_cast<float>(extent.width), static_cast<float>(extent.height)});

	// ② 历史事件与可用性（判据本体 = historyEventsFor / invalidatesTemporalHistory 纯函数，
	// 单测覆盖）。**帧序契约**：本段必须在推进簿记之前算（用的还是上一帧的值）。
	// 事件位集是**全消费者单一来源**（TAA/去噪尾/ReSTIR/FSR 经 CPU 快照读同一份）；
	// 原点用 dvec3 精确比较（prevOrigin 与 position 本就是 dvec3，收窄成 float = 每帧误报）。
	// 材质修订号：读 SSOT `MaterialEpoch` ctx（缺 ctx = 未接线场景，按 0）；与上一帧不等
	// 只产生单帧 `MaterialEpoch` 通知脉冲（帧尾簿记推进后下一帧自动回落）。
	const auto* materialEpoch = rg.ctx().find<MaterialEpoch>();
	const uint64_t curMaterialEpoch = materialEpoch != nullptr ? materialEpoch->value : 0u;
	taa.historyEvents = historyEventsFor(taa.frameIndex, taa.prevExtent, now, taa.prevCamPos,
		camPos, taa.prevForward, forward, bounds.radius, taa.prevOrigin.value,
		origin.position.value, taa.prevMaterialEpoch, curMaterialEpoch);
	// TAA 自己的门 = aa 开关 **且** 事件不失效。去噪尾/ReSTIR/FSR 只吃后半条（不看 aa：
	// 它们在 aa=off 下也跑，不能继承 TAA 的开关）。
	taa.historyValid = env.taaEnabled && !invalidatesTemporalHistory(taa.historyEvents);
	taa.denoiseHistoryValid = !invalidatesTemporalHistory(taa.historyEvents);
	// 水面静水档时域累积的静止判据：本帧未抖相机矩阵与上一帧逐位相同（含渲染原点平移）。
	taa.payloadCameraStatic = sameMat4(viewProj.view, taa.prevView)
		&& sameMat4(viewProj.projUnjittered, taa.prevProjUnjittered);

	// ②b 本帧权重（scene data @723584.x = taaParams.x）**不经 TaaState**：批 13.14b 删掉
	// 静态机位权重提升（static boost）后 taaSystem 不再产出 feedback，载荷直接取
	// env.taaFeedback（写载荷处 = `render_list_impl.cppm::fillTaaData`，它拿得到 env）。
	// ⚠ 方向红线：它是**本帧权重**（taa.frag: lerp(clipped, cur, x)）⟹ **调小 = 更信历史**。

	// ③ 本帧载荷。prevViewProj = 上一帧**抖动后** proj·view —— 口径必须跟历史图的
	// **内容**一致：taa_hist 由 taa_out 逐像素 1:1 拷来，而 taa_out 的颜色输入是抖动投影
	// 渲的 ⇒ 历史图按「第 t 帧抖动后」的屏幕系索引。存未抖那份会让采样点系统性偏掉
	// -jitter_t（±0.5px 且每帧随机变），静止机位下也照样搅动历史。批 12.6 T4 实测抓到：
	// S1/S2 = 0.48×（开滤波逐帧差反而**翻倍**，闭式该是 3.95×）。
	// ⚠ 旧注释写的「两侧口径统一 ⇒ 历史查找位不漂 jitter」是把「历史图是像素中心对齐的」
	// 误读成「历史图在未抖网格里」——像素中心对齐 ≠ 未抖网格对齐。
	// 🔵 **批 13.5 补充（读改动前必读）**：本裁决**仍然成立、未被反转**——本字段至今产出
	//   **抖动网格**上的坐标。变的是**下游**：历史图自 13.5 起住在**基空间**（输入侧已
	//   un-jitter），故 shader 拿到抖动网格坐标后要**减一帧内容位移 c_{t−1}** 才落到基网格
	//   （`taa.frag.slang` 的 prevUv 修正）。⟹ **两处必须成对**：把本字段改成未抖 = 采样点
	//   少减一次 c_{t−1} = 系统性偏 c_{t−1}（静止机位 0.667px 游动原样回来）。
	//   若将来改存未抖那份，**必须同时删掉 shader 侧的减法**，二选一，不可都做也不可都不做。
	// motion = prevSpin·inverse(curSpin)：把「本帧世界坐标」刚体搬回「上一帧世界坐标」
	// ——本项目全场景共用一个旋转矩阵，所以一条 mat4 就是**精确**补偿（不是近似）。
	// 🔴 批 4 第一刀：那条纯旋转式子只在**渲染原点不动**时才够。原点每移动一次，上一帧的
	// 「世界」与这一帧的「世界」就不是同一个空间（差 O_t − O_{t−1}），静止场景会被判成运动
	// ⟹ 历史被丢、时域噪声回来。正解 = 把两帧原点差精确复合进 motion（闭式推导
	// → coordinate_rebase.cppm::motionWithOriginShift），门关 ΔO = 0 ⟹ 逐位退化回上面那条。
	// ⚠ **原点那一项不受 `taaMotionCompensation` / `historyValid` 门控**，这是刻意的：
	// velocity.frag → FSR 那条链**不吃 historyValid**（每帧照算照输出），重定位当帧不能靠
	// 「丢弃历史」蒙过去。门关两者重合（ΔO = 0）⟹ 门红线（关 = 逐位不变）自动成立。
	// 🔴 **prevViewProj 这一侧刻意不修**（本批的口径裁决，二选一，两边都做 = 位移算两遍）：
	//   选 motion 承担的理由 = ① motion 的语义本来就是「本帧世界 → 上一帧世界」，原点差正是
	//   这个映射的一部分，加在这里名实相符；② prevViewProj 的语义是「渲染出历史图的那个矩阵」，
	//   与历史图内容**同口径**（上面批 12.6 T4 实测钉死的那条），改它 = 让那个字段说谎，而
	//   它同时被 taa.frag / velocity.frag / ssr 三条消费者读，一处改三处漂；③ shader 侧
	//   「prevViewProj 抖动后 ⟺ 必须减 c_{t−1}」是成对红线，动 prevViewProj 就要重推那三条。
	//   另一条（CPU 侧把 prevViewProj 修正成相对本帧原点）为什么没选：它把「坐标系」这件事
	//   塞进「内容指纹」字段，且要求所有 prevViewProj 消费者都理解这层修正 —— 射程比 motion
	//   大得多，而本批只被授权动 motion。
	taa.payloadPrevViewProj = taa.prevViewProj;
	taa.payloadPrevContentShift = taa.prevContentShift;
	// 🔴 自 2026-11-11 起本条**不再**与 `taa.historyValid` 合取：`payloadMotion` 的消费者
	// 不止 TAA——`velocity.frag`（FSR / 厂商去噪器的 IN_MV）与 SSR 都读它，而这两条在 `aa=off`
	// 下照样跑。旧式 `env.taaMotionCompensation && taa.historyValid` 在 aa=off 时恒为假 ⟹
	// 场景自旋（`scene.spin`）在速度场里**整段丢失**，厂商去噪器会把静止表面判成运动。TAA 自己在
	// historyValid=false 时直接输出本帧，不看 motion，所以去掉后半条对 TAA 逐位无影响。
	const glm::mat4 spinRatio = env.taaMotionCompensation
			? taa.prevSpin * glm::inverse(spin.matrix)
			: glm::mat4{1.0f};
	taa.payloadMotion = motionWithOriginShift(spinRatio, taa.prevOrigin, origin.position);
	// 债-211：renderListSystem 排在本 system 之后，届时 prevOrigin 已被 ④ 推进成当前帧原点；
	// 先把上一帧原点存进载荷，供 `fillRtgiParams` 算 `prevRtgiGridShift`。
	taa.payloadPrevOrigin = taa.prevOrigin;
	// 重投影消融门（`taa.reprojection`，默认 true = 本分支不进 = 逐位今天）。
	// 关 = 三份载荷联合改成本帧恒等形态：prevViewProj := **本帧抖动后** viewProj（此刻
	// viewProj.proj 已含本帧 jitter，与 @64 的 invViewProj 配套）+ 位移清零 + motion 单位阵
	// ⟹ shader 端 prevUvBase ≡ baseUv（world 由 (baseUv, depth) 经 invViewProj 重建、再被
	// 同一矩阵投影回去，浮点上也是同一对矩阵，采样点落回**同基位置**）。
	// 相机运动激励下历史错位 = 每帧像素位移 ⟹ 读数必须显著变差（temporal-motion 的 M3
	// 阳性锚点）；静止机位下 prevViewProj ≡ 本帧矩阵 ⟹ 关与不关逐位相同。
	// ⚠ 勿与 `motion_compensation` 混淆：那条只关 prevSpin 场景旋转补偿，相机动、spin 关
	//   时它是恒等阵 = 消融无效（这正是 temporal-motion 从 spin 换相机激励后必须新增本门
	//   的原因，见 tools/imgqa/temporal_motion.cpp 头注释）。
	// ⚠ 本门**连原点差一起抹掉**（motion := 单位阵，不是 motionWithOriginShift(I, …)）：
	//   本门的语义是「完全不重投影」= prevUv ≡ baseUv，留着 ΔO 就不是消融而是换算法。
	//   门开态下这条会让 velocity 在重定位当帧给出假静止 —— 那是本门应有的行为（它与
	//   `coordinate.rebase` 不同时开；批 5 立图像级判据时若要同开需重审这一行）。
	if (!env.taaReprojection) {
		taa.payloadPrevViewProj = viewProj.proj * viewProj.view;
		taa.payloadPrevContentShift = glm::vec2{0.0f};
		taa.payloadMotion = glm::mat4{1.0f};
	}

	// ④ 簿记推进（必须在 ②③ 之后；下游 renderListSystem 读的是 payload*）
	// 存**抖动后**那份（此刻 viewProj.proj 已含本帧 jitter）⇒ 下一帧拿到的正是
	// 「渲染出这张历史图的那个矩阵」。门关时 proj 未被碰过 ⇒ 与未抖那份逐位相同 ⇒
	// 门红线（关 = 基线逐位不变）自动成立，jitter_scale=0 时同理。
	taa.prevViewProj = viewProj.proj * viewProj.view;
	// 外部参考实现的 CommonSettings 要**非抖动**矩阵 + 独立 jitter 值；这两个字段与 prevViewProj
	// 同刻推进，保证下一帧去噪尾看到的「上一帧」与 TAA 看到的是同一帧。
	taa.prevView = viewProj.view;
	taa.prevProjUnjittered = viewProj.projUnjittered;
	taa.prevJitter = viewProj.jitterPx;
	// 内容位移与 prevViewProj **同生同灭**：它俩是同一件事（「渲染出上一帧那张图的变换」）
	// 的矩阵表达与平移表达。TAA 关 / jitter_scale=0 ⇒ jitterPx = 0 ⇒ c = 0 ⇒ 减法逐位恒等。
	taa.prevContentShift = contentShiftPx(viewProj.jitterPx);
	taa.prevSpin = spin.matrix;
	// 渲染原点（批 4 第一刀）：与 prevSpin 同位推进 —— 下一帧的 motion 要用「上一帧在哪个
	// 空间里渲染」这一件事。门关 origin.position 恒 (0,0,0) ⇒ 本行写的是逐位零 ⇒ ΔO 恒 0。
	// 债-219 刀B：两枚原点身份不同（SpaceRender vs SpacePrev），跨身份赋值必须显式构造
	// ——这一行就是把「这是上一帧的空间」写出来的地方。
	taa.prevOrigin = Origin<SpacePrev>{origin.position.value};
	taa.prevCamPos = camPos;
	taa.prevForward = forward;
	taa.prevExtent = now;
	taa.prevMaterialEpoch = curMaterialEpoch;
	// T1b-1：不再 ++ —— 相位由本帧开头的 ft.frameId 单一来源给出。
}


/**
 * 每帧一条 system（执行顺序 = 本向量序，即数据流契约）。
 *
 * 表**不是**手写的：条目由 `framePhaseOrder(...)` 返回的相位逐个映射而来（顺序的唯一真相源
 * 在 `frame_hooks`，见下面 renderSystem 里的构造点），新增一个相位 = 改 frame_hooks +
 * 本文件的 switch 各加一处，两者都是显式改动，漏一个都编不过 / 立刻少一条 system。
 */
struct FrameSystem {
	std::string_view name;  // profiler zone 标签（可选 system 的名字取自 hook 的 name，不写死在本文件）
	// T0：system 收到的是本帧唯一的、不可变的 FrameTime，不再各自收一个裸 dt
	std::function<void(entt::registry&, const Knodax::FrameTime&)> fn;
};

namespace {

/** texel 回读金丝雀单次触发（git:docs/archive/heap_texture_research.md §12.7 ②）：
 * texel_canary=N（帧号，默认关）——帧 N 的 drawFrame 前重读白纹理已知 texel 比对，
 * 纹理 BO 死 = 立即报错（GPU 侧 UAF 签名，ASan 全盲；诊断路径单次 GPU 停顿，
 * 正常路径零影响）。texel_canary = configs/diagnostics.lua（原 KDX_TEXEL_CANARY
 * env 2026-09-08 转配置）。触发时机 = 本帧 drawFrame 前（waitForIdle 已在函数内
 * 排空 in-flight）；fired 由调用方持有，保证至多触发一次。 */
void texelCanaryOnce(bool& fired, uint64_t canaryFrame, uint32_t frame,
	Knodax::Renderer& renderer, const Knodax::AssetTable& assets) {
	if (fired || frame < canaryFrame) {
		return;
	}
	fired = true;
	texelCanaryCheck(renderer.getResourcesRef(), assets, renderer.getDeviceContextRef(),
		renderer.getGraphicsCommandPoolRef(), frame);
}

/** GPU fault masked 轮询一拍（device_fault；`diagnostics.fault_poll` 门在调用方读，
 * 关时连 device 都不取 = 零 Vulkan 调用）。挂在 drawFrame 前 = 本帧之前所有已提交工作的
 * fault 在这一拍收；timeout=0 不阻塞。抽成函数而非内联 if：renderSystem 的认知复杂度
 * 已贴上限（style-check 点名），且"门 + 动作"这对语义本来就该有个名字。 */
void faultPollTick(Knodax::Renderer& renderer, bool faultPoll) {
	if (!faultPoll)
		return;
	// zone = 本通路自身成本的量具：帧墙钟的 run-to-run 带 ~1ms（VVL 下 CPU-bound），
	// 而一次 timeout=0 的查询是 µs 级，拿 frame_p50 的 A/B 永远"分辨不出"。profiler 的
	// 逐 zone cpu= 列才量得动（`just cpu --arms fault-poll` + profiler 窗口）。
	auto z = zone("faultPoll");
	pollDeviceFaults(renderer.getDeviceContextRef().getDevice(),
	    renderer.getDeviceContextRef().getDeviceFaultSupport());
}

/**
 * TLAS/光栅对账在 **refit 开**时要连查几帧（refit 关 = 一辈子一次，与本常数无关）。
 *
 * 取 4 的理由不是"多比几次总没错"：`kTlasFrameSlots = 2` ⟹ 帧号 0/1/2/3 的帧槽序列是 0,1,0,1，
 * 于是**两块实例数组各被 refit 过两次**。"第二块 buffer 写错格子 / flush 漏了 / scratch 地址串了"
 * 这类只在槽 1 上现形的错，只查首帧是查不到的（首帧恒走槽 0 那条最顺的路）。
 */
constexpr uint32_t kTlasReconcileFrames = 4;

/**
 * RTGI 批 2 刀 3（决定 B 第三版，债-164）：对账 TLAS 与光栅的世界矩阵，🔴 **只对残差出声**。
 *
 * 两侧各是什么：TLAS 侧 = `RtgiTlasSnapshot::worldBySlot`（门关 / refit 关 = 装配期从 `RtAssembly`
 * 拷来的那一份；refit 开 = **本帧 refit 之后刷新的那一份**，见下面那段），`toRelative(absolute,
 * rtOrigin)`，**RT 原点空间**；光栅侧 = 本帧 `FrameDrawList::sceneData.objectMatrices`
 * （= `toRelativeModel(spin.matrix, tf.absolute, origin.position)`，**RenderOrigin 空间**）。
 * 两个原点都是"某个相机位置"，但 `rtOrigin` 是**未 snap** 的构建时刻相机、`RenderOrigin::position`
 * 是**snap 过**的当帧相机 ⟹ 两份差一个纯平移（量级 ≤ 半个最粗纹素）。对账把这个平移作为 `origin`
 * 参数交给 `reconcileTlasTransforms`（"把 TLAS 搬进光栅空间"的那一次减法），而不是假设它为零。
 * ⚠ 第二版这里传的是**渲染原点**（TLAS 当时住绝对空间）；第三版的空间变了，传法随之变成
 * **两个原点之差**。传零 = 假设两个原点重合 ⟹ 残差 = snap 偏移（> 1e-6），每次启动必响。
 *
 * ## 🔴 时序：必须在 `drawFrame` **之后**（本刀改的，改前有硬冲突）
 * 原挂点 = systems 链之后、drawFrame 之前，那句"必须在 systems 链之后"的理由（比的是本帧
 * `renderListSystem` 刚写的那份 matrices）**仍然成立且被加强**——逐帧 refit 发生在 drawFrame 里
 * （`recordTlasUpdate`），留在 drawFrame 之前就会拿"上一帧的 TLAS"比"本帧的光栅"：spin 开时
 * 残差恒非零，本刀的主判据（WARN 从有到无）**永远消不掉**，而且看起来像"refit 没生效"。
 * 挪到之后没有副作用：`FrameDrawList` 是 const 消费、`RenderOrigin` 由 systems 写，drawFrame
 * 都不改它们；本函数只读不写、只打日志。
 *
 * ## 为什么门开时要跑前 N 帧而不是一辈子一次
 * refit 开 ⟹ 每帧的 TLAS 都可能不同，"首帧对上了"就**不再说明**后面还对得上（spin 是逐帧累积的，
 * 首帧角最小、最容易蒙对）。取 N = 4：够覆盖 `kTlasFrameSlots` 的两块实例数组各被 refit 一次
 * （帧槽 0/1/2/3 → 槽 0,1,0,1），于是"第二块 buffer 写错格子"这类只在槽 1 上现形的错跑不掉。
 * refit 关 ⟹ 保持原语义（一辈子一次），出厂与门关门开的 INFO 行数都不变。
 *
 * @param framesLeft 还剩几帧要对账（调用方持有，初值 `kTlasReconcileFrames`；**任何出口都递减或清零**
 *                   ——门关态的每帧成本严格为一次整数判空）
 * @param frame 本帧号（只进 INFO 行做归因：refit 开时这条会连打 N 次，不带帧号就是 N 行同文指纹）
 * @param rg registry（读 RtgiTlasSnapshot / FrameDrawList / RenderOrigin）
 * @param logger 日志（可空 = 静默，与帧循环其余诊断通路同口径）
 */
void rtgiTlasReconcile(uint32_t& framesLeft, uint32_t frame, entt::registry& rg, KDXLogger* logger) {
	if (framesLeft == 0u)
		return;
	const auto* snapshot = rg.ctx().find<RtgiTlasSnapshot>();
	if (!snapshot) {
		framesLeft = 0u;
		return;  // 门关 / TLAS 未建：存在即生效，一次 find 之后彻底停（每帧成本 = 一次布尔判断）
	}
	// 🔴 refit 生效时读**实时**那份（装配表本体），不是装配期拷贝。不读实时就是拿"上一帧的 TLAS"
	// 比"本帧的光栅"，而 TLAS 里早就换成了带本帧 spin 的矩阵 ⟹ 残差 = 一帧的旋转量，WARN 永远响
	// （且会被归因成"refit 坏了"，而真凶是读错了表）。仍然一行都不自己算：决定 B 比的是
	// TLAS 里**实际有的**那一份。
	const auto& worldBySlot =
		snapshot->liveWorld != nullptr ? *snapshot->liveWorld : snapshot->worldBySlot;
	const bool refitting = snapshot->refitActive;
	// refit 关：这一帧跑完就清零（原语义）。refit 开：递减，跑满前 N 帧。
	framesLeft = refitting ? framesLeft - 1u : 0u;
	const auto* list = rg.ctx().find<FrameDrawList>();
	if (!list)
		return;  // 本帧还没跑过 renderListSystem（理论上到不了这里；到了也不该拿空表去比）
	// `RenderOrigin` 由 main 装配期无条件 emplace（`wireTuningContexts`），与 render_list_impl 的
	// `ctx().get<RenderOrigin>()` 同一前提。🔴 必须是**本帧**那一个：光栅那份用的就是它。
	const auto& origin = rg.ctx().get<RenderOrigin>();
	// 🔴 两份空间的原点之差（double 域相减）：光栅原点 − TLAS 空间原点。这不是"减两次原点"，
	// 是对账把两份搬进同一空间的那一次已知平移；减法本体在 reconcileTlasTransforms 的 toRelative。
	// 债-219 刀B：改走带身份的 typed 重载（SpaceRender, SpaceRt）——传反 / 传错 tag 编译期红，
	// 不再靠这一行注释和 INFO 读数辨认。
	const auto report = reconcileTlasTransforms(
		list->sceneData.objectMatrices, worldBySlot, origin.position, snapshot->origin);
	if (!logger)
		return;
	// INFO 行**无论是否超阈值都打**，且**残差与原始偏差两个数都在**：只剩残差的话，将来有人看到
	// "残差 0 但两份数值不同"会以为检查没跑（原始偏差就是"补掉的那一个已知量"）。
	logger->info("rtgi: TLAS/光栅对账 第 {} 帧 / 比对={} 槽 / 光栅未写={} / TLAS 越表={} / 残差={:.3e}"
		"（槽 {}）/ 原始偏差={:.3e} / rebase={} 渲染原点=({:.3f}, {:.3f}, {:.3f})"
		" / RT 原点=({:.3f}, {:.3f}, {:.3f}) / refit={}",
		frame, report.compared, report.rasterUnwritten, report.beyondRaster, report.maxResidual,
		report.worstSlot, report.maxDeviation, origin.enabled, origin.position.value.x,
		origin.position.value.y, origin.position.value.z, snapshot->origin.value.x,
		snapshot->origin.value.y, snapshot->origin.value.z, refitting);
	if (report.maxResidual > kTlasReconcileWarn || report.beyondRaster > 0u)
		logger->warn("rtgi: TLAS 与主画面**真分叉**（补上两份原点之差后的残差 {:.6e} 在槽 {}，阈值 "
			"{:.1e}，越表 {} 槽）——残差不该有超过 float32 收窄噪声底的值。三个来源按顺序排：① "
			"**门 `rtgi.dynamic_tlas` 关着而场景在动**（spin / 动态物体 / 资产变换算错）——TLAS 是"
			"注册期定型的静态世界矩阵，逐帧 refit 才是解药（打开该门即消，本刀的主判据就是这条 WARN"
			" 从有到无）；② 门**开着**却仍响 ⟹ refit 通路坏了（先查同帧的发射账对账与 "
			"recordTlasUpdate 的 error）；③ 远工作点上 VkTransformMatrixKHR 的 float32 表示不了绝对"
			"坐标（债-164 之后 TLAS 住相机原点空间，这一条已被消掉；若它又响，先查①②）",
			report.maxResidual, report.worstSlot, kTlasReconcileWarn, report.beyondRaster);
}

/** device lost 时抓一次 GPU fault 报告（device_fault；调用点判据见 drawFrameChecked 内注释）。
 * 与 faultPollTick 同属"诊断旁路"，区别只在门：轮询要 `diagnostics.fault_poll`，抓取**恒尝试**
 * ——设备都丢了，这是唯一一次问到"当时在访问哪个地址"的机会，没有理由再设门。
 * 通路未启用时它自己打一行 INFO 点名"没这能力"，不会静默。
 * 🔴 这里**不许**先调一次 pollDeviceFaults：KHR 规定每条报告只返回一次（"Each individual
 * fault report is returned exactly once"），先轮后抓 = 把报告吃掉，接着出口 ③ 那条"驱动
 * 可见面无 fault"就会打成**假负读数**（明明有报告，被上一次轮询消费掉了）。两条只能取其一。 */
void faultCaptureOnLost(Knodax::Renderer& renderer, std::string_view context, uint32_t frame) {
	const auto& device = renderer.getDeviceContextRef();
	// 帧号进 vendor dump 的文件名（`faultdumps/kdx-fault-frame185.bin`）——同一进程内如果
	// 驱动给了两次 dump，不带帧号就会互相覆盖，而"哪一帧留过现场"正是这条数据要回答的。
	reportDeviceFaultOnLost(device.getDevice(), device.getDeviceFaultSupport(), context,
	    "frame" + std::to_string(frame));  // 本文件 GMF 没有 fmt（modules 坑），用 std::to_string
	// 🔴 崩溃现场的 heap 槽 dump（债-140 夜间批）：devcoredump 只说 fault@0、不说哪条 binding，
	// 而描述符堆在 host 可见映射上、device lost 后仍读得到 —— 必须在**这里**读，晚一步
	// （异常展开过 DeviceContext）就连 device 都没了。
	renderer.logMdiEntrySlotsOnLost();  // （device 是 DeviceContext，槽在 Renderer 手里）
	// 🔴 诊断账必须在这里也结算一遍：main 的退出收口在 device lost 时**执行不到**（收尾
	// waitIdle 抛 vk::SystemError，异常展开跳过它），而"审计/轮询到底跑了多少帧"这个数
	// 只在崩溃的轮次里才有意义——只在正常退出打印 = 系统性排除掉正在调查的那些轮。
	// 注册表按 reporter 去重（`ShutdownLedger`），正常退出时每条账仍只出一遍。
	shutdownLedger().run();
}

/** resize 处理 + 失败日志（文案原样）：转调 resizeSystem；失败打 "Resize 错误: {}"
 * 并把错误原样上抛（调用方 waitForIdle 后退出循环返回）。 */
std::expected<void, Error> resizeChecked(entt::registry& rg, Knodax::Swapchain& swapchain,
	Knodax::Resources& resources, KDXLogger* logger) {
	auto result = resizeSystem(rg, swapchain, resources);
	if (!result && logger) {
		logger->error("Resize 错误: {}", result.error().describe());
	}
	return result;
}

/** drawFrame + 失败日志（文案原样）：成功返回空 optional；失败打 "渲染错误: {}"
 * 并把错误上抛（调用方记录 lastError 后 break）。 */
std::optional<Error> drawFrameChecked(Knodax::Renderer& renderer, entt::registry& rg,
	KDXLogger* logger, uint32_t frame) {
	auto result = renderer.drawFrame(rg.ctx().get<FrameDrawList>());
	if (result) {
		return {};
	}
	if (logger) {
		logger->error("渲染错误: {}", result.error().describe());
	}
	// 🔴 device fault 抓取**只能在这里**，不能放到 main 的退出路径：设备 lost 之后收尾的
	// waitIdle 会抛 vk::SystemError，异常展开时 DeviceContext 已析构，届时没有任何 device
	// 可问（2026-10-20 实测踩到：hang 那次的日志停在「错误: vk::raii::Device::waitIdle:
	// ErrorDeviceLost」，device_fault 模块一行未出）。本函数是帧循环所有 device-lost 来源
	// （submit / present / fence wait / cull wait）汇流的唯一一点，且此刻 device 还活着。
	if (result.error().code == Knodax::ErrorCode::DeviceLost)
		faultCaptureOnLost(renderer, result.error().message, frame);
	return result.error();
}

// FrameStatsTracker（帧时间统计旁路）已拆至 ecs_frame_diag.cppm（批 14.3 文件长度红线；职责边界 = system 语义 vs 观测旁路）

/**
 * 按 `framePhaseOrder` 构建本帧 system 表——**顺序的唯一真相源在 `frame_hooks`**，本函数只做
 * 「相位 → 实现」的映射。出厂帧内数据流：
 *   preCamera?（组合根填的「相机前」槽）
 *   → camera（InputActions→Camera；动作只读，不清空）
 *   → postCamera?（组合根填的「相机后」槽）
 *   → animation（SceneSpin）→ bounds（Bounds→SceneBounds）
 *   → projection（Camera+SceneBounds+WindowExtent→ViewProjection，**并生产 RenderOrigin**：
 *   相对坐标批 5 第 1 刀起原点是本 system 内部算的（粒度 ← 级联球半径 ← near/far，三者
 *   唯一同在处），批 4 第二刀那份「view 减原点」现在吃的是它自己刚写的值）
 *   → taa（抖动注入 + 帧间簿记，批 12.6）→ preRenderList?（组合根填的「绘制列表前」槽：
 *   VFX 时间轴推进，RenderOrigin 已由 projection 产出、drawFrame 未开始）→ renderlist
 *   （→FrameDrawList，实例矩阵批 3 起、灯数据 eyePos/position 批 4 第二刀起、阴影盒心回减
 *   批 5 第 1 刀起吃原点）
 * 🔴 批 4 第一刀新增、批 5 第 1 刀改写的次序约束：**projection 必须排在 taa 与 renderlist
 *   之前** —— 那两者读的都是 projection **本帧**写的原点（taa 还要拿它跟自己记的上一帧原点
 *   算跨帧差）。原来这条由「origin 排在 taa 之前」保证，而 origin 又必须排在 camera 之后；
 *   搬进 projection 之后两个约束合成一个，少一个可错点。
 *   把这几条的相对位置改错的后果不是「图变」而是「图在门关态也不变、门开态静默错位」，
 *   所以它由 tests/test_render_origin.cppm / test_coordinate_rebase.cppm /
 *   test_taa_cross_frame.cppm / test_view_light_rebase.cppm 的闭式用例守（不是由截图锚守）。
 * 🔴 本分区**不认识物理**（阶段 2 的刀）：两个可选槽里放谁由组合根决定（出厂唯一填写方 =
 *   `main:physics`），profiler 标签也跟着取 hook 自带的 `name`（"physics_input" / "physics"
 *   不写死在这里）。没有 FrameHooks ctx / 槽为空 = 不插对应 system（旧场景零行为变化）。
 *   「为什么相机前必须是输入翻译、相机后必须是步进」的时序理由在 `physics_scene` 的文件头，
 *   而**槽位顺序本身**由 tests/test_frame_hooks.cppm 逐序列钉（交换两个槽必须让它红）。
 *
 * @param rg 场景 registry（读 FrameHooks ctx；system 执行时读写其余 ctx）
 * @param resources 资源内核（renderListSystem 的 GPU 槽来源）
 * @param renderer 渲染器（renderListSystem 的 env/帧槽来源）
 * @param assets 资产表（renderListSystem 消费）
 * @param renderListState 帧局部存储（renderListSystem 每帧填）
 * @return 按执行顺序排列的 system 表（构造期一次；槽可用性在调用时再次判定）
 */
std::vector<FrameSystem> buildFrameSystems(entt::registry& rg, Knodax::Resources& resources,
	Knodax::Renderer& renderer, const Knodax::AssetTable& assets, RenderListState& renderListState) {
	FrameHooks* hooks = rg.ctx().find<FrameHooks>();
	// 槽可用性判据用 FrameHooks 自己的成员（不在这里另写一份"has_value 就算有"）
	const bool hasPreCamera = hooks != nullptr && hooks->hasPreCamera();
	const bool hasPostCamera = hooks != nullptr && hooks->hasPostCamera();
	const bool hasPreRenderList = hooks != nullptr && hooks->hasPreRenderList();
	std::vector<FrameSystem> systems;
	systems.reserve(9u);
	for (const auto phase : framePhaseOrder(hasPreCamera, hasPostCamera, hasPreRenderList)) {
		switch (phase) {
		case FramePhase::preCamera:
			// 每次调用现读槽（不快照）：组合根在帧循环期间换掉 fn，下一帧即生效。
			// 调之前再判一次 hasPreCamera（槽被清空 = no-op，不解引用空 optional）。
			// preCamera 钩子本来无 dt（签名不动），不吃 ft 的任何字段。
			systems.push_back({hooks->preCamera->name,
				[hooks](entt::registry& rg, const Knodax::FrameTime&) {
					if (hooks->hasPreCamera())
						hooks->preCamera->fn(rg);
				}});
			break;
		case FramePhase::camera:
			systems.push_back({"camera", [](entt::registry& rg, const Knodax::FrameTime& ft) {
				const auto* ctl = rg.ctx().find<SimControl>();
				cameraSystem(rg, ft.dtSeconds,
					ctl != nullptr && ctl->paused && ft.stepsThisFrame == 0u);
			}});
			break;
		case FramePhase::postCamera:
			systems.push_back({hooks->postCamera->name,
				[hooks](entt::registry& rg, const Knodax::FrameTime& ft) {
					if (hooks->hasPostCamera())
						hooks->postCamera->fn(rg, ft);
				}});
			break;
		case FramePhase::animation:
			systems.push_back({"animation", [&assets, &renderListState](entt::registry& rg,
					const Knodax::FrameTime& ft) {
				animationSystem(rg, ft, assets, renderListState);
			}});
			break;
		case FramePhase::bounds:
			systems.push_back({"bounds", [](entt::registry& rg, const Knodax::FrameTime&) {
				boundsSystem(rg);
			}});
			break;
		case FramePhase::projection:
			systems.push_back({"projection", [](entt::registry& rg, const Knodax::FrameTime&) {
				projectionSystem(rg);
			}});
			break;
		case FramePhase::taa:
			systems.push_back({"taa", [](entt::registry& rg, const Knodax::FrameTime& ft) {
				taaSystem(rg, ft);
			}});
			break;
		case FramePhase::preRenderList:
			// 第三枚帧槽消费者（VFX 时间轴）：必须在 renderlist/fillLightData 之前更新——
			// 本帧产生的 light_flash 要同帧进灯表，否则点光晚一帧（RenderOrigin 由 projection
			// 产出，VfxRuntime 不依赖 FrameDrawList）；引用现读槽，不快照。
			systems.push_back({hooks->preRenderList->name,
				[hooks](entt::registry& rg, const Knodax::FrameTime& ft) {
					if (hooks->hasPreRenderList())
						hooks->preRenderList->fn(rg, ft);
				}});
			break;
		case FramePhase::renderlist:
			systems.push_back({"renderlist", [&](entt::registry& rg, const Knodax::FrameTime&) {
				const auto& extent = rg.ctx().get<RenderExtent>();
				renderListSystem(rg, resources, renderer.getEnvironmentRef(), assets, renderListState,
				// ★M-1b：本帧录制槽（drawFrame **之前**取；slot 只在 drawFrame 末尾 advance ⟹
				// 采集期与录制期同值，执行器 prepareMdiShadowRows 有机器核对，失配 = 抛）
				renderer.currentFrameSlot(), {extent.width, extent.height});
			}});
			break;
		}
	}
	return systems;
}

/**
 * 会话 ctx 的惰性装配（SimSchedule / SimControl）：反复调用 renderSystem 不重复 emplace。
 * 两段同类装配收在一处 = renderSystem 的认知复杂度回到上限以下（运行期换场加帧边界判据的
 * 那一刀），语义与逐行写回来完全一致（先 find 再建，只多一次 O(1) 写入）。
 */
void ensureSimSessionContexts(entt::registry& rg, const Knodax::SimTuning& sim) {
	if (rg.ctx().find<SimSchedule>() == nullptr)
		rg.ctx().emplace<SimSchedule>(sim.mode);
	if (rg.ctx().find<SimControl>() == nullptr)
		rg.ctx().emplace<SimControl>(sim.mode);
}

/**
 * 场景宿主帧边界退出判据：空 = 不询问（默认路径零行为变化）；非空 = 调一次并取结果。
 * 抽成函数 = renderSystem 的认知复杂度上限（同 ensureSimSessionContexts 的理由）。
 */
bool frameBoundaryLeaveRequested(const std::function<bool()>& leave) {
	return leave && leave();
}

/** 帧尾把整周期喂给引擎性能测量源（ctx 未装配 = 零行为；owner-thread-only）。 */
void recordFramePerf(entt::registry& rg) {
	if (auto* perfSlot = rg.ctx().find<std::shared_ptr<FramePerfTracker>>();
		perfSlot != nullptr && *perfSlot != nullptr)
		(*perfSlot)->recordFrameTimeNs(steadyNowNs());
}

}  // namespace

/** 实现流水（语义/契约见接口声明）：按 `framePhaseOrder` 构建显式 system 列表
 * （preCamera?→camera→postCamera?→animation→bounds→projection→taa→preRenderList?→renderlist）→
 * 主循环：eventSystem → AppExit 判定 → advanceFrame（墙钟单点采样 + dt 限幅 + 帧号推进）
 * → resizeSystem（失败 = waitForIdle 后退出循环返回 Error）→ system 链 →
 * texel 金丝雀（帧 N 一次性，drawFrame 前）→ drawFrame（失败 = 记录 lastError 退出循环）
 * → onFrame 回调 → 循环外 waitForIdle 后返回 lastError（若有）。 */
// 帧号钟标定诊断已搬进 `ecs:frame_diag`（观测旁路，判据与理由在那里）；本单元只调用。

std::expected<void, Error> renderSystem(entt::registry& rg, Knodax::Renderer& renderer,
	const Knodax::AssetTable& assets, const Knodax::SimTuning& sim,
	std::function<void(uint32_t)> onFrame, std::function<bool()> frameBoundaryLeave) {
	auto& swapchain = renderer.getSwapchainRef();
	auto& resources = renderer.getResourcesRef();
	auto* logger = KDXLogger::getInstance();
	std::optional<Error> lastError;

	RenderListState renderListState;
	// T0：帧号与 dt 的唯一来源。墙钟只在这里采一次基准，之后每帧只在下面采一次并交给
	// advanceFrame；system / onFrame / 金丝雀 / 对账日志吃同一枚 FrameTime 的 frameId。
	FrameClock frameClock;
	// T1a：限幅值唯一来源 = sim.lua；没有 C++ 默认值兜底（FrameClock 字段无初始化器）
	frameClock.maxDeltaSeconds = sim.frameDeltaClampSeconds;
	// T1b-1：调度状态与丢步日志节流由帧循环持有，解析本体在 :frame_sim 分区。
	SimClockState simClock;
	SimDropLogThrottle dropThrottle;
	// T1b-2b：调度环随 registry 存活（GET /sim/schedule 从同一枚 ctx 读）；先 find 再建，
	// 反复调用 renderSystem 不重复 emplace。只多一次 O(1) 写入，不改模拟/渲染行为。
	// T2a：会话控制随 registry ctx 存活（GET|POST /sim/control 读写同一枚）；构造收 sim.mode
	// 且无默认值。两段同类装配收在 helper 里（renderSystem 的认知复杂度已贴 15 上限）。
	ensureSimSessionContexts(rg, sim);
	auto& simSchedule = rg.ctx().get<SimSchedule>();
	auto& simControl = rg.ctx().get<SimControl>();
	// texel 回读金丝雀：帧号门控 + 单次触发标记（触发逻辑见 texelCanaryOnce）
	const uint64_t canaryFrame = diagnostics().texelCanary;
	bool canaryFired = false;
	// RTGI 刀 3 决定 B 的对账：还剩几帧要对（refit 关 → 首帧跑完即清零 = 原「一辈子一次」语义；
	// refit 开 → 连查前 kTlasReconcileFrames 帧。逻辑与 N 的取法见 rtgiTlasReconcile）
	uint32_t tlasReconcileFrames = kTlasReconcileFrames;
	// GPU fault masked 轮询门（device_fault；默认关 = 每帧零 Vulkan 调用，见下面调用点）
	const bool faultPoll = diagnostics().faultPoll;

	// 帧时间统计（状态与打印见 FrameStatsTracker；tick 挂在帧尾）
	FrameStatsTracker stats{diagnostics().frameStats};

	// system 表由 `buildFrameSystems` 按 `framePhaseOrder` 生成（顺序真相源与注释 → 该函数）
	std::vector<FrameSystem> systems = buildFrameSystems(rg, resources, renderer, assets, renderListState);

	// 与改前同点：基准在 system 表构造之后采，首帧 dt 的起点不变（零行为变化）
	frameClock.prevTicksMs = static_cast<float>(SDL_GetTicks());

	while (true) {
		profilerFrameBegin();  // Phase 9：帧槽推进 + 帧墙钟基准（off = 早退）
		{
			auto z = zone("events");  // 拦截点 1（phase9_plan §2.3）：SDL 事件轮询
			eventSystem(rg);
		}
		if (rg.ctx().get<AppExit>().requested) {
			break;
		}

		// 配置热重载帧边界（Phase 10 批 10.3）：本帧任何 system/draw 之前套用变更
		configReloadTick(rg);

		// picking 结果帧边界（Phase 10 批 10.5）：消费上帧回读 → 反查 entity → ctx
		pickingTick(rg);

		// 脚本化输入探针：整段帧首外部源逻辑已按职责搬进 :frame_input::tickInputProbes
		// （SDL 事件队列读写两头同住那一分区）；调用点与改前逐字同位置、顺序不变。
		tickInputProbes(rg);

		// 唯一的墙钟采样点 + 唯一的帧号推进点（算式逐字搬自原帧循环，见 frame_time 文件头）
		FrameTime ft = advanceFrame(frameClock, static_cast<float>(SDL_GetTicks()));

		// T1b-1 / T2a：本帧步号、丢步记账与表现层 dt（调度旁路，判据与拆分理由 → :frame_sim 头注释）
		resolveFrameSim(ft, simClock, sim, simControl, logger, dropThrottle);

		// T1b-2b：调度流水账——ft 已含步号/步数/丢步，一次 O(1) 写进环；无 I/O、无墙钟。
		simSchedule.push(ft);

		{
			auto z = zone("resize");  // swapchain/深度重建（罕见路径，触发时单列）
			auto resizeResult = resizeChecked(rg, swapchain, resources, logger);
			if (!resizeResult) {
				renderer.waitForIdle();
				return std::unexpected(std::move(resizeResult).error());
			}
		}

		for (auto& system : systems) {
			auto z = zone(system.name);  // 拦截点 1 核心：显式 system 列表全量计时
			system.fn(rg, ft);
		}

		// 债-215：systems 链之后、drawFrame 之前——此刻本帧 ViewProjection 与 TaaState 的
		// prev* 簿记同在，是算「本帧重投影位移」的唯一合法时点（判据与阈值 → restir_window）。
		// 门关（载体不在 ctx）时该函数零写入；静止机位位移恒 0 ⟹ 节点体选回出厂窗长。
		const auto& restirExtent = rg.ctx().get<RenderExtent>();
		updateRestirWindowLive(rg, ft.frameId, stats.n > 0,
			glm::uvec2{restirExtent.width, restirExtent.height});

		// texel 金丝雀（本帧 drawFrame 前，waitForIdle 已在函数内排空 in-flight）
		texelCanaryOnce(canaryFired, canaryFrame, ft.frameId, renderer, assets);

		// GPU fault masked 轮询（默认关；判据与"为什么在 drawFrame 前"→ faultPollTick 注释）
		faultPollTick(renderer, faultPoll);

		{
			auto z = zone("drawFrame");  // CPU 命令录制主段（vs 9.2 GPU 跨度对比）
			if (auto drawError = drawFrameChecked(renderer, rg, logger, ft.frameId)) {
				lastError = std::move(drawError);
				break;
			}
		}
		// RTGI 批 2 刀 3（决定 B）：TLAS 与主画面对账。🔴 挂点在 drawFrame **之后**（本刀从
		// systems 链之后挪到这里）：逐帧 refit 就发生在 drawFrame 里，留在之前比的是"上一帧的
		// TLAS vs 本帧光栅"，spin 开时残差恒非零 ⟹ 那条 WARN 永远消不掉（而它正是本刀的主判据）。
		// systems 链之后这个前提仍成立：matrices 是 renderListSystem 写的、drawFrame 不改它。
		// 门关 = ctx 不存在 = 零输出零分配；refit 关 = 一辈子一次（函数内部收）。
		rtgiTlasReconcile(tlasReconcileFrames, ft.frameId, rg, logger);
		if (onFrame)
			onFrame(ft.frameId);

		// 🔴 零行为变化：改前 `++frame` 就在 logFrameClock **之前**，故这条诊断行看到的
		// 一直是「本帧 frameId + 1」（第 60 帧打的是 frameId=59 那一拍）。删除 ++frame 后
		// 由 advanceFrame 承担推进，这里显式 +1 保住原读数与触发时机。
		logFrameClock(rg, ft.frameId + 1, stats.n > 0);
		stats.tick();
		// 引擎性能汇总的唯一高频采样点：帧尾整周期（含 present 等待），owner-thread-only。
		recordFramePerf(rg);
		// 场景宿主帧边界（默认空 = 不询问，零变化）：本帧 submit 已完成、下一帧录制未开始，
		// 是安全点。true = 正常收尾退出（循环外 waitForIdle 与 AppExit 路径共用）。
		// 判据收在 helper 里：renderSystem 的认知复杂度已贴 15 上限。
		if (frameBoundaryLeaveRequested(frameBoundaryLeave))
			break;
	}

	renderer.waitForIdle();
	if (lastError) {
		return std::unexpected(std::move(*lastError));
	}
	return {};
}

}  // namespace Knodax
