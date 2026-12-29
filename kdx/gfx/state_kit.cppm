module;
export module state_kit;
import kdxfmt;

import kdxstd;
import kdxvk;
import shader;
import shadow_config;      // shadowConfig().csm.slopeBias（kdxbase 配置单例，向下 import 合法）
import pass_vocabulary;  // kAllPassStates（状态名词表单一真相源）+ stateNamesCoverAll

namespace Knodax {

/**
 * pass 动态状态表（Phase 10 批次 0 手术 1：自 Renderer 摘出）。
 *
 * 持有全部命名状态的**值集合**（名单不在本注释抄写，真相源 = kAllPassStates）+ edS3 能力门。状态名 = pass_vocabulary 的
 * `kAllPassStates`（单一真相源：名字与类别都在那张表，本类的键集合由
 * `stateNamesCoverAll` 在编译期与它绑定）；图侧"哪些名字合法"按类别分档校验
 * （Renderer 构造期 validateRenderGraphForExecutor）。viewport/scissor 依赖窗口尺寸，
 * 不在状态内（applyDynamicState 参数传入；批 11.2 起 viewport 尺寸随 pass 渲染区域走，
 * 阴影图用其独立分辨率）。
 *
 * **加一个状态的流程**：pass_vocabulary 表加一行（含 scope）→ 本类加成员 + ctor 里
 * 写值 + kStateSlots 加一条。漏了最后一条 = static_assert 编译不过（本类曾与执行器
 * 词表、单测、Lua 头注释各抄一份名单，批 11.3-1d 加 izb_mask 时就漏了四处）。
 */
export class StateKit {
   public:
	/**
	 * 构建状态表。
	 * @param depthClipEnable edS3 能力门（DeviceContext 启动期一次探测；false =
	 *   扩展缺失，applyDynamicState 内 no-op 干净降级——"扩展缺失不 set"原则）
	 */
	explicit StateKit(bool depthClipEnable, bool conservativeDynamic = false)
		: depthClipDynamic(depthClipEnable), conservativeDynamic(conservativeDynamic) {
		// 透明段状态（Phase 5）：不透明段之外的差异三项——不写深度 + 开 alpha 混合 +
		// 背面剔除。cull 必要：关深度写后封闭网格（如 glTF 盒）的正反两面同屏各混合
		// 一次 = 有效 alpha 翻倍（实测 0.25 → 1-(1-0.25)²=0.4375）；剔除背面后
		// 每像素单层混合，alpha 语义正确。
		// opaque 段保持 eNone：不依赖几何绕序（旧内建 cube 的朝内绕序曾在批 12.1 核验，
		// 该几何已删，朝内坏样本留在 tests/test_procedural_geometry.cppm）。透明段 eBack
		// 对现网朝外的 model / proc_* 网格剔除背面、保留正面 = 单层混合；绕序朝内的封闭
		// 网格会反过来显示内侧——绕序是资产数据契约，不由本处状态兜底。
		transparentState.depthWrite = false;
		transparentState.colorBlend = true;
		transparentState.cullMode = vk::CullModeFlagBits::eBack;
		// 天空盒段状态（skyboxState，大三角 z=1 + LEQUAL + 不写深度）已随 forward 绘制
		// 机制删除（2026-10-18 图变体收敛刀②.2）。
		// Phase 7 D1：deferred light pass —— 全屏终图，无深度附件（depth 无关）、cull none
		//（大三角绕序不剔）、不混合。depthTest 显式关：全屏终图语义（light pass 无深度
		// 附件、大三角 z=1 不测深）
		lightState.depthTest = false;
		lightState.depthWrite = false;
		lightState.cullMode = vk::CullModeFlagBits::eNone;
		// Phase 8 批次 ①：tonemap pass —— 与 light 同形（全屏终图、无深度附件、绕序不剔、
		// 不混合；scene_hdr→swapchain 全屏覆盖，深度无关）
		tonemapState.depthTest = false;
		tonemapState.depthWrite = false;
		tonemapState.cullMode = vk::CullModeFlagBits::eNone;
		// Phase 11 批 11.4：ao pass —— 与 tonemap 同形（全屏终图、**不挂深度附件**
		// （深度只作 sampleRead 输入，渲染期不参与深度测试/写入）、绕序不剔、不混合）。
		aoState.depthTest = false;
		aoState.depthWrite = false;
		aoState.cullMode = vk::CullModeFlagBits::eNone;
		// 2026-11-06：rtao pass —— 与 ao **同形**（RTAO 是另一条 AO 通道，不是另一种光栅形态：
		// 同样全屏大三角、深度只作 sampleRead 输入、不挂深度附件、不混合）。
		rtaoState.depthTest = false;
		rtaoState.depthWrite = false;
		rtaoState.cullMode = vk::CullModeFlagBits::eNone;
		// docs/ssgi_gtao_plan.md 阶段 2：gtao_upsample pass —— 与 ao/rtao 同形（GTAO 的
		// 全分辨率联合双边上采样全屏终图：不挂深度附件、不混合、全屏大三角）。
		gtaoUpsampleState.depthTest = false;
		gtaoUpsampleState.depthWrite = false;
		gtaoUpsampleState.cullMode = vk::CullModeFlagBits::eNone;
		// docs/ssgi_gtao_plan.md 阶段 3（批 3A）：ssgi_apply pass —— 全屏大三角、无深度附件、
		// 硬件预乘加色合入 scene_hdr（frag 恒输出 alpha=0 ⟹ 颜色 = ONE/ONE_MINUS_SRC_ALPHA
		// 退化为纯加色，alpha = ONE/ONE_MINUS_SRC_ALPHA 且 src.a=0 ⟹ dst.a 不变）。
		ssgiApplyState.depthTest = false;
		ssgiApplyState.depthWrite = false;
		ssgiApplyState.cullMode = vk::CullModeFlagBits::eNone;
		ssgiApplyState.colorBlend = true;
		ssgiApplyState.premultipliedBlend = true;
		// 2026-11-07 债-178：contact_shadow pass —— 与 ao **同形**（接触阴影是另一条全屏
		// 光线追踪 pass，不是另一种光栅形态：同样全屏大三角、G-buffer 只作 sampleRead 输入、
		// 不挂深度附件、不混合）。
		contactShadowState.depthTest = false;
		contactShadowState.depthWrite = false;
		contactShadowState.cullMode = vk::CullModeFlagBits::eNone;
		// 2026-11-21 前向点光硬阴影：与 ao / contact_shadow **同形**（另一条全屏光追 pass，
		// G-buffer 只作 sampleRead 输入、不挂深度附件、不混合）。
		pointShadowState.depthTest = false;
		pointShadowState.depthWrite = false;
		pointShadowState.cullMode = vk::CullModeFlagBits::eNone;
		// 批 12.6：taa pass —— 与 ao 同形（全屏、无深度附件参与（深度只作 sampleRead
		// 输入做重投影）、绕序不剔、不混合；写 taa_out 由 tonemap 消费）
		taaState.depthTest = false;
		taaState.depthWrite = false;
		taaState.cullMode = vk::CullModeFlagBits::eNone;
		// 批 14.5：ao_apply pass —— 与 ao/taa 同形（全屏、不挂深度附件、绕序不剔、不混合；
		// 写 ao_applied 供时域滤波器（FSR）消费。见 shaders/ao_apply.frag.slang 头注释）
		aoApplyState.depthTest = false;
		aoApplyState.depthWrite = false;
		aoApplyState.cullMode = vk::CullModeFlagBits::eNone;
		// 批 15.3-B：ssr_trace pass —— 与 ao/taa 同形（半分辨率全屏 march、不挂深度附件、
		// 绕序不剔、**不混合**：写 ssr_trace RT 的是预乘结果，不是叠加项）。
		// 批 15.1：ssr pass —— 与 ao/taa 同形（全分辨率、**不挂深度附件**（深度/G-buffer 只作
		// sampleRead 输入）、绕序不剔、不混合；模糊后 additive 合成写 ssr_applied。
		// 见 shaders/ssr_trace.frag.slang / ssr_apply.frag.slang 头注释）
		ssrTraceState.depthTest = false;
		ssrTraceState.depthWrite = false;
		ssrTraceState.cullMode = vk::CullModeFlagBits::eNone;
		ssrState.depthTest = false;
		ssrState.depthWrite = false;
		ssrState.cullMode = vk::CullModeFlagBits::eNone;
		// 批 14.4：velocity pass —— 与 ao/taa 同形（全屏、**不挂深度附件**（深度只作
		// sampleRead 输入做重投影）、绕序不剔、不混合；写 velocity RT 供 FSR / 诊断消费）
		velocityState.depthTest = false;
		velocityState.depthWrite = false;
		velocityState.cullMode = vk::CullModeFlagBits::eNone;
		// D 批（债-35 ②）：蒙皮速度 prepass。与 picking 同形（复用 scene depth 做可见性测试、
		// 不写深度），但比较算符用 **EQUAL**（严格命中已写深度的蒙皮像素，避免 less 让被遮住的
		// 背面也写速度）；cull none（与 model.mesh 一致，绕序是资产数据契约）。
		// 🔴 depthWrite = false 是红线：下游 IZB / EVSM / 接触阴影读到的深度必须逐位不变。
		velocitySkinnedState.depthTest = true;
		velocitySkinnedState.depthWrite = false;
		velocitySkinnedState.depthCompareOp = vk::CompareOp::eEqual;
		velocitySkinnedState.cullMode = vk::CullModeFlagBits::eNone;
		// Phase 10 批 10.5：picking pass —— depth **只测不写**（复用 scene depth 得可见层，
		// 不污染后续 transparent 段）；其余 = opaque 同（cull 后端面剔与 opaque 一致即可，
		// id 归属 = 可见前表面）
		pickingState.depthWrite = false;
		pickingState.depthCompareOp = vk::CompareOp::eLessOrEqual;  // 与 scene depth 同面等值（eLess 全拒 = 实测踩坑）
		// Phase 10 批 10.7：highlight pass —— depth 只测不写（与 picking 同理：被高亮物体
		// 已在 scene depth 里，此处只借它做可见性测试）+ 开 alpha 混合（高亮是叠加在成片
		// 上的半透明边缘光）+ 剔背面（同 transparent：双面材质若不剔，正反两面各混合一次
		// = 边缘光翻倍）。depthCompareOp 保持 eLessOrEqual（与已渲面等值，见 picking 踩坑）。
		highlightState.depthWrite = false;
		highlightState.depthCompareOp = vk::CompareOp::eLessOrEqual;
		highlightState.colorBlend = true;
		highlightState.cullMode = vk::CullModeFlagBits::eBack;
		// Phase 11 批 11.2 基建：阴影深度 pass 状态——**depth-only**（无色附件，写
		// depthOffscreen 阴影图）。显式写死三项意图，不靠 RenderState 默认值兜：
		// ① depthWrite = true + ② depthCompare = LESS（阴影图 = 光视最近深度，clear 1.0）；
		// ③ cullMode = **None**（双面写入）——配合"RADV 无保守光栅外扩余量"的结论
		// （git:docs/archive/phase11_plan.md §9：maxExtraPrimitiveOverestimationSize = 0，薄几何/单面片
		// 无法靠 fattening 挡漏光）。
		// 深度-only 管线接上后按实测调的两件事（旧注释原话"尚未调"，原始记录 =
		// git:docs/archive/phase11_plan.md §10.4 取舍 1），本批**调掉一件、留一件**：
		//   · slope-scaled depth bias = 已接上，见下面两行（键 = csm.slope_bias，出厂 16）。
		//   · 采样侧 normal offset = **仍未做**：它改的是 shadow.slang 的采样点沿法线偏移，
		//     与这里的光栅侧偏置是两个独立旋钮（实测斜率偏置已把掠射面痤疮压到 0.079/0.068，
		//     够不够、要不要再叠 normal offset 是下一刀的事，别在这里替它占位）。
		shadowState.depthWrite = true;
		shadowState.depthCompareOp = vk::CompareOp::eLess;
		shadowState.cullMode = vk::CullModeFlagBits::eNone;
		// **硬件斜率深度偏置**（configs/shadow.lua 的 `csm.slope_bias`）：掠射面自阴影痤疮的
		// 光栅侧解法，单位 = Vulkan depthBiasSlopeFactor（无量纲），默认 16 的实测读数与
		// 「为什么不是常数 bias」→ `ShadowCsmTuning::slopeBias` 注释。0 = 关（连 enable 一起关）
		// ⟹ 与本键加入前**逐位相同**，这是门关逐位不变证明的取数口径。
		// 🔴 **时序契约**（本行读单例的前提，实测构造顺序而非猜测）：StateKit 是 Renderer 的
		//   成员（vkrenderer.cppm），Renderer 在 main 的 assembleBackEnd（main_impl.cppm 装配段）
		//   里构造，而 `setShadowConfig()` 在更早的 loadAllConfigs（同文件 :148）——main 的第一段。
		//   同一窗口内 runGateLint（:776）读 shadowConfig() 是同一先例，不是新发明的依赖。
		//   `just test` 里不加载配置 → 拿到的是 `ShadowConfig{}` 出厂默认（单例注释承诺的形态），
		//   不是未初始化内存。
		shadowState.depthBiasSlope = static_cast<float>(shadowConfig().csm.slopeBias);
		shadowState.depthBiasEnable = shadowState.depthBiasSlope > 0.0f;
		// 批 11.3-1d：IZB mask pass —— 零附件光空间重放（viewport = 光网格 G×G）：
		// 无深度测试/写入（遮挡判定在 frag 走链，光栅只出覆盖）、双面（投影体背面也
		// 遮光）、**OVERESTIMATE 保守覆盖**（FTIZB 正确性命门：cell 被三角"擦边"必须
		// 出 fragment，判定精度由 edge test 收，1d spike 判据③' 钉死）。
		izbMaskState.depthTest = false;
		izbMaskState.depthWrite = false;
		izbMaskState.cullMode = vk::CullModeFlagBits::eNone;
		izbMaskState.conservative = true;
		// 下一批收口第 3 刀：点光 EVSSM face 深度图集 pass。它与方向光阴影深度 pass 是
		// 同一件事（depth-only、双面写、斜率偏置），值直接拷 shadowState——写成第二份
		// 字面量就会在 slope_bias 调整时漂一半（face 图集与主阴影图偏置不一致 = 面接缝）。
		pointEvssmFaceState = shadowState;
		// VFX 粒子绘制（P2 图形侧）：graphics 档自定义节点，图属颜色附件 vfx_out（load/store，
		// 写不写深度由本状态定）。逐项理由：
		//  · depthTest 开：粒子要对场景深度做 soft test（fragment 采样 depth 做软边衰减），
		//    不测深会让远处烟尘盖住近处物体；
		//  · depthWrite 关：粒子不写 G-buffer 深度、不投影、不参与后续 pass 的深度链
		//    （计划 §4.2 明确「粒子不写 G-buffer、不投影」）；
		//  · colorBlend 开：加色 / 预乘 alpha 混合（HDR 加色为主，计划 §4.2「混合/深度」）；
		//  · cullMode eNone：billboard 四边形由 mesh shader 按相机朝向现生成，绕序不是资产
		//    契约、会随视角翻转；剔一面会让一半视角的粒子消失。与 opaque 同一条「不依赖
		//    几何绕序」纪律。
		vfxDrawState.depthTest = true;
		vfxDrawState.depthWrite = false;
		vfxDrawState.colorBlend = true;
		vfxDrawState.cullMode = vk::CullModeFlagBits::eNone;
		// · depthCompareOp LESS_OR_EQUAL：粒子与已有不透明几何同深时仍画（等深是合法共面），
		//   与默认 LESS 的唯一差别就是共面那一格；
		// · premultipliedBlend：frag 恒输出预乘色（vfx_draw.frag.slang 头注释），混合因子必须是
		//   ONE / ONE_MINUS_SRC_ALPHA；add 档靠 frag 输出 alpha=0 退化纯加色。
		vfxDrawState.depthCompareOp = vk::CompareOp::eLessOrEqual;
		vfxDrawState.premultipliedBlend = true;
	}

