module;
/**
 * shader_registry:fullscreen —— 全屏后处理 pass 条目组（tonemap / ao / rtao / contact_shadow /
 * velocity / ao_apply / taa / ssr_trace / ssr）实现单元（批 15.1 前半自 :impl 拆出，先例 = vk_renderer:offgraph；
 * 批 15.3-B：ssr 拆成 trace + apply 两条目）。
 *
 * 拆的 cohesion 判据：这些 add*Entry 是**同一形状**的三件套——全屏 drawLight pass、
 * 单条目去重（pipelineIndex(name) 早退）、extra = 烘死堆槽、无 mesh 顶点。与 :impl 里
 * 「按资产/克隆批量建条目」的 addModelEntry / addCloneEntries / addShadowEntry 是两个
 * 变化面（后者按 slot/元组去重、可多条目）。
 */
module shader_registry:fullscreen;
import kdxfmt;

import shader_registry;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import shadow_config;  // ContactShadowMode（addContactShadowEntry 按档选 spec）
import kdxstd;
import kdxvk;
import kdxlogger;
import vk_device;
import vk_resources;
import shader;

namespace Knodax {

	// Phase 8 批次 ①：tonemap pass 条目（仿 addLightEntry 单条目形态）。import scene
	// 仅读 @56 曝光（exposure 键；出厂值在 sidecar 的 scene 段），hasSceneData = true；extra 仅
	// scene_hdr 采样槽 + 共享 sampler。执行器 drawLight 分支按 state 名 "tonemap" 取本条目。
	uint32_t ShaderRegistry::addTonemapEntry(uint32_t sceneHdrSlot, uint32_t aoSlot,
		uint32_t samplerSlot, std::string_view stateName) {
		if (auto idx = pipelineIndex(stateName))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("tonemap");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: tonemap");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（tonemap mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		b.extra = {
			{.binding = 4, .sampler = false, .heapSlot = sceneHdrSlot},
			{.binding = 5, .sampler = true, .samplerHeapOffset = samplerHeapOffset},
			// Phase 11 批 11.4：ao 遮蔽量（施加强度 0 时逐位旁路，绑定恒在）
			{.binding = 6, .sampler = false, .heapSlot = aoSlot},
		};
		auto entry = PipelineEntry{.name = std::string{stateName},
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"tonemap"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		fullscreenStates.push_back(std::string{stateName});
		if (auto* logger = KDXLogger::getInstance())
			logger->debug(
				"pipeline entry: {} (scene_hdr slot {}, ao slot {}) → 下标 {}",
				stateName, sceneHdrSlot, aoSlot, index);
		return index;
	}

