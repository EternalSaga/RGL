module;

export module debug_rpc_capabilities;
import kdxxjson;

import kdxstd;
import kdxvk;                 // vk::Extent2D（渲染网格入参；纯值，不碰设备）
import frame_capture;       // CaptureFailureKind（rpcStatusForCaptureFailure 的入参）
import render_graph;         // CompiledRenderGraph / RgGraphDesc / kindName / resolvedRtExtent
import dynamic_render_graph; // DynamicRenderGraph（脏位读数 + desc 声明侧）
import runtime_config;       // FsrTuning（/state fsr.tunables：生效值五枚，默认值单一真相源）

namespace Knodax {

/**
 * `/state` 的 `capabilities` 段拼装（`git:docs/archive/能力观测_plan.md` 批 1；出口形状 §3.2）。
 *
 * ## 这一段的定位：能力事实的唯一结构化出口
 *
 * 「引擎当前具备哪些渲染能力」此前只有两处可观测形态：编译产物本体（进程内）与启动日志
 * 文案（批 2 之前外部只能抓这个）。本函数把前者变成一个 JSON 段；批 2 已把消费者
 * （smoke.py 的 RT / render-scale 判据 + cpu_baseline.py）迁到读这里——日志行保留给人读，
 * 不再是判据契约。FSR 节点阶段 1 起在图里（`upscale` / `upscale_out` 进能力段），但 context
 * 构造、时域裁决、抖动接线仍是节点体/装配事实 ⟹ 申报侧×生效侧事实 + 阶段 5 五枚运行期
 * 旋钮吃**兄弟段** `fsr`（本文件的 rpcFsrJson）。
 *
 * ## 🔴 内容一律从编译产物现算，本函数没有第二个内容来源
 *
 * 附件 / pass 的名单与字段只读 `compiled`（`CompiledRenderGraph`）。`graph` 参数**只**取
 * 一个布尔 `dirty`（声明侧有变更尚未落图），**不取任何名单**——`Renderer::graphStatus()`
 * 的 `presentPasses` 读 `desc().passes`（声明），那是既有 graph 段的口径，本段不跟
 * （计划 §1.1 点名的三处平行记录，这里只认编译产物这一处）。
 *
 * 为什么实测上两者今天逐条相等（2026-10-19 实机四档：出厂 / ssr / taa / fsr，pass 数与
 * 名单全等——`compileRenderGraph` 对 pass 是 1:1 保序的，结构上必然），**不代表来源正确**：
 * 声明与产物之间有一个「脏窗口」（`applyPassToggles` 改 desc 之后、`recompileGraphIfNeeded`
 * 换图之前；重编译失败时脏位保留、分歧跨帧持续，见 `reportRecompileFailure` 的重试路径）。
 * 能力段回答的是「这一帧实际在画什么」= 编译产物；「声明想要什么但还没落图」由 `dirty`
 * 一个布尔说清。判据 = `tests/test_rpc_capabilities.cppm` 的脏窗口用例（变异「passes 改从
 * desc 取」让它红，计划 §6 判据 ①）。
 *
 * ## rtBuilt：遍历图的附件、逐个问缓存（方向约束 §3.3）
 *
 * 「这张 RT 建没建」经 `rtBuilt` 回调注入（生产调用点 = `RenderTargetCache::isBuilt`），
 * 本函数**不碰设备**——名单永远来自 `compiled.attachments`，缓存只是被问的那一方；
 * 反过来枚举缓存会把「缓存里有什么」当成能力真相（孤儿条目 / 还没 ensure 的附件，两个
 * 方向都会错）。回调对**非图属 RT 档**（swapchain / depth / buffer）不被调用——它们
 * 不占 RT 缓存，问它们没有意义（`ensureOffscreenAttachments` 的穷尽 switch 是这一档
 * 归属的权威）。
 *
 * ## 尺寸口径
 *
 * 图属 RT 的 width/height = 执行器同一公式（`resolvedRtExtent`：独立 extent 优先，
 * 跟随档 = 渲染网格 × extentScale）；swapchain / depth = 渲染网格；buffer 档无图像
 * 尺寸恒 0（字节数在 buffer 注册表，不在这一段）。
 *
 * @param graph    图声明面（只读 `isDirty()`；名单不从它取，见上）
 * @param compiled 编译产物（能力段内容的唯一来源；执行器当前持有的那一份）
 * @param rtBuilt  按名问「这张 RT 建没建」（生产 = RenderTargetCache::isBuilt；单测注入
 *                 录制器核对「逐个问、只问图属 RT」）
 * @param renderExtent 渲染网格（extentBase=render 的跟随基准，与 ensureOffscreenAttachments
 *                     同口径）
 * @param swapchainExtent 上屏 extent（extentBase=swapchain 的跟随基准，阶段 1）
 * @param frame    本快照属于哪一帧（运行期图可被 PUT /graph/state 热插拔，没有帧号无法复现）
 * @return capabilities 段的 JSON 对象（键集 = `kdx/rpc_schema.lua` 的 `stateCapabilities`）
 */
export nlohmann::json rpcCapabilitiesJson(const DynamicRenderGraph& graph,
	const CompiledRenderGraph& compiled,
	const std::function<bool(std::string_view)>& rtBuilt,
	vk::Extent2D renderExtent, vk::Extent2D swapchainExtent, uint32_t frame) {
	nlohmann::json attachments = nlohmann::json::array();
	for (const auto& att : compiled.attachments) {
		nlohmann::json entry;
		entry["name"] = att.name;
		entry["kind"] = std::string { kindName(att.kind) };
		entry["format"] = att.format;  // 声明拼写原样（"inherit" / 具名），解析后的 vk::Format 是另一件事
		// S4.5：预规划占位且本帧没有任何 pass 引用它。工具（smoke 的门关判据）据此把
		// 「资源已常驻」与「特性已开启」分开；被引用后 compile 会把 reserved 清掉。
		if (att.reserved)
			entry["reserved"] = true;
		// 穷尽 switch（不写 default）：新增第六档 kind 必须在这里回答
		// 「占不占 RT 缓存、尺寸怎么算」——漏答编译不过，而不是静默少一个字段。
		switch (att.kind) {
			case RgAttachmentKind::swapchain:
			case RgAttachmentKind::depth:
				entry["width"] = renderExtent.width;
				entry["height"] = renderExtent.height;
				break;
			case RgAttachmentKind::offscreen:
			case RgAttachmentKind::depthOffscreen: {
				const vk::Extent2D base = att.extentBase == RgAttachmentExtentBase::swapchain
					? swapchainExtent : renderExtent;
				const auto rt = resolvedRtExtent(att.extent, att.extentScale, base);
				entry["width"] = rt.width;
				entry["height"] = rt.height;
				entry["rtBuilt"] = rtBuilt(att.name);
				break;
			}
			case RgAttachmentKind::buffer:
			// AS 同 buffer：没有图像尺寸（句柄/地址在 RtAssembly，字节数不在这一段）。
			case RgAttachmentKind::accelerationStructure:
				entry["width"] = 0u;
				entry["height"] = 0u;
				break;
		}
		attachments.push_back(std::move(entry));
	}
	nlohmann::json passes = nlohmann::json::array();
	for (uint32_t order = 0; order < compiled.passes.size(); ++order) {
		const auto& pass = compiled.passes[order];
		nlohmann::json entry;
		entry["name"] = pass.name;
		entry["kind"] = std::string { kindName(pass.kind) };
		entry["state"] = pass.state;  // blit 档恒空串（编译产物透传声明，blit 无动态状态）
		if (!pass.entryState.empty())
			entry["entryState"] = pass.entryState;  // S4.5：条目变体名（空 = 用 state）
		entry["order"] = order;       // 执行序 = 编译产物下标（骨架版编译器不重排）
		passes.push_back(std::move(entry));
	}
	return nlohmann::json {
		{"frame", frame},
		{"dirty", graph.isDirty()},
		{"attachments", std::move(attachments)},
		{"passes", std::move(passes)},
	};
}

/**
 * `/state` 的 `fsr` 段入参：FSR 的**申报侧 + 生效侧**事实 + 阶段 5 五枚运行期旋钮（能力观测批 2）。
 *
 * 为什么这一段是 `capabilities` 的**兄弟段**而不是塞进能力段：能力段的内容一律从
 * 编译产物现算（§3.1），而 FSR 的 context 构造、时域裁决、抖动接线不在编译图声明里
 *（`upscale` 节点体 preFrame/构造期事实），硬塞会把「能力段 = 图事实」这条来源单一性弄脏。
 * 「velocity 附件在图」推不出「FSR context 真起来了」，所以这枚判据需要自己的出口，
 * 而不是复用附件名单。
 *
 * 取数分工（每枚只有一个来源，调用点 = rpcHandleState）：
 *  - `gateOpen` / `temporalConfig` = 申报侧（SceneEnv，装配期回填的配置原值）；
 *  - `usable` / `temporalEffective` / 两对尺寸 = 生效侧（Renderer / FsrUpscaler 现状）。
 */
export struct RgFsrFacts {
	bool gateOpen = false;         ///< runtime.lua `aa == "fsr"` 门开（与接没接起来无关）
	bool usable = false;           ///< FSR context 真构造了（Renderer::fsrUsable）
	uint32_t renderWidth = 0;      ///< context 实收渲染宽（仅 usable 时有意义、才出键）
	uint32_t renderHeight = 0;     ///< context 实收渲染高
	uint32_t upscaleWidth = 0;     ///< context 实收上屏宽
	uint32_t upscaleHeight = 0;    ///< context 实收上屏高
	bool temporalEffective = false;///< vendor 时域累积历史在跑（= usable && 互斥裁决通过）
	bool temporalConfig = false;   ///< `fsr.temporal` 键原值（申报侧）
	bool jitterWired = false;      ///< Halton 抖动接进了投影（= usable && 配置 fsr.jitter）
	uint32_t jitterPhase = 0;      ///< 抖动序列周期（0 = 未接）
	/// 阶段 5：五枚运行期旋钮的**生效值**（来源 = registry ctx 的 FsrTunablesLive，与
	/// UpscaleOwnRuntime 每帧消费同一份 shared_ptr；缺键 = FsrTuning{} 默认）。
	FsrTuning tunables{};
};

/**
 * 捕获失败类别 → HTTP 状态码（**纯函数**，判据 = `tests/test_rpc_capabilities.cppm`）。
 *
 * 分工（`git:docs/archive/能力观测_plan.md` §4，用户 2026-10-19 定的原则「渲染能力不得用错误回包表示」）：
 *  - `unresolved` → **404**：请求**点名**的东西不存在（图里没这个附件 / 附件在但 RT 没建）。
 *    与未知路由同族 = 引用解析失败，属协议层；引擎没有「尝试」可言，所以不是能力评论。
 *  - `invalidArgument` → **400**：参数本身不合协议（gbuf 通道号不在词表里）。
 * 🔴 客户端要问「引擎现在能不能给我 object_id」，读 `/state.capabilities`（那里是事实），
 *    不是靠这里回的错误码反推。
 * 为什么住在**本模块**而不是 `debug_rpc_exec`：那是个有 impl 分区的模块，同一个函数在主接口
 * 声明、在 impl 定义时，若参数类型跨模块（此处 = frame_capture 的枚举），clang 会把两处当成
 * 两个候选而报 call ambiguous（实测）。纯函数放这个零设备模块里既绕开它，又保住可测。
 * @param kind 失败类别（由产生失败的层给，见 `CaptureFailureKind`）
 * @return HTTP 状态码
 */
export uint16_t rpcStatusForCaptureFailure(CaptureFailureKind kind) {
	// 不写 default：类别由产生层给全，加档不写分支 = 编译不过。
	switch (kind) {
	case CaptureFailureKind::unresolved: return 404;
	case CaptureFailureKind::invalidArgument: return 400;
	}
	// 不可达：上面穷尽了枚举。写成 500 而不是 __builtin_unreachable，是为了让「哪天加档忘了写
	// 分支」退化成「回一个诚实的内部错误」（客户端据此去看引擎日志），而不是退化成 UB（编译器
	// 已先 -Werror 拦下）。先例 = debug_rpc_shape.cppm 的 rpcFieldTypeOk。
	return 500;
}

/**
 * `fsr` 段拼装（纯函数；键集 = `kdx/rpc_schema.lua` 的 `stateFsr`）。
 *
 * 尺寸四键**只在 usable = true 时出现**（未构造就没有「实收尺寸」这个事实可报——
 * 报 0 会把「没构造」与「构造在 0×0 上」塌成同一个值，正是批 2 要消灭的那类塌陷）。
 * 其余七键恒在（六枚标量 + `tunables`）：消费者侧**缺键必须是错**（计划 §5 硬规则 1），
 * 所以这里一个默认值都不给。
 *
 * @param f 申报/生效/旋钮事实（来源分工见 RgFsrFacts 注释）
 * @return fsr 段的 JSON 对象
 */
export nlohmann::json rpcFsrJson(const RgFsrFacts& f) {
	nlohmann::json tunables = nlohmann::json::object();
	tunables["sharpness"] = f.tunables.sharpness;
	tunables["velocityFactor"] = f.tunables.velocityFactor;
	tunables["reactivenessScale"] = f.tunables.reactivenessScale;
	tunables["shadingChangeScale"] = f.tunables.shadingChangeScale;
	tunables["accumulationAddedPerFrame"] = f.tunables.accumulationAddedPerFrame;
	tunables["minDisocclusionAccumulation"] = f.tunables.minDisocclusionAccumulation;
	nlohmann::json out {
		{"gateOpen", f.gateOpen},
		{"usable", f.usable},
		{"temporalEffective", f.temporalEffective},
		{"temporalConfig", f.temporalConfig},
		{"jitterWired", f.jitterWired},
		{"jitterPhase", f.jitterPhase},
		{"tunables", std::move(tunables)},
	};
	if (f.usable) {
		out["renderWidth"] = f.renderWidth;
		out["renderHeight"] = f.renderHeight;
		out["upscaleWidth"] = f.upscaleWidth;
		out["upscaleHeight"] = f.upscaleHeight;
	}
	return out;
}

}  // namespace Knodax