	/**
	 * 图 pass.state 名 → 动态状态（Renderer 构造期校验保证图内名字全部可解析，
	 * 未知名 = 校验遗漏的编程错误，抛出）。
	 *
	 * 表驱动（2026-10-02）：名字集合 = pass_vocabulary::kAllPassStates，编译期由
	 * `stateNamesCoverAll` 绑定（本表加名 / 词表加名而另一侧没跟 = 编译不过）。
	 * @param name 状态名（全量词表见 pass_vocabulary::kAllPassStates）
	 * @return 状态 const 引用（成员存储，录制期 applyDynamicState 消费）
	 */
	[[nodiscard]] const RenderState& stateFor(std::string_view name) const {
		for (const auto& slot : kStateSlots)
			if (slot.name == name)
				return this->*(slot.state);
		throw std::runtime_error(fmt::format(
			"StateKit::stateFor: unknown state '{}' (executor validation bypassed)", name));
	}

	/**
	 * edS3 depthClipEnable 动态状态能力门（applyDynamicState 第 4 参消费）。
	 * @return true = 设备支持 extendedDynamicState3DepthClipEnable，逐 pass 可 set
	 */
	[[nodiscard]] bool depthClipDynamicEnabled() const { return depthClipDynamic; }

	/**
	 * 批 11.3-1d：EDS3 保守光栅模式动态位能力门（applyDynamicState 第 6 参消费）。
	 * @return true = 设备启用 extendedDynamicState3ConservativeRasterizationMode
	 */
	[[nodiscard]] bool conservativeDynamicEnabled() const { return conservativeDynamic; }