	/**
	 * addRtaoEntry 实现（契约见接口注释；2026-11-06 AO 双通道重构）。条目名 = spec 名 =
	 * pass state = `"rtao"` 三处同名，执行器按 state 查条目 ⟹ 少建这一条 = Renderer 构造期
	 * throw 点名 state（不是静默不画）。
	 */
	uint32_t ShaderRegistry::addRtaoEntry(uint32_t depthSlot, uint32_t normalSlot,
		uint32_t tlasSlot, uint32_t samplerSlot) {
		if (auto idx = pipelineIndex("rtao"))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("rtao");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: rtao");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		// 号 = `fragment_bindings_generated` 按**binding 变量名**查（债-185）。
		// 🔴 手抄号为什么必须消失：shader 改 `[[vk::binding(N)]]` 而 C++ 不动时，没有编译错、
		// 没有反射校验，只有启动期 `VUID-VkShaderCreateInfoEXT-flags-11292` 才炸（响亮但晚）。
		// 现在号从构建期反射产物来：shader 改号 = 表跟着变（SHA1 守卫逼 just reflect）；
		// 名字打错/删了 = 本函数构造期抛并点名 shader + 错名（不是启动期 VUID）。
		const std::string shaderKey = computeShaderKey(spec->fragSpv);
		const auto fragmentBinding = [&](std::string_view name) -> uint32_t {
			if (const auto binding = resolveFragmentBinding(shaderKey, name))
				return *binding;
			throw std::runtime_error(fmt::format(
				"addRtaoEntry: shader '{}' 的接口表里没有 binding 名 '{}'"
				"（fragment_bindings_generated 由 just reflect 生成，名单见 cmake/KdxReflection.cmake）",
				shaderKey, name));
		};
		// 描述符类型也不在 C++ 侧表态：堆槽里躺着什么就是什么（TLAS 那枚由烘焙用
		// `eAccelerationStructureKHR` + pAddressRange 写入，见 rtgi_bake_gpu::writeBakeDesc）。
		b.extra = {
			// 深度图（eDepth aspect，与 SSAO 同一枚采样槽）
			{.binding = fragmentBinding("depthTex"), .sampler = false, .heapSlot = depthSlot},
			{.binding = fragmentBinding("pointSampler"), .sampler = true,
				.samplerHeapOffset = samplerHeapOffset},
		};
		b.extra.push_back(
			{.binding = fragmentBinding("normalTex"), .sampler = false, .heapSlot = normalSlot});
		b.extra.push_back(
			{.binding = fragmentBinding("g_tlas"), .sampler = false, .heapSlot = tlasSlot});
		auto entry = PipelineEntry{.name = "rtao",
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"rtao"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		if (auto* logger = KDXLogger::getInstance())
			logger->info("pipeline entry: rtao（RTAO，rtao.frag；depth slot {} / normal slot {} / "
				"TLAS slot {}）→ 下标 {}",
				depthSlot, normalSlot, tlasSlot, index);
		return index;
	}

	/**
	 * addGtaoUpsampleEntry 实现（契约见接口注释；docs/ssgi_gtao_plan.md 阶段 2）。条目名 =
	 * spec 名 = pass state = `"gtao_upsample"` 三处同名；binding 号同 addRtaoEntry 走构建期
	 * fragment 接口表按变量名查（债-185），不手抄。
	 */
	uint32_t ShaderRegistry::addGtaoUpsampleEntry(uint32_t depthSlot, uint32_t normalSlot,
		uint32_t gtaoRawSlot, uint32_t samplerSlot) {
		if (auto idx = pipelineIndex("gtao_upsample"))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("gtao_upsample");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: gtao_upsample");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		const std::string shaderKey = computeShaderKey(spec->fragSpv);
		const auto fragmentBinding = [&](std::string_view name) -> uint32_t {
			if (const auto binding = resolveFragmentBinding(shaderKey, name))
				return *binding;
			throw std::runtime_error(fmt::format(
				"addGtaoUpsampleEntry: shader '{}' 的接口表里没有 binding 名 '{}'"
				"（fragment_bindings_generated 由 just reflect 生成，名单见 cmake/KdxReflection.cmake）",
				shaderKey, name));
		};
		b.extra = {
			{.binding = fragmentBinding("depthTex"), .sampler = false, .heapSlot = depthSlot},
			{.binding = fragmentBinding("pointSampler"), .sampler = true,
				.samplerHeapOffset = samplerHeapOffset},
		};
		b.extra.push_back(
			{.binding = fragmentBinding("normalTex"), .sampler = false, .heapSlot = normalSlot});
		b.extra.push_back(
			{.binding = fragmentBinding("gtaoRawTex"), .sampler = false, .heapSlot = gtaoRawSlot});
		auto entry = PipelineEntry{.name = "gtao_upsample",
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"gtao_upsample"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		fullscreenStates.push_back("gtao_upsample");
		if (auto* logger = KDXLogger::getInstance())
			logger->info("pipeline entry: gtao_upsample（GTAO 联合双边上采样，gtao_upsample.frag；"
				"depth slot {} / normal slot {} / gtao_raw slot {}）→ 下标 {}",
				depthSlot, normalSlot, gtaoRawSlot, index);
		return index;
	}

	/**
	 * addSsgiApplyEntry 实现（契约见接口注释；docs/ssgi_gtao_plan.md 阶段 3）。条目名 =
	 * spec 名 = pass state = `"ssgi_apply"` 三处同名；binding 号同 addGtaoUpsampleEntry 走
	 * 构建期 fragment 接口表按变量名查（债-185），不手抄。scene 段走 fillSceneRegionSlots
	 * （含 54 材质扩展表），镜面场 75..80 走 appendSceneFieldSlots（specular_field 声明面）。
	 */
	uint32_t ShaderRegistry::addSsgiApplyEntry(uint32_t sceneHdrSlot, uint32_t depthSlot,
			uint32_t albedoSlot, uint32_t normalSlot, uint32_t positionSlot,
			uint32_t metalRoughSlot, uint32_t emissiveSlot, uint32_t aoSlot,
			uint32_t ssgiRawSlot, uint32_t samplerSlot) {
		if (auto idx = pipelineIndex("ssgi_apply"))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("ssgi_apply");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: ssgi_apply");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		const std::string shaderKey = computeShaderKey(spec->fragSpv);
		const auto fragmentBinding = [&](std::string_view name) -> uint32_t {
			if (const auto binding = resolveFragmentBinding(shaderKey, name))
				return *binding;
			throw std::runtime_error(fmt::format(
				"addSsgiApplyEntry: shader '{}' 的接口表里没有 binding 名 '{}'"
				"（fragment_bindings_generated 由 just reflect 生成，名单见 cmake/KdxReflection.cmake）",
				shaderKey, name));
		};
		b.extra = {
			{.binding = fragmentBinding("depthTex"), .sampler = false, .heapSlot = depthSlot},
			{.binding = fragmentBinding("pointSampler"), .sampler = true,
				.samplerHeapOffset = samplerHeapOffset},
			{.binding = fragmentBinding("albedoTex"), .sampler = false, .heapSlot = albedoSlot},
			{.binding = fragmentBinding("normalTex"), .sampler = false, .heapSlot = normalSlot},
			{.binding = fragmentBinding("positionTex"), .sampler = false, .heapSlot = positionSlot},
			{.binding = fragmentBinding("metalRoughTex"), .sampler = false,
				.heapSlot = metalRoughSlot},
			{.binding = fragmentBinding("emissiveTex"), .sampler = false,
				.heapSlot = emissiveSlot},
			{.binding = fragmentBinding("aoTex"), .sampler = false, .heapSlot = aoSlot},
			{.binding = fragmentBinding("ssgiRawTex"), .sampler = false, .heapSlot = ssgiRawSlot},
		};
		appendSceneFieldSlots(b, "ssgi_apply entry");
		// lights.slang 声明面（binding 81 diTileLightBuffer，import pbr 带入）：按变量名查到号
		// 并绑到 Resources 的持久槽；本 pass 不调 shadeLights 时 SPV DCE 掉 81，批 M 过滤不烘。
		b.extra.push_back({.binding = fragmentBinding("diTileLightBuffer"), .sampler = false,
			.heapSlot = res.diTileLightSlot()});
		// 静态点光八面体阴影图集（binding 82/83/84，pbr 经 static_point_shadow 声明）。
		appendStaticPointShadowSlots(b, "ssgi_apply entry");
		auto entry = PipelineEntry{.name = "ssgi_apply",
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"ssgi_apply"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		fullscreenStates.push_back("ssgi_apply");
		if (auto* logger = KDXLogger::getInstance())
			logger->info("pipeline entry: ssgi_apply（SSGI 联合双边上采样 + 预乘加色，ssgi_apply.frag；"
				"scene_hdr slot {} / depth slot {} / ssgi_raw slot {} / ao slot {}）→ 下标 {}",
				sceneHdrSlot, depthSlot, ssgiRawSlot, aoSlot, index);
		return index;
	}

	/**
	 * addContactShadowEntry 实现（契约见接口注释；债-178 接触阴影，2026-11-07 三档化）。
	 * **pass.state 恒为 `"contact_shadow"`**；条目名由 stateName 给（ss 档 = 基础名，rt 档 =
	 * `variantStateName` 产出的 `contact_shadow_rt`），执行器按 entryState 查条目 ⟹ 少建
	 * 该条目 = Renderer 构造期 throw 点名 state（`findMissingGraphEntry`，不是静默不画）。
	 * spec 由 mode 选（哪份 frag），与条目名不是同一个轴。
	 */
	uint32_t ShaderRegistry::addContactShadowEntry(ContactShadowMode mode, uint32_t depthSlot,
		uint32_t samplerSlot, uint32_t positionSlot, uint32_t normalSlot, uint32_t tlasSlot,
		std::string_view stateName) {
		// 档 → spec。🔴 穷尽 switch 不写 default（-Wcovered-switch-default 已第一方启用）：
		// 将来加第四档时编译器直接点名这里没改。
		const char* specName = nullptr;
		switch (mode) {
			case ContactShadowMode::off:
				// off = 装饰器没落图 = 调用方根本不该建条目。走到这里说明「图事实」与「档位」
				// 两个源已经对不上，静默挑一份 SPV = 造一条没有 pass 执行的条目（响亮失败）。
				throw std::runtime_error(
					"addContactShadowEntry: contact_shadow = off 不该建条目"
					"（门关 = 图里没有这条 pass，light 的 binding 17 指 1×1 白纹理）");
			case ContactShadowMode::screenSpace: specName = "contact_shadow_ss"; break;
			case ContactShadowMode::rayTraced: specName = "contact_shadow_rt"; break;
		}
		if (auto idx = pipelineIndex(stateName))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec(specName);
		if (!spec)
			throw std::runtime_error(fmt::format("pipeline spec not found: {}", specName));
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		// 🔴 号 = 两份 shader 文件（`contact_shadow_ss.frag.slang` / `contact_shadow_rt.frag.slang`）
		// 的「绑定面」段：4 = depth / 5 = point sampler / 6 = position / 7 = normal / 8 = TLAS。
		// 两档**共用** 6/7，4/5 只有 ss 声明、8 只有 rt 声明——本函数一次绑**并集**，SPV 没声明的
		// 由 `bakeBindingMappings` 按真声明集合裁掉（批 M）。为什么不做成「按档各写一份 binding」：
		// 两份 binding 会漂，而漂移不报错（并集 + 裁剪 = 只有一份代码）。
		// 两侧号不一致的后果**不是静默读错堆槽**：C++ 写 4 而 shader 声明 5 ⟹ 4 被裁掉、
		// 5 声明了却没有 mapping ⟹ 启动期 `VUID-VkShaderCreateInfoEXT-flags-11292` 当场炸（响亮）。
		// 本条目仍是手抄号（rtao 那条已改吃构建期接口表，债-185；本函数要两份 SPV 的并集，
		// 纳入同一产物是另一刀）。
		b.extra = {
			{.binding = 4, .sampler = false, .heapSlot = depthSlot},
			{.binding = 5, .sampler = true, .samplerHeapOffset = samplerHeapOffset},
			{.binding = 6, .sampler = false, .heapSlot = positionSlot},
			{.binding = 7, .sampler = false, .heapSlot = normalSlot},
		};
		// 🔴 8 号**按档追加**，不是"绑着无害"：没有 TLAS 时那枚描述符从未被
		// 写入堆槽（它由烘焙 `writeBakeDesc` 填），ss 档走到这里也会拿到一个
		// 无主槽号。4/5 两枚没这个问题——`ensureDepthSampleSlot` / `ensurePointSampler` 幂等且
		// 与 rtgi 无关（调用方保证已领）。
		if (mode == ContactShadowMode::rayTraced)
			b.extra.push_back({.binding = 8, .sampler = false, .heapSlot = tlasSlot});
		auto entry = PipelineEntry{.name = std::string{stateName},
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				stateName),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		fullscreenStates.push_back(std::string{stateName});
		if (auto* logger = KDXLogger::getInstance())
			logger->info("pipeline entry: {}（债-178 接触阴影，档 {}，{}；"
				"depth slot {} / position slot {} / normal slot {}{}）→ 下标 {}",
				stateName, contactShadowModeName(mode), specName, depthSlot, positionSlot,
				normalSlot,
				mode == ContactShadowMode::rayTraced
					? fmt::format(" / TLAS slot {}", tlasSlot) : std::string{}, index);
		return index;
	}

	/**
	 * addPointShadowEntry 实现（契约见接口注释；前向点光硬阴影，2026-11-21）。
	 * 条目名 = pass state = spec 名 = "point_shadow"——执行器按 state 查条目，缺 = Renderer
	 * 构造期 throw 点名 state。无 mode 参数：只有 "rt" 一档落图，"off" 时调用方根本不建条目。
	 */
	uint32_t ShaderRegistry::addPointShadowEntry(uint32_t positionSlot, uint32_t normalSlot,
		uint32_t tlasSlot, uint32_t pointEvssmSampleSlot, uint32_t pointEvssmSamplerSlot,
		std::string_view stateName) {
		if (auto idx = pipelineIndex(stateName))
			return *idx;
		// 形态决策表是唯一真相源：旧 "rt"（以及 off 之类的安全默认）选原版 SPV；
		// rt_ssp/evssm/hybrid 三档选策略变体（I2 Phase 2）。off 档调用方根本不建条目。
		const PointShadowMode pointMode = activeShadowFormPlan().pointShadows;
		const bool policyVariant = pointMode == PointShadowMode::rtSsp
			|| pointMode == PointShadowMode::evssm || pointMode == PointShadowMode::hybrid;
		const char* specName = policyVariant ? "point_shadow_policy" : "point_shadow";
		const Knodax::PipelineSpec* spec = findSpec(specName);
		if (!spec)
			throw std::runtime_error(fmt::format("pipeline spec not found: {}", specName));
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 22/24/31/35 随 import 带出）
		b.hasSceneData = true;
		// 号 = shaders/point_shadow.frag.slang「绑定面」段：6 = position / 7 = normal /
		// 8 = TLAS。无 sampler / 无 depth（只 Load G-buffer + TraceRayInline）。
		// 两侧号不一致的后果不是静默读错堆槽（同 addContactShadowEntry：mapping 按 SPV 真声明
		// 裁掉无 mapping 的号，而声明了却没 mapping 的号 = 启动期 VUID-11292 当场炸）。
		b.extra = {
			{.binding = 6, .sampler = false, .heapSlot = positionSlot},
			{.binding = 7, .sampler = false, .heapSlot = normalSlot},
			{.binding = 8, .sampler = false, .heapSlot = tlasSlot},
			// P2-I I1：点光可见度输出（RWStructuredBuffer<PointShadowWord>，binding 63；按灯数伸缩）。
			{.binding = 63, .sampler = false, .heapSlot = res.pointVisibilitySlot()},
			// lights.slang 声明面（binding 81 diTileLightBuffer；本 pass 读灯位只走 readGpuLight，
			// DCE 掉 81 ⟹ 批 M 过滤不烘；恒绑到 Resources 的持久槽以保声明面齐备）。
			{.binding = 81, .sampler = false, .heapSlot = res.diTileLightSlot()},
		};
		// 静态点光阴影图集（binding 82/83/84）：本 SPV 未声明时由批 M 过滤自动跳过。
		appendStaticPointShadowSlots(b, "point_shadow entry");
		if (policyVariant) {
			// I2 Phase 3c：策略变体的 SPV 声明点光 EVSSM 采样面（point_shadow_evssm.slang）。
			// 15 = 矩图全 mip 采样堆槽；16 = 线性 clamp sampler（偏移 = 槽号 × sampler 堆槽大小）。
			// 只加在策略变体上：旧 "point_shadow" 规格的行数与堆账逐位不变。
			b.extra.push_back(
				{.binding = 15, .sampler = false, .heapSlot = pointEvssmSampleSlot});
			b.extra.push_back({.binding = 16, .sampler = true,
				.samplerHeapOffset = pointEvssmSamplerSlot
					* res.getSamplerHeap().getDescriptorSize()});
		}
		auto entry = PipelineEntry{.name = std::string{stateName},
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				stateName),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		fullscreenStates.push_back(std::string{stateName});
		if (auto* logger = KDXLogger::getInstance())
			logger->info("pipeline entry: {}（前向点光阴影；spec {} = {}；position slot {} / "
				"normal slot {} / TLAS slot {}）→ 下标 {}", stateName, specName,
				policyVariant ? "策略变体 rt_ssp/evssm/hybrid" : "原版 rt",
				positionSlot, normalSlot, tlasSlot, index);
		return index;
	}

	/** addVelocityEntry 实现（契约见接口注释；批 14.4，仿 addRtaoEntry，少一个 sampler 绑定）。 */
	uint32_t ShaderRegistry::addVelocityEntry(uint32_t depthSlot) {
		if (auto idx = pipelineIndex("velocity"))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("velocity");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: velocity");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（velocity mesh = light.mesh 全屏大三角）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		b.extra = {
			// 深度图（eDepth aspect）；本 shader 用 Load 直取 ⟹ 无 sampler 绑定
			{.binding = 4, .sampler = false, .heapSlot = depthSlot},
		};
		auto entry = PipelineEntry{.name = "velocity",
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"velocity"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("pipeline entry: velocity (depth slot {}) → 下标 {}", depthSlot, index);
		return index;
	}

	/** addTaaEntry 实现（契约见接口注释；批 12.6，仿 addTonemapEntry 三步曲）。 */
	uint32_t ShaderRegistry::addAoApplyEntry(uint32_t colorSlot, uint32_t aoSlot,
		uint32_t samplerSlot, std::string_view stateName) {
		if (auto idx = pipelineIndex(stateName))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("ao_apply");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: ao_apply");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		b.extra = {
			{.binding = 4, .sampler = false, .heapSlot = colorSlot},
			{.binding = 5, .sampler = true, .samplerHeapOffset = samplerHeapOffset},
			{.binding = 6, .sampler = false, .heapSlot = aoSlot},
		};
		auto entry = PipelineEntry{.name = std::string{stateName},
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"ao_apply"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		fullscreenStates.push_back(std::string{stateName});
		return index;
	}

uint32_t ShaderRegistry::addTaaEntry(uint32_t colorSlot, uint32_t historySlot,
			uint32_t depthSlot, uint32_t samplerSlot, uint32_t pointSlot, uint32_t aoSlot,
			std::string_view stateName) {
		if (auto idx = pipelineIndex(stateName))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("taa");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: taa");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（taa mesh = light.mesh.spv 全屏大三角）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		const uint32_t pointHeapOffset =
			pointSlot * res.getSamplerHeap().getDescriptorSize();
		b.extra = {
			{.binding = 4, .sampler = false, .heapSlot = colorSlot},
			{.binding = 5, .sampler = false, .heapSlot = historySlot},
			{.binding = 6, .sampler = false, .heapSlot = depthSlot},
			{.binding = 7, .sampler = true, .samplerHeapOffset = samplerHeapOffset},
			{.binding = 8, .sampler = true, .samplerHeapOffset = pointHeapOffset},
			// 批 13.6：AO 施加点搬进本 pass（时域滤波之前）——与 tonemap 条目复用同一个 ao 槽
			{.binding = 9, .sampler = false, .heapSlot = aoSlot},
		};
		auto entry = PipelineEntry{.name = std::string{stateName},
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"taa"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		fullscreenStates.push_back(std::string{stateName});
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("pipeline entry: {} (color slot {}, history slot {}) → 下标 {}",
				stateName, colorSlot, historySlot, index);
		return index;
	}

	/** addSsrTraceEntry 实现（契约见接口注释；批 15.1 后半补齐 binding 9/10：albedo + 命中取色 sampler；
	 *  批 15.2 子步 C 补齐 11/12：env cubemap + sky sampler，命中处减 IBL specular 的重算源；
	 *  批 15.3-B 自 addSsrEntry 改名——march 体不变，模糊+合成拆给 addSsrApplyEntry；
	 *  P1-D1 补 binding 13：G-buffer emissive（.a = MaterialClass tag），减法改走
	 *  pbr.slang::shadeAmbient 后它决定植被归零/光源电介质/ext 路径与 light 同口径）。 */
	uint32_t ShaderRegistry::addSsrTraceEntry(uint32_t colorSlot, uint32_t normalSlot,
			uint32_t positionSlot, uint32_t metalRoughSlot, uint32_t depthSlot,
			uint32_t albedoSlot, uint32_t samplerSlot, uint32_t emissiveSlot) {
		if (auto idx = pipelineIndex("ssr_trace"))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("ssr_trace");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: ssr_trace");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		// 自身像素量全走 `Load`（不需要 sampler），binding 10 只服务命中点那**一次** `Sample`
		// ——命中 uv 是亚像素的，必须过滤。G-buffer 通道号镜像 light.frag（5=normal/6=position/
		// 7=metalrough/9=albedo）。
		// ⚠ sampler=true 的条目必须烘 **samplerHeapOffset（字节偏移）**而不是 heapSlot——
		// 消费端 shader.cppm 对 sampler 条目读 `e.samplerHeapOffset`（shader.cppm:488）。
		// 15.1 原样误写 `.heapSlot = samplerSlot`（偏移退化为 0）：本机 RADV reservedSlots=0
		// 且共享 sampler 恰在槽 0 ⟹ 碰巧正确、逐位判据全绿；NVIDIA reservedSlots=3024 ⟹
		// 命中取色 sampler 会绑进驱动保留区。形态照 addTaaEntry 同名偏移（:166）。
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		b.extra = {
			{.binding = 4, .sampler = false, .heapSlot = colorSlot},
			{.binding = 5, .sampler = false, .heapSlot = normalSlot},
			{.binding = 6, .sampler = false, .heapSlot = positionSlot},
			{.binding = 7, .sampler = false, .heapSlot = metalRoughSlot},
			{.binding = 8, .sampler = false, .heapSlot = depthSlot},
			{.binding = 9, .sampler = false, .heapSlot = albedoSlot},
			{.binding = 10, .sampler = true, .samplerHeapOffset = samplerHeapOffset},
			// P1-D1：MaterialClass tag（emissive.a）——减法按 light.frag 的分类口径走。
			{.binding = 13, .sampler = false, .heapSlot = emissiveSlot},
		};
		// 批 15.2 子步 C：env cubemap（11）+ sky sampler（12）——env **不是图附件**，走
		// PipelineBindings.extra（light pass 9/10 同法），渲染图零改动。绑定形态照
		// addLightEntry（shader_registry_impl.cppm:210-218）：env 已上传 = 正常绑定（heapSlot
		// 烘资源堆槽、sampler 烘 sky sampler 字节偏移，maxLod = mipLevels-1 是 GGX mip 链
		// 唯一入口）；未上传 = 占位 0/0（shader 端 mipRange=0 恒不采样，见 ssr_trace.frag 减法块）。
		if (const auto* envAsset = env.get()) {
			b.extra.push_back({.binding = 11, .sampler = false, .heapSlot = envAsset->heapSlot});
			b.extra.push_back({.binding = 12, .sampler = true,
				.samplerHeapOffset = env.ensureSkySampler(envAsset->mipLevels) *
					res.getSamplerHeap().getDescriptorSize()});
		} else {
			b.extra.push_back({.binding = 11, .sampler = false, .heapSlot = 0});
			b.extra.push_back({.binding = 12, .sampler = true, .samplerHeapOffset = 0});
		}
		// C3d：IBL 减法与 light.frag 必须同一入口/同一批镜面场槽（binding 75..80），否则相消失效。
		appendSceneFieldSlots(b, "ssr_trace entry");
		// 静态点光阴影图集（binding 82/83/84，pbr 经 static_point_shadow 声明）。
		appendStaticPointShadowSlots(b, "ssr_trace entry");
		auto entry = PipelineEntry{.name = "ssr_trace",
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"ssr_trace"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("pipeline entry: ssr_trace (color slot {}, gbuffer {}/{}/{}, depth slot {}) → 下标 {}",
				colorSlot, normalSlot, positionSlot, metalRoughSlot, depthSlot, index);
		return index;
	}

	/** addSsrApplyEntry 实现（批 15.3-B，契约见接口注释：模糊+合成，输入 = scene_hdr +
	 *  ssr_trace + metalrough + normal + position，无 env——减法留在 trace 里做完，apply
	 *  只认预乘契约；normal/position 只服务材质启发式火点钳制，未命中启发式逐位旁路）。 */
	uint32_t ShaderRegistry::addSsrApplyEntry(uint32_t colorSlot, uint32_t traceSlot,
			uint32_t metalRoughSlot, uint32_t normalSlot, uint32_t positionSlot,
			uint32_t samplerSlot) {
		if (auto idx = pipelineIndex("ssr"))
			return *idx;
		const Knodax::PipelineSpec* spec = findSpec("ssr");
		if (!spec)
			throw std::runtime_error("pipeline spec not found: ssr");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位（mesh = light.mesh 全屏大三角，不声明顶点）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		// ⚠ sampler=true 条目烘 **字节偏移**（红线同 addSsrTraceEntry 上方注释）。
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		b.extra = {
			{.binding = 4, .sampler = false, .heapSlot = colorSlot},
			{.binding = 5, .sampler = false, .heapSlot = traceSlot},
			{.binding = 6, .sampler = false, .heapSlot = metalRoughSlot},
			{.binding = 7, .sampler = true, .samplerHeapOffset = samplerHeapOffset},
			{.binding = 8, .sampler = false, .heapSlot = normalSlot},
			{.binding = 9, .sampler = false, .heapSlot = positionSlot},
		};
		auto entry = PipelineEntry{.name = "ssr",
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				"ssr"),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		entries.push_back(std::move(entry));
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("pipeline entry: ssr (color slot {}, trace slot {}, metalrough slot {}) → 下标 {}",
				colorSlot, traceSlot, metalRoughSlot, index);
		return index;
	}

}  // namespace Knodax
