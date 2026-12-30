module;
/**
 * frame_hooks —— 帧内三个**通用**扩展槽 + 帧相顺序的唯一真相源（kdxbase：零设备、零物理）。
 *
 * ## 这条缝是什么
 *
 * 帧循环里唯一的「模块级扩展点」有两个位置：`cameraSystem` **之前**、`cameraSystem` **之后**。
 * 在阶段 2 之前，这两个位置由 `ecs_impl` 用**名字**写死（`physics_input` / `physics`），于是
 * kdxframe 的 import 闭包直接认识 `physics_scene`——渲染侧最外层想不带物理编译时，那条边无处可切
 * （`docs/物理模块化_plan.md` §1.1「帧循环 import 物理胶水」）。本模块把「位置」与「谁占这个位置」
 * 切开：`ecs_impl` 只认识两个通用槽，组合根（`main:physics`）决定槽里放什么。
 *
 * ## 为什么顺序住在这里，而不是留在 ecs_impl
 *
 * 顺序本身就是契约（输入翻译必须在相机前，物理输入在同一帧动作上取边沿；投球方向要用
 * **本帧**相机姿态 ⟹ 步进必须在相机后）。既然两侧都有人需要它——插槽的人要知道自己插在哪个相位、
 * 帧循环要按它生成 system 表——它就必须有第三个地方住。**留在 `ecs` 里 = 组合根得反过来问渲染侧
 * 顺序**，那正是本模块要拆掉的边；放进 `kdxframe` = 物理侧（kdxscene）要 import 渲染侧才能注册，
 * 方向反了。kdxbase 是唯一两边都能向下够到的层（AGENTS 分层判据：需要的是 registry 的类型，不是
 * 一个 VkDevice）。
 *
 * ## 为什么只有三个具名槽，而不是一张 system 列表
 *
 * 当前帧内扩展点就这三个（`docs/物理模块化_plan.md` §7「通用插件系统：先不做」；第三槽
 * preRenderList 是 VFX 时间轴的消费者）。一张可排序的通用列表要回答「谁和谁谁先」，那是
 * 第二个真相源的雏形；三个槽 + 一个 `FramePhase` 枚举把答案钉成**函数返回值**，判据就能
 * 写成逐序列断言（tests/test_frame_hooks.cppm）。等第二个模块（音频/动画）真的需要时再抽象。
 */
export module frame_hooks;
import kdxentt;

import kdxstd;
import frame_time;  // FrameTime（postCamera 钩子收本帧步号/步数，不再收裸 dt）

namespace Knodax {

/**
 * 帧相（`framePhaseOrder` 的元素）。
 *
 * 🔴 **枚举声明序 = 出厂帧内顺序**，但顺序的真相源是 `framePhaseOrder` 返回的那个向量，
 * 不是本枚举的底层值（帧循环从不按值排序，只按返回序执行）。三枚可选槽对应的相位是
 * **可选**的（`preCamera` / `postCamera` / `preRenderList`）：对应槽没填时那个相位整个
 * 不出现在返回序列里。
 */
export enum class FramePhase {
	preCamera,   ///< 可选槽：`cameraSystem` 之前（物理输入翻译是它的第一个消费者）
	camera,      ///< `cameraSystem`（只读 InputActions，不清空）
	postCamera,  ///< 可选槽：`cameraSystem` 之后、`animation` 之前（物理步进）
	animation,   ///< `animationSystem`（SceneSpin）
	bounds,      ///< `boundsSystem`（Bounds → SceneBounds）
	projection,  ///< `projectionSystem`（并生产 RenderOrigin）
	taa,         ///< `taaSystem`（抖动注入 + 帧间簿记）
	preRenderList,  ///< 可选槽：`renderListSystem` 之前、`drawFrame` 之前（VFX 时间轴推进）
	renderlist,  ///< `renderListSystem`（→ FrameDrawList）
};

/**
 * 相机前的帧槽（registry context 的 `FrameHooks::preCamera`，由组合根填写）。
 *
 * `name` 同时是 profiler zone 标签，契约 = **指向静态存储期字符串**（调用方写字面量，
 * 帧循环每帧拿它构造 `Zone`，不许在此处分配）。
 */
export struct PreCameraHook {
	std::string_view name;                    ///< 标签（出厂唯一用法 = "physics_input"）
	std::function<void(entt::registry&)> fn;  ///< 本帧动作（可空 = 视同槽未填）
};

/**
 * 相机后的帧槽（registry context 的 `FrameHooks::postCamera`，由组合根填写）。
 *
 * @see PreCameraHook（`name` 的静态存储期契约同一条）
 */
export struct PostCameraHook {
	std::string_view name;  ///< 标签（出厂唯一用法 = "physics"）
	/** 本帧动作（收不可变 FrameTime：物理按 stepsThisFrame 跑固定步；可空 = 视同槽未填）。 */
	std::function<void(entt::registry&, const FrameTime&)> fn;
};

/**
 * 绘制列表之前的帧槽（registry context 的 `FrameHooks::preRenderList`，由组合根填写）。
 *
 * 存在理由 = VFX 时间轴需要在 `fillLightData`/renderlist **之前**更新：`RenderOrigin` 已由
 * `projection` 产出、`drawFrame` 还没开始，VfxRuntime 只依赖它和 `FrameTime::dtSeconds`，
 * 不依赖 FrameDrawList。挪到 renderlist 之后会让本帧产生的 `light_flash` 进不了本帧灯表
 * （点光晚一帧）。契约同 `PreCameraHook::name`（静态存储期字符串）。
 */
export struct PreRenderListHook {
	std::string_view name;  ///< 标签（出厂唯一用法 = "vfx"）
	/** 本帧动作（收不可变 FrameTime；可空 = 视同槽未填）。 */
	std::function<void(entt::registry&, const FrameTime&)> fn;
};

/**
 * 三个帧槽的容器（registry context；不存在 = 帧循环不插任何可选 system = 旧场景零行为变化）。
 *
 * 填写方 = 组合根（出厂唯一填写方 = `main:physics` 与 `main:vfx`）；消费方 = `ecs_impl` 的
 * system 表构造。三个槽各自独立：只填一个 = 只插一个 system。
 */
export struct FrameHooks {
	std::optional<PreCameraHook> preCamera;    ///< 相机前（未填 = 该相位不进帧序）
	std::optional<PostCameraHook> postCamera;  ///< 相机后（未填 = 该相位不进帧序）
	std::optional<PreRenderListHook> preRenderList;  ///< 绘制列表前（未填 = 该相位不进帧序）