   private:
	RenderState opaqueState{};      // opaque pass 默认状态（全默认，不依赖几何绕序）
	RenderState transparentState{}; // 不写深度 + 混合 + 剔背面（见 ctor 注）
	RenderState lightState{};       // deferred light 全屏终图（见 ctor 注）
	RenderState tonemapState{};     // Phase 8 ①：HDR→LDR tonemap 全屏终图（与 light 同形，见 ctor 注）
	RenderState aoState{};          // Phase 11 批 11.4：SSAO 全屏终图（与 tonemap 同形，见 ctor 注）
	RenderState rtaoState{};        // 2026-11-06：RTAO 通道全屏终图（与 ao 同形，见 ctor 注）
	RenderState gtaoUpsampleState{};  // 阶段 2：GTAO 联合双边上采样全屏 pass（与 ao 同形，见 ctor 注）
	RenderState ssgiApplyState{};     // 阶段 3：SSGI 联合双边上采样 + 预乘加色合入 scene_hdr（见 ctor 注）
	RenderState contactShadowState{};  // 2026-11-07 债-178：接触阴影全屏终图（与 ao 同形，见 ctor 注）
	RenderState pointShadowState{};     // 2026-11-21：前向点光硬阴影全屏终图（与 ao 同形，见 ctor 注）
	RenderState velocityState{};    // 批 14.4：逐像素速度场 pass（与 ao 同形，见 ctor 注）
	RenderState velocitySkinnedState{};  // D 批：蒙皮速度 prepass（depth EQUAL / 不写深度，见 ctor 注）
	RenderState taaState{};         // 批 12.6：TAA 全屏 pass（与 ao 同形，见 ctor 注）
	RenderState aoApplyState{};     // 批 14.5：AO 施加专用全屏 pass（与 ao 同形，见 ctor 注）
	RenderState ssrTraceState{};    // 批 15.3-B：半分辨率 SSR march pass（与 ao 同形，见 ctor 注）
	RenderState ssrState{};         // 批 15.1：屏幕空间反射全屏 pass（与 ao 同形，见 ctor 注）
	RenderState pickingState{};     // Phase 10 批 10.5：id pass 复用 scene depth 只测不写（见 ctor 注）
	RenderState highlightState{};   // Phase 10 批 10.7：高亮 pass 叠加成片（混合 + 剔背面，见 ctor 注）
	RenderState shadowState{};      // Phase 11 批 11.2：阴影 depth-only pass（写 depthOffscreen，见 ctor 注）
	RenderState izbMaskState{};     // 批 11.3-1d：IZB mask 光空间重放（零附件 + 保守覆盖，见 ctor 注）
	RenderState pointEvssmFaceState{};  // 下一批收口第 3 刀：点光 EVSSM face 图集（= shadowState 拷贝，见 ctor 注）
	RenderState vfxDrawState{};         // P2 图形侧：VFX 粒子绘制（测深开/不写深/混合/不剔面，见 ctor 注）
	bool depthClipDynamic = false;
	bool conservativeDynamic = false;  ///< 批 11.3-1d：EDS3 保守光栅动态位能力门

