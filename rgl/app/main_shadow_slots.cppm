module;
// 入口模块 main 的**烘焙后光追槽解析**分区实现单元（module main:shadow_slots;）。
// 【为什么从 main:impl 拆出来】main_impl.cppm 实测 489/500 代码行，本刀要给前向点光硬阴影
// 加第三枚蕴含判点（point_shadows = "rt" 蕴含 rtgi.enabled）会顶破上限。上限不是要绕的，
// 是要找缝的。缝在这里：本单元的每个函数都回答同一条问题——"**烘焙之后、Renderer 装配之前**，
// 这一条 RT 依赖的光照通道该消费哪一枚 TLAS 槽，或者蕴含不满足就抛"。它们共享同一条时序
// 契约（traceSlots() 只在 runRtgiStartupPasses 之后有值；必须在 move(graphResult) 之前落局部量），
// 而 main:impl 剩下的部分回答"进程怎么从零活起来"。失效形态不同轴：本单元坏 = 蕴含判点指错门
// 或槽号取早；main:impl 坏 = 启动顺序。判据是**生命周期阶段 + 输入输出类型**（吃图事实/配置档 +
// 烘焙产物，吐 TLAS 槽或异常），不是按行数切的。
// 可见性：声明在 main.cppm（export），main() 所在的 main:impl 经主接口可见本单元定义。
module main:shadow_slots;

import main;  // 分区 impl 单元显式 import 主接口（clang 不给隐式）
import rlstd;
import rtgi_bake;      // RtgiBake / RtgiTraceSlots（TLAS 槽的唯一来源 = traceSlots()）
import shadow_config;  // ContactShadowMode / PointShadowMode / activeShadowFormPlan / shadowConfig()