	/**
	 * 「相机前槽本帧到底有没有活」的判据 = 帧循环决定插不插那条 system 时吃的**同一份**。
	 *
	 * 🔴 填了槽但 `fn` 是空的 = **视同没填**：宁可整条 system 不进帧序，也不要在帧中途
	 * 抛 `std::bad_function_call`（那是「装配漏了一步」的形态，与本仓一贯的「配置开了没
	 * 生效必须出声」相反方向——但帧内抛异常会连累整帧与退出收口，且这里没有任何读者会
	 * 因此读到错误画面，出声的位置应该是装配点而不是帧循环）。
	 * @return 槽已填且动作可调用
	 */
	bool hasPreCamera() const {
		return preCamera.has_value() && static_cast<bool>(preCamera->fn);
	}

	/**
	 * 「绘制列表前槽本帧到底有没有活」的判据（口径与 `hasPreCamera()` 逐字同）。
	 * @return 槽已填且动作可调用
	 */
	bool hasPreRenderList() const {
		return preRenderList.has_value() && static_cast<bool>(preRenderList->fn);
	}

	/**
	 * 「相机后槽本帧到底有没有活」的判据（口径与 `hasPreCamera()` 逐字同，含"空动作 = 没填"）。
	 * @return 槽已填且动作可调用
	 */
	bool hasPostCamera() const {
		return postCamera.has_value() && static_cast<bool>(postCamera->fn);
	}
};

/**
 * 取（或首次建）本 registry 的帧槽容器。
 *
 * 幂等：同一个 registry 两次调用拿到**同一个对象**，因此多个模块可以各自填自己的槽而互不覆盖。
 * @param rg 场景 registry（首次调用时 emplace FrameHooks ctx）
 * @return registry context 里的 FrameHooks 引用（生命周期随 registry）
 */
export inline FrameHooks& ensureFrameHooks(entt::registry& rg) {
	if (auto* existing = rg.ctx().find<FrameHooks>())
		return *existing;
	return rg.ctx().emplace<FrameHooks>();
}

/**
 * 帧相顺序的**唯一真相源**：按三个槽在不在场，返回本帧要执行的相位序列。
 *
 * 固定顺序 = `preCamera? → camera → postCamera? → animation → bounds → projection → taa →
 * preRenderList? → renderlist`。三个问号位由入参决定，其余六相恒在、恒在这个相对位置。
 * 🔴 承重的是 `preCamera` 在 `camera` **前**、`postCamera` 在 `camera` **后**（相机清空输入队列 /
 * 步进要用本帧相机），以及 `preRenderList` 在 `renderlist` **前**（VFX 时间轴产生的
 * `light_flash` 要同帧进灯表 → `fillLightData`）；换位必须让 tests/test_frame_hooks.cppm 红。
 * @param hasPreCamera `FrameHooks::preCamera` 有可用动作
 * @param hasPostCamera `FrameHooks::postCamera` 有可用动作
 * @param hasPreRenderList `FrameHooks::preRenderList` 有可用动作
 * @return 相位序列（调用方按序执行，不重排）
 */
export inline std::vector<FramePhase> framePhaseOrder(bool hasPreCamera, bool hasPostCamera,
	bool hasPreRenderList = false) {
	std::vector<FramePhase> phases;
	phases.reserve(9u);
	if (hasPreCamera)
		phases.push_back(FramePhase::preCamera);
	phases.push_back(FramePhase::camera);
	if (hasPostCamera)
		phases.push_back(FramePhase::postCamera);
	phases.push_back(FramePhase::animation);
	phases.push_back(FramePhase::bounds);
	phases.push_back(FramePhase::projection);
	phases.push_back(FramePhase::taa);
	if (hasPreRenderList)
		phases.push_back(FramePhase::preRenderList);
	phases.push_back(FramePhase::renderlist);
	return phases;
}

}  // namespace Knodax