	/** 状态名 → 成员存储（stateFor 表驱动查表用；名字侧真相在 pass_vocabulary）。 */
	struct StateSlot {
		std::string_view name;
		const RenderState StateKit::* state;
	};

	/**
	 * 名字 ↔ 成员指针表（顺序 = kAllPassStates 声明序，长度由词表定）。
	 * 与词表的同名同数由下面的 static_assert 保证：**加状态名忘了在这里登记
	 * （或反之）= 编译不过**，不再是"运行到那条 pass 才抛 / 永远走不到的死名"。
	 */
	static constexpr std::array<StateSlot, kAllPassStates.size()> kStateSlots{{
		{"opaque", &StateKit::opaqueState},
		{"transparent", &StateKit::transparentState},
		{"picking", &StateKit::pickingState},
		{"highlight", &StateKit::highlightState},
		{"shadow", &StateKit::shadowState},
		{"light", &StateKit::lightState},
		{"ao", &StateKit::aoState},
		{"rtao", &StateKit::rtaoState},
		{"gtao_upsample", &StateKit::gtaoUpsampleState},
		{"ssgi_apply", &StateKit::ssgiApplyState},
		{"contact_shadow", &StateKit::contactShadowState},
		{"point_shadow", &StateKit::pointShadowState},
		{"velocity", &StateKit::velocityState},
		{"velocity_skinned", &StateKit::velocitySkinnedState},
		{"taa", &StateKit::taaState},
		{"ao_apply", &StateKit::aoApplyState},
		{"ssr_trace", &StateKit::ssrTraceState},
		{"ssr", &StateKit::ssrState},
		{"tonemap", &StateKit::tonemapState},
		{"izb_mask", &StateKit::izbMaskState},
		{"point_evssm_face", &StateKit::pointEvssmFaceState},
		{"vfx_draw", &StateKit::vfxDrawState},
	}};
	static_assert(stateNamesCoverAll(kStateSlots),
		"StateKit::kStateSlots 与 pass_vocabulary::kAllPassStates 必须同名同数"
		"（加状态 = 两处各一行；词表还决定它被哪档图校验承认）");
};

}  // namespace Knodax