namespace RGL {

/**
 * `ao.mode = "rtao"` 的**蕴含关系判点**（装配侧那一半；图侧一半在 `render_graph_feature_compiler` 的 `planRtao` / `adoptIntentSlot("ao")`）：
 * 图事实 `rtaoDecorated` 为真时，RTAO 的射线要有 TLAS 可追，而那枚 TLAS **只有一条来路** =
 * `RtgiBake::traceSlots()->tlas`（烘焙持有的那枚，与 `rtgi_trace` 同一枚）。不另建第二枚
 * （逐帧 refit 打进同一句柄，第二枚 = 第二个真相源、只在被追时读旧几何）。
 * @throw std::runtime_error rtao 档而 TLAS 不在场（消息点名三种来源，不静默回落 SSAO）
 */
std::optional<uint32_t> rtaoTlasSlotOrThrow(bool rtaoDecorated, const RtgiBake& rtgiBake) {
	if (!rtaoDecorated)
		return {};
	const auto slots = rtgiBake.traceSlots();
	if (!slots)
		throw std::runtime_error(
			"ao.mode = \"rtao\" 但拿不到 TLAS 堆槽——本档**蕴含** rtgi.enabled（射线追的是启动期"
			"烘焙持有的那枚 TLAS，与 rtgi_trace 同一枚，不另建第二份）。三种来源之一："
			"rtgi.enabled=false（烘焙根本没跑）；RtgiBake::run 返回 Error（看启动日志 rtgi 那几行）；"
			"buildSceneTlas 没跑（TLAS 地址为 0）。静默回落 SSAO 会让同一份配置在不同机器上出两种"
			"画面而日志上看不出来，所以这里硬失败并点名");
	return slots->tlas;
}

/**
 * 接触阴影的**蕴含关系判点**（装配侧那一半；图侧一半在 `render_graph_feature_compiler` 的
 * `planContactShadowRt` / `adoptIntentSlot("contact_shadow")`）：
 * 只有光追档 `"rt"` 要 TLAS；`"ss"` 读本帧深度，`rtgi.enabled=false` 是它的正常用法 ⟹ 返回
 * nullopt 而不抛。TLAS 只有一条来路 = `RtgiBake::traceSlots()->tlas`，不另建（同 rtao 那条）。
 * @throw std::runtime_error `"rt"` 档而 TLAS 不在场。消息点名四种来源（门住在 shadow.lua，与
 *         rtgi 那两扇门不同文件，指错门代价高）：`shadow.contact_shadow = "rt"` 但
 *         `rtgi.enabled=false` / `RtgiBake::run` 返回 Error / `buildSceneTlas` 没跑 / 组合。
 */
std::optional<uint32_t> contactTlasSlotOrThrow(ContactShadowMode mode,
	const RtgiBake* rtgiBake) {
	if (mode != ContactShadowMode::rayTraced)
		return {};
	const auto slots = rtgiBake ? rtgiBake->traceSlots() : std::optional<RtgiTraceSlots>{};
	if (!slots)
		throw std::runtime_error(
			"shadow.contact_shadow = \"rt\" 但拿不到 TLAS 堆槽——**rt 档**蕴含 rtgi.enabled"
			"（射线追的是启动期烘焙持有的那枚 TLAS，与 rtgi_trace / RTAO 同一枚，不另建第二份）。"
			"四种来源之一：① rtgi.enabled=false（烘焙根本没跑，本门在 shadow.lua、那扇门在 "
			"runtime.lua，两处在不同文件里配，最容易只开一边）；② RtgiBake::run 返回 Error"
			"（看启动日志 rtgi 那几行）；③ buildSceneTlas 没跑（TLAS 地址为 0）；"
			"④ 上面三条的组合。静默回落成「没有接触阴影」会让同一份配置在不同机器上出两种画面"
			"而日志上看不出来，所以这里硬失败并点名。不依赖 RT 的另一档 = contact_shadow = \"ss\"");
	return slots->tlas;
}

/**
 * 前向点光阴影的**蕴含关系判点**（I2 Phase 1c：`off` 之外四档本阶段都蕴含 `rtgi.enabled`）：
 * TLAS 只有一条来路 = `RtgiBake::traceSlots()->tlas`（与 rtao / contact shadow / 点光阴影同一枚，
 * 不另建）。门关/off = nullopt、零设备调用。与 contact shadow 那条同形，但**消息点名的是
 * `shadow.point_shadows`**，不复用那条（指错门 = 排查方向被带走，这正是拆出两个 helper 的理由）。
 *
 * ## 为什么 evssm 本阶段也要 TLAS
 * EVSSM 后端本身不追射线，但 Phase 1c 里它与 RT 两档共用同一份 `point_shadow` SPV，而那份 SPV
 * 目前含 RayQuery。TODO(I2 Phase 3)：EVSSM 的 SPV 拆出来之后，这里只对 rt / rt_ssp / hybrid 要求
 * TLAS（目录里 `point_shadows.evssm` 的能力/常驻声明同批放开）。
 */
std::optional<uint32_t> pointShadowTlasSlotOrThrow(PointShadowMode mode,
	const RtgiBake* rtgiBake) {
	if (mode == PointShadowMode::off)
		return {};
	const auto slots = rtgiBake ? rtgiBake->traceSlots() : std::optional<RtgiTraceSlots>{};
	if (!slots) {
		const std::string modeName{pointShadowModeName(mode)};
		const std::string why = mode == PointShadowMode::evssm
			? "evssm 本阶段仍共用含 RayQuery 的 point_shadow SPV（Phase 3 拆出独立 EVSSM SPV "
			  "后才会去掉这条 RT 依赖）"
			: "rt / rt_ssp / hybrid 的可见度由光追后端采样（hybrid 的远景 EVSSM 层也共用这"
			  "同一份 SPV）";
		throw std::runtime_error("shadow.point_shadows = \"" + modeName
			+ "\" 但拿不到 TLAS 堆槽——**非 off 档本阶段都蕴含 rtgi.enabled**（" + why
			+ "；射线追的是启动期烘焙那枚 TLAS，与 rtgi_trace / RTAO / contact_shadow_rt "
			  "同一枚，不另建）。四种来源之一：① rtgi.enabled=false（烘焙根本没跑，本门在 "
			  "shadow.lua、那扇门在 runtime.lua，两处不同文件最容易只开一边）；② RtgiBake::run "
			  "返回 Error（看启动日志 rtgi 那几行）；③ buildSceneTlas 没跑（TLAS 地址为 0）；"
			  "④ 上面三条的组合。静默回落成「没有点光阴影」会让同一份配置在不同机器上出两种"
			  "画面而日志上看不出来，所以这里硬失败并点名。不需要 RT 的门写 point_shadows = "
			  "\"off\"");
	}
	return slots->tlas;
}

/**
 * 烘焙之后、Renderer 装配之前要查的四枚值（`wirePostBakeTlasSlots` 的返回载体），共享同一条
 * 时序契约（见文件头与本函数注释）。**类型定义住 `main.cppm` 的 export struct**——本分区
 * 只带定义；在此重复定义会与 import main 的导出面同名冲突（2026-11-26 全量构建实测）。
 */

/**
 * 烘焙之后、Renderer 装配之前的 TLAS 堆槽 + 两档阴影档位（一次查完）。
 *
 * ## 为什么是一句（拆的判据 = 四枚同源判据，不是 main() 的行数余量）
 *
 * 四枚共享同一条时序契约：① 判据是**烘焙事实**（traceSlots() 在 runRtgiStartupPasses 之前
 * 拿到 nullopt，把"配置对了"误抛成"烘焙没跑"）；② 必须在 `std::move(graphResult)` **之前**
 * 落成局部量（同一调用里既 move 又读成员 = 吃实参求值序未指定）；③ 四枚只被 assembleBackEnd
 * 的实参消费，中间无人读。收进一个函数体 = 契约从"两段必须同时读对的注释"变成"一个调用点"。
 *
 * ## 为什么本函数不判门
 *
 * 图事实来自图产物，档位来自 shadowFormPlan（与两个装饰器同一份决策表），各读一次就是各自
 * 那一个判点；本函数只取图事实 + 调三个 helper + 把档位一起带出，不新增第四个判点。
 */
PostBakeTlasSlots wirePostBakeTlasSlots(const CompiledGraphResult& graph,
	const RtgiBake& bake) {
	PostBakeTlasSlots slots{.rtao = rtaoTlasSlotOrThrow(graph.rtaoDecorated, bake)};
	const auto shadowPlan = activeShadowFormPlan();  // 一份装配事实，两处消费不各读一遍
	slots.contactShadow = shadowPlan.contactShadow;
	slots.contact = contactTlasSlotOrThrow(slots.contactShadow, &bake);
	slots.pointShadows = shadowPlan.pointShadows;
	slots.point = pointShadowTlasSlotOrThrow(slots.pointShadows, &bake);
	return slots;
}

}  // namespace RGL
