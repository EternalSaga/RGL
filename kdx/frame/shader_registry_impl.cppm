module;
module shader_registry:impl;
import kdxfmt;

import shader_registry;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import vk_device;
import vk_resources;
import shader;
import scene_render_config;  // PipelineSpec（主接口同一枚，经 :impl 也要显式）
import material_types_generated;
import vkerror;
import shadow_config;  // 批 11.3-1e / N6b：light 管线条目与软影 frag 变体按形态决策表选 spec
import asset_table;

namespace Knodax {

// addModelEntry/loadShaderEffect 定义（2026-09-02 编译提速
// A 方案）：SPV 加载 + 管线创建函数体移出接口 TU；本单元是叶子边。

	void ShaderRegistry::fillSceneRegionSlots(Knodax::PipelineBindings& b) {
		b.slotSceneHeader = sceneData.headerSlot();  // binding 22（迁移批 S-5 头区 UBO 载体）
		b.slotSceneWet = sceneData.wetSlot();  // binding 32（迁移批 1 湿面 UBO 载体）
		b.slotSceneIrradiance = sceneData.irradianceSlot();  // binding 27（迁移批 2 辐照度 UBO 载体）
		b.slotSceneLights = res.forwardLightSlot();  // binding 24（P2-I I1 运行期灯 storage buffer）
		b.slotSceneShadowViewProj = sceneData.shadowViewProjSlot();  // binding 28（迁移批 S-1 阴影 VP）
		b.slotSceneShadowParams = sceneData.shadowParamsSlot();  // binding 29（迁移批 S-2 阴影参数）
		b.slotSceneSsr = sceneData.ssrSlot();  // binding 31（迁移批 S-3 SSR）
		b.slotSceneTaa = sceneData.taaSlot();  // binding 30（迁移批 S-4 TAA）
		b.slotSceneTransmissionParams = sceneData.transmissionParamsSlot();  // binding 56（P2b 透射）
		b.slotScenePointShadowPolicy = sceneData.pointShadowPolicySlot();  // binding 73（I2 1b 点光策略）
		b.slotScenePointShadowFace = sceneData.pointShadowFaceSlot();  // binding 74（I2 3a 点光 face 数据）
		b.slotSceneRtgi = sceneData.rtgiSlot();  // binding 35（RTGI 网格参数，light.frag 的 GI 项）
		// 类型化迁移 批 T1：逐对象四张表 SSBO 子范围载体（binding 23/25/26/33）
		b.slotObjectMatrices = sceneData.objectMatrixSlot();
		b.slotObjectDraws = sceneData.objectDrawSlot();
		b.slotObjectMVPs = sceneData.objectMvpSlot();
		b.slotObjectClusterRanges = sceneData.objectClusterRangeSlot();
		// 骨骼动画 B1b：蒙皮表 + 关节调色板（binding 58/59；SPV 未声明的条目由批 M 过滤）
		b.slotObjectSkins = sceneData.objectSkinSlot();
		b.slotJointPalettes = sceneData.jointPaletteSlot();
		// P2a：per-object 材质扩展表（binding 54；light / transparent / deferred_geometry 声明它）
		b.slotObjectMaterialExts = sceneData.objectMaterialExtSlot();
	}

	// RTGI 表面探针消费端（阶段 3）：binding 48..51 四枚 storage buffer（记录/哈希格/参数/
	// 回退计数）。🔴 **两个条目同一组追加**（任务红线）：`rtgi.slang` 无条件声明这四条，
	// light 条目与 model/transparent 条目吃**同一组堆槽**（同 36..45 的先例）——只在一处加
	// = 另一处「SPV 声明了未绑」当场 VVL。不看任何门（门关 = fallback 零 buffer + shader
	// 按 surfaceParams.x=0 一次读都不发；批 M 过滤掉不声明的变体，理由同 binding 12/13）。
	// 槽号必须在条目生成之前存在（mapping 烘焙后不能换槽）——发号与装表的两段式
	// → Resources::ensureRtgiSurfaceSlots 注释。
	void ShaderRegistry::appendRtgiSurfaceSlots(Knodax::PipelineBindings& b, const char* who) {
		auto surfaceSlots = res.ensureRtgiSurfaceSlots();
		if (!surfaceSlots)
			throw std::runtime_error(std::string(who) + ": rtgi surface slots: "
				+ surfaceSlots.error().describe());
		for (size_t i = 0; i < surfaceSlots->size(); ++i)
			b.extra.push_back({.binding = 48u + static_cast<uint32_t>(i), .sampler = false,
				.heapSlot = (*surfaceSlots)[i]});
	}

	// C3d：统一场景辐亮度场镜面层六枚槽（75 atlas0/76 sampler/77 header/78 probes/79 fallback/80 atlas1）。
	void ShaderRegistry::appendSceneFieldSlots(Knodax::PipelineBindings& b, const char* who) {
		auto slots = res.ensureSceneRadianceFieldSlots();
		if (!slots)
			throw std::runtime_error(std::string(who) + ": scene radiance field slots: "
				+ slots.error().describe());
		b.extra.push_back({.binding = 75, .sampler = false, .heapSlot = slots->atlas});
		b.extra.push_back({.binding = 76, .sampler = true,
			.samplerHeapOffset = slots->sampler * res.getSamplerHeap().getDescriptorSize()});
		b.extra.push_back({.binding = 77, .sampler = false, .heapSlot = slots->header});
		b.extra.push_back({.binding = 78, .sampler = false, .heapSlot = slots->probes});
		b.extra.push_back({.binding = 79, .sampler = false, .heapSlot = slots->fallback});
		b.extra.push_back({.binding = 80, .sampler = false, .heapSlot = slots->atlas1});
	}

	// 静态点光八面体阴影图集（binding 82 atlas / 83 sampler / 84 meta；pbr 经 static_point_shadow 声明）。
	void ShaderRegistry::appendStaticPointShadowSlots(Knodax::PipelineBindings& b, const char* who) {
		auto ensured = res.ensureStaticPointShadowFallback();
		if (!ensured)
			throw std::runtime_error(std::string(who) + ": static point shadow slots: "
				+ ensured.error().describe());
		b.extra.push_back({.binding = 82, .sampler = false,
			.heapSlot = res.staticPointShadowAtlasSlot()});
		b.extra.push_back({.binding = 83, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(res.staticPointShadowSamplerSlot())
				* res.getSamplerHeap().getDescriptorSize()});
		b.extra.push_back({.binding = 84, .sampler = false,
			.heapSlot = res.staticPointShadowMetaSlot()});
	}

	void ShaderRegistry::appendRtgiEmissiveSlots(Knodax::PipelineBindings& b, const char* who) {
		auto slots = res.ensureRtgiEmissiveGridSlots();
		if (!slots)
			throw std::runtime_error(std::string(who) + ": rtgi emissive grid slots: "
				+ slots.error().describe());
		for (size_t i = 0; i < slots->size(); ++i)
			b.extra.push_back({.binding = 64u + static_cast<uint32_t>(i), .sampler = false,
				.heapSlot = (*slots)[i]});
	}

	uint32_t ShaderRegistry::addModelEntry(const std::string& specName, uint32_t vertexSlot,
			uint32_t textureSlot, uint32_t normalSlot, uint32_t ormSlot, uint32_t emissiveSlot,
			uint32_t samplerSlot, uint32_t shadowMapSlot, uint32_t shadowSamplerSlot,
			uint32_t evssmMapSlot, uint32_t rtgiDiffuseSlot, uint32_t aoSlot,
			uint32_t transmissionColorSlot, uint32_t pointShadowSlot) {
		const auto key = std::make_tuple(specName, vertexSlot, textureSlot, normalSlot, ormSlot,
			emissiveSlot, samplerSlot);
		// 按 (规格, 顶点 slot, base 纹理 slot, normal slot, orm slot, emissive slot, sampler slot)
		// 七元组组合去重：同组合返回既有条目（不重复建 shader object）。sampler 进键 = 同纹理
		// 集不同 wrap 时 binding 2 的偏移不同，不能复用（P1）。
		if (auto it = modelEntryBySlot.find(key); it != modelEntryBySlot.end())
			return it->second;

		const Knodax::PipelineSpec* spec = findSpec(specName.c_str());
		if (!spec)
			throw std::runtime_error(fmt::format("pipeline spec not found: {}", specName));
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		// Phase 5 批次 2：模型管线恒要 scene data（幂等创建 buffer + 各子范围槽）。批 N+1 起
		// 这里**不再领 binding 3 的槽号**——全区字节读已退役，各区走 fillSceneRegionSlots 的
		// 子范围载体；批 M 按 SPV 声明过滤：不声明某 binding 的 frag/mesh 该条不烘。
		sceneData.ensure();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = vertexSlot;
		b.slotIndex = vertexSlot;
		b.slotTexture = textureSlot;
		b.samplerHeapOffset = samplerHeapOffset;
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.textured = true;
		b.hasSceneData = true;
		// Phase 5.5：env cubemap 已上传 → 全模型条目传 binding 4/5（env 槽全局单例
		// 恒等，不进组合去重 key；不 import env.slang 的 frag 不声明 = 批 M 过滤不烘）
		if (const auto* envAsset = env.get()) {
			b.hasEnv = true;
			b.slotEnv = envAsset->heapSlot;
			b.envSamplerHeapOffset =
				env.ensureSkySampler(envAsset->mipLevels) * res.getSamplerHeap().getDescriptorSize();
		}
		// Phase 8 ③a：normal（binding 6）+ ORM（binding 7）贴图槽；Phase 8 ③：emissive
		//（binding 8）贴图槽（resource heap SAMPLED_IMAGE，extra 追加，仿 addLightEntry 的
		// extra 用法；不 import model.slang 或 Slang 剔除未用全局的 frag 不声明 = 批 M 过滤
		// 不烘——deferred_geometry 不声明 binding 8 亦不烘，声明了才要求有 mapping）
		b.extra.push_back({.binding = 6, .sampler = false, .heapSlot = normalSlot});
		b.extra.push_back({.binding = 7, .sampler = false, .heapSlot = ormSlot});
		b.extra.push_back({.binding = 8, .sampler = false, .heapSlot = emissiveSlot});
		// Phase 11 批 11.2：阴影图（binding 12）+ 专用 NEAREST sampler（binding 13）。**无条件传入**
		// ——不能看 shadow.lua 的 mode：光照管线条目一旦少了这个描述槽，开关时
		// 图不存在就会在采样侧报 VVL。unlit / phong 等不 import shadow.slang 的风格不声明
		// 它们 → 批 M 过滤不烘（同 binding 4/5 对不 import env 的风格；「声明了未传」才是
		// VVL 错误，import 了 = 声明了 = 这里必须传）。
		b.extra.push_back({.binding = 12, .sampler = false, .heapSlot = shadowMapSlot});
		b.extra.push_back({.binding = 13, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(shadowSamplerSlot)
				* res.getSamplerHeap().getDescriptorSize()});
		// 批 11.6d-2：EVSSM 矩图集 15 + 矩 sampler 16（**无条件传入**，同 binding 12 纪律；
		// 门关 = -DEVSSM_SOFT 变体不存在、binding 不声明 = 批 M 过滤不烘，binding 4/5 先例）。
		// binding 16 复用本条目共享 LINEAR sampler（矩图集过滤 = mip 高斯核要 linear；
		// uv 恒 clamp 块内 → wrap 模式无关）。
		b.extra.push_back({.binding = 15, .sampler = false, .heapSlot = evssmMapSlot});
		b.extra.push_back({.binding = 16, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(samplerSlot)
				* res.getSamplerHeap().getDescriptorSize()});
		// RTGI 静态烘焙：9 枚 SH9 系数 3D 纹理（binding 36..44）+ 采样器（45，复用本条目
		// 已有的共享 LINEAR sampler）。**无条件追加**，与 addLightEntry 同一条纪律：
		// 不看配置门（RT 设备能力是硬前置；烘焙失败 = 1×1×1 零占位图 + shader 早退，
		// 一次采样不发），也不看
		// 本条目 SPV 是否声明——批 M 按 SPV 声明过滤（理由同上方 binding 12/13/15/16：
		// 「声明了未传」才是 VVL 错误；不声明 = 不烘）。本函数同时服务不透明与透明条目
		//（`transparent.frag` 2026-11-02 起 import rtgi），两条路共用同一组映射。
		// ⚠ 启动成本：每次新建条目多登记 10 条 extra mapping（9 图 + 1 sampler）；不 import
		// rtgi / 常量折叠掉 GI 的变体（透明 unlit）在烘焙期被批 M 滤掉，不进描述符集。
		auto gridSlots = res.ensureRtgiGridSlots();
		if (!gridSlots)
			throw std::runtime_error("model entry: rtgi grid slots: "
				+ gridSlots.error().describe());
		for (uint32_t i = 0; i < gridSlots->size(); ++i)
			b.extra.push_back({.binding = 36u + i, .sampler = false,
				.heapSlot = (*gridSlots)[i]});
		b.extra.push_back({.binding = 45, .sampler = true, .samplerHeapOffset = samplerHeapOffset});
		// 自发光烘焙探针场（binding 64..72；与 light 条目成对追加）。
		appendRtgiEmissiveSlots(b, "model entry");
		// AO 可见度（binding 46）：`transparent.frag` 采它乘在 GI 项上（AO 只剩 RTAO）。
		// **无条件追加**，与 36..45 / 48..52 同一条纪律：
		// 不看门（被强制的是 mapping 存在，实测删掉 = 启动期 VUID-11292），SPV 未声明
		// 的变体（deferred_geometry 四族、透明 unlit）由批 M 过滤自动裁掉。
		// 🔴 槽号必须在**本条目生成之前**存在（mapping 烘后不能换槽）——来源 = 装配层在 C1 之前
		// 领的那一枚 `ensureAoSlot`（与 light 条目 binding 46 同一枚号，ensureAoSlot 幂等）。
		b.extra.push_back({.binding = 46, .sampler = false, .heapSlot = aoSlot});
		// RTGI 表面探针消费端（阶段 3）：binding 48..51 同一组追加（transparent 条目 = 本函数路，
		// 与 addLightEntry 成对——只在一处加 = 另一处 SPV 声明了未绑，细则 → 声明处注释）。
		appendRtgiSurfaceSlots(b, "model entry");
		// C3d：统一场景辐亮度场镜面层（binding 75..80；pbr 经 specular_field 声明）。
		appendSceneFieldSlots(b, "model entry");
		// 实时 RTGI 的 `rtgi_diffuse_full`（binding 52，**SAMPLED_IMAGE** 槽）：与 36..45 / 48..51
		// 同一条「恒绑定」纪律（`rtgi.slang` 无条件声明，VVL 看 SPV 声明不看门位），故**不看**
		// `rtgi.realtime`；门关 = 槽指向 1×1 fallback，shader 门位 0 一次都不读。采样器复用
		// binding 45 那条（本函数上面已烘）。槽号来源 = 装配层的 ensureRtgiDiffuseFullSlot（早于本条目）。
		b.extra.push_back({.binding = 52, .sampler = false, .heapSlot = rtgiDiffuseSlot});
		// P2b：透射背景副本（binding 55，transparent.frag 的 transmission 分支按屏幕 uv 采它）。
		// P2b 旧点光硬阴影 RGBA8 槽（历史 binding 14）保留追加以兼容既有 descriptor 条目；
		// P2-I I1 后透明段改读 binding 63 可见度 SSBO（新 SPV 不声明 14 ⟹ 批 M 过滤不烘）。
		b.extra.push_back({.binding = 55, .sampler = false, .heapSlot = transmissionColorSlot});
		b.extra.push_back({.binding = 14, .sampler = false, .heapSlot = pointShadowSlot});
		// P2-I I1：点光可见度按灯数伸缩 storage buffer（light/transparent 的 shadeLights 读）。
		b.extra.push_back({.binding = 63, .sampler = false, .heapSlot = res.pointVisibilitySlot()});
		// 光栅直接光 Tiled 剔除列表（binding 81，lights.slang 声明；pbr::shadeLights 读）。
		// 恒绑定、门关指 16B 全零占位（diTileListActive() 精确返回 false）；SPV 未声明 81 的
		// 变体（不调用 shadeLights）由批 M 过滤自动裁掉。
		b.extra.push_back({.binding = 81, .sampler = false, .heapSlot = res.diTileLightSlot()});
		// 静态点光八面体阴影图集（binding 82/83/84，pbr 经 static_point_shadow 声明）。
		appendStaticPointShadowSlots(b, "model entry");
		// 条目名先落局部（批 M：RenderPipeline 的 warn/throw 消息要带条目名定位）。
		// sampler 槽进名（P1）：同名不同 sampler 的两个条目在 indexByName 里不能互相覆盖。
		const std::string entryName = fmt::format("{}.v{}.t{}.n{}.o{}.e{}.s{}", specName,
			vertexSlot, textureSlot, normalSlot, ormSlot, emissiveSlot, samplerSlot);
		// SPV 只读一次：建 pipeline 与取 fragment 输出签名（DGC execution set 准入判据）
		// 同源，杜绝"验的是另一份码流"。
		const Knodax::ShaderEffect effect = loadShaderEffect(*spec);
		auto entry = PipelineEntry{
			.name = entryName,
			.pipeline = Knodax::RenderPipeline(device.getDevice(), effect, b, entryName),
			.spec = *spec, .bindings = b, .modelEntry = true,
			.fragOutputSig = spvFragmentOutputSignature(effect.fragStageSpv)};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		modelEntryBySlot[key] = index;
		entries.push_back(std::move(entry));
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("pipeline entry: {} (vertex slot {} / base slot {} / normal slot {} / "
				"orm slot {} / emissive slot {}) → 下标 {}",
				specName, vertexSlot, textureSlot, normalSlot, ormSlot, emissiveSlot, index);
		return index;
	}

	// 克隆条目定义（Phase 10 批 10.5 picking / 10.7 highlight，契约见接口注释）：model 族
	// 条目逐个 (mesh = 原 mesh SPV + frag = 传入的克隆 frag)，bindings 原样——克隆 frag
	// 不声明的 descriptor 由批 M 的 SPV 声明过滤（mesh+frag 并集）在烘焙期滤掉，不再白烘。
	void ShaderRegistry::addCloneEntries(ClonePurpose purpose, const std::string& fragSpvPath) {
		// 用途后缀 = 克隆条目名与 spec 名的区分标记（picking / highlight）
		const char* const suffix = purpose == ClonePurpose::picking ? "picking" : "highlight";
		auto fragResult = Knodax::loadShaderSpv(fragSpvPath);
		if (!fragResult)
			throw std::runtime_error(fmt::format("clone frag SPV load failed {}: {}",
				fragSpvPath, fragResult.error().describe()));
		// 同 mesh SPV 只读一次（model 条目共享 model.mesh.spv：几十条目 → 1 次读盘）
		std::map<std::string, std::vector<uint32_t>> meshCache;
		// remap 第一维按用途索引（resize 覆盖「本用途首次装配」与「更高用途先装配」两种序）
		const size_t purposeIdx = static_cast<size_t>(purpose);
		if (cloneRemap.size() <= purposeIdx)
			cloneRemap.resize(purposeIdx + 1);
		std::vector<uint32_t>& remap = cloneRemap[purposeIdx];
		remap.assign(entries.size(), kNoClone);
		uint32_t clones = 0;
		for (uint32_t i = 0; i < entries.size(); ++i) {
			if (!entries[i].modelEntry)
				continue;  // 天空盒/光 = mesh 输出接口非 ModelVertexOutput，克隆 frag 不兼容
			auto it = meshCache.find(entries[i].spec.meshSpv);
			if (it == meshCache.end()) {
				auto meshResult = Knodax::loadShaderSpv(entries[i].spec.meshSpv);
				if (!meshResult)
					throw std::runtime_error(fmt::format("clone mesh SPV load failed: {}",
						entries[i].spec.meshSpv));
				it = meshCache.emplace(entries[i].spec.meshSpv, std::move(*meshResult)).first;
			}
			Knodax::ShaderEffect effect{.meshStageSpv = it->second, .fragStageSpv = *fragResult};
			const std::string cloneName = entries[i].name + "." + suffix;
			auto clone = PipelineEntry{
				.name = cloneName,
				.pipeline = Knodax::RenderPipeline(device.getDevice(), effect, entries[i].bindings,
					cloneName),
				// spec = 克隆真实来源对（热重载基线读回 = 同一对 SPV）；name 不参与查找
				.spec = Knodax::PipelineSpec{.name = entries[i].spec.name + "_" + suffix,
					.meshSpv = entries[i].spec.meshSpv, .fragSpv = fragSpvPath},
				.bindings = entries[i].bindings};
			remap[i] = static_cast<uint32_t>(entries.size());
			entries.push_back(std::move(clone));
			++clones;
		}
		if (auto* logger = KDXLogger::getInstance())
			logger->info("clone[{}]: {} 条管线克隆（model 族条目 × {}）", suffix, clones,
				fragSpvPath);
	}

	// D 批（债-35 ②）：model 族条目的蒙皮速度 prepass 克隆。与 addCloneEntries 同机制，三处差别：
	// ① mesh SPV 换成 velocity_skinned.mesh（多输出 prevClip）；② frag 固定 velocity_skinned.frag；
	// ③ 每条克隆的 bindings 追加 binding 60/61 两枚历史 buffer 描述符（原 model bindings 原样，
	//    缺的由批 M 的 SPV 声明过滤裁掉）。门关 = 本函数根本不调 ⟹ 零条目零命令。
	void ShaderRegistry::addVelocitySkinnedEntries(uint32_t paletteSlot, uint32_t matrixSlot) {
		constexpr auto purpose = ClonePurpose::velocitySkinned;
		const size_t purposeIdx = static_cast<size_t>(purpose);
		if (cloneRemap.size() <= purposeIdx)
			cloneRemap.resize(purposeIdx + 1);
		std::vector<uint32_t>& remap = cloneRemap[purposeIdx];
		remap.assign(entries.size(), kNoClone);
		auto meshResult = Knodax::loadShaderSpv("generated_shaders/velocity_skinned.mesh.spv");
		if (!meshResult)
			throw std::runtime_error(fmt::format("velocity_skinned mesh SPV load failed: {}",
				meshResult.error().describe()));
		auto fragResult = Knodax::loadShaderSpv("generated_shaders/velocity_skinned.frag.spv");
		if (!fragResult)
			throw std::runtime_error(fmt::format("velocity_skinned frag SPV load failed: {}",
				fragResult.error().describe()));
		uint32_t clones = 0;
		for (uint32_t i = 0; i < entries.size(); ++i) {
			if (!entries[i].modelEntry)
				continue;  // 非 model 族（天空/光）= mesh 输出接口不兼容，重放路跳过
			Knodax::PipelineBindings b = entries[i].bindings;
			b.extra.push_back({.binding = 60, .sampler = false, .heapSlot = paletteSlot});
			b.extra.push_back({.binding = 61, .sampler = false, .heapSlot = matrixSlot});
			const std::string name = fmt::format("{}.velocity_skinned", entries[i].name);
			auto clone = PipelineEntry{
				.name = name,
				.pipeline = Knodax::RenderPipeline(device.getDevice(),
					Knodax::ShaderEffect{.meshStageSpv = *meshResult, .fragStageSpv = *fragResult},
					b, name),
				.spec = Knodax::PipelineSpec{.name = "velocity_skinned",
					.meshSpv = "generated_shaders/velocity_skinned.mesh.spv",
					.fragSpv = "generated_shaders/velocity_skinned.frag.spv"},
				.bindings = b};
			remap[i] = static_cast<uint32_t>(entries.size());
			entries.push_back(std::move(clone));
			++clones;
		}
		if (auto* logger = KDXLogger::getInstance())
			logger->info("clone[velocity_skinned]: {} 条管线克隆（hist slots {}/{}）",
				clones, paletteSlot, matrixSlot);
	}

	// 簇化轴 ★1-a1ii-α：簇路径叠加条目（契约见接口注释）。与 addModelEntry 的三处差别：
	// mesh SPV 换 meshlet.mesh（按 variant 选 base/DEBUG_OFFSET/TINT 变体）、去重键去顶点
	// slot 加变体位、追加 4 个固定 binding（17-20）。材质绑定段与 addModelEntry 逐条同值
	// ——**别合并成一份共享代码**：两处一旦漂移（比如模型条目加 binding 而叠加条目忘跟），
	// 图像静默错配材质；此处显式重复 + 注释互指，改一处必看见另一处。
	uint32_t ShaderRegistry::addMeshletEntry(const std::string& specName, uint32_t textureSlot,
			uint32_t normalSlot, uint32_t ormSlot, uint32_t emissiveSlot, uint32_t samplerSlot,
			uint32_t shadowMapSlot, uint32_t shadowSamplerSlot, uint32_t evssmMapSlot,
			std::array<uint32_t, 5> clusterSlots, MeshletMeshVariant variant,
			uint32_t transmissionColorSlot, uint32_t pointShadowSlot) {
		const auto key = std::make_tuple(specName, textureSlot, normalSlot, ormSlot, emissiveSlot,
			samplerSlot, variant);
		if (auto it = meshletEntryByKey.find(key); it != meshletEntryByKey.end())
			return it->second;

		const Knodax::PipelineSpec* base = findSpec(specName.c_str());
		if (!base)
			throw std::runtime_error(fmt::format("pipeline spec not found: {}", specName));
		// mesh 阶段换 SPV（frag 原样 = 同规格模型条目同一个）；spec 缓存按 (规格, variant) 去重。
		// 变体名/后缀表 = 条目名与 spec 名的唯一拼写点（★0.5-b2 起三档，别在别处再拼一遍）。
		static constexpr std::array<std::string_view, 3> kVariantSpv{
			"generated_shaders/meshlet.mesh.spv",
			"generated_shaders/meshlet.mesh_MESHLET_DEBUG_OFFSET.spv",
			"generated_shaders/meshlet.mesh_MESHLET_TINT.spv"};
		static constexpr std::array<std::string_view, 3> kVariantSuffix{"", ".dbg", ".tint"};
		static constexpr std::array<std::string_view, 3> kVariantSpecSuffix{"_meshlet",
			"_meshlet_dbg", "_meshlet_tint"};
		const size_t vi = static_cast<size_t>(variant);
		static std::map<std::pair<std::string, MeshletMeshVariant>, Knodax::PipelineSpec> meshletSpecs;
		const auto specIt = meshletSpecs.find({specName, variant});
		const Knodax::PipelineSpec* spec = nullptr;
		if (specIt != meshletSpecs.end())
			spec = &specIt->second;
		else {
			Knodax::PipelineSpec mvSpec = *base;
			mvSpec.meshSpv = std::string(kVariantSpv[vi]);
			mvSpec.name = base->name + std::string(kVariantSpecSuffix[vi]);
			spec = &meshletSpecs.emplace(std::make_pair(specName, variant), std::move(mvSpec))
			          .first->second;
		}
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		sceneData.ensure();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		// binding 0/1 顶点段：meshlet mesh 不声明 modelVertexBuffer（读簇顶点池 @17）⟹
		// 批 M 过滤把这两条滤掉（不声明 = 不烘，light 条目同）；slotVertex 传
		// 纹理槽号只为占个合法值，不被任何 stage 消费。
		b.slotVertex = textureSlot;
		b.slotIndex = textureSlot;
		b.slotTexture = textureSlot;
		b.samplerHeapOffset = samplerHeapOffset;
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.textured = true;
		b.hasSceneData = true;
		if (const auto* envAsset = env.get()) {
			b.hasEnv = true;
			b.slotEnv = envAsset->heapSlot;
			b.envSamplerHeapOffset =
				env.ensureSkySampler(envAsset->mipLevels) * res.getSamplerHeap().getDescriptorSize();
		}
		// 材质绑定段 = addModelEntry 同名注释所述（6/7/8 贴图、12/13 阴影、15/16 EVSSM；
		// 无条件传入 + 批 M 按声明过滤烘焙纪律同源）。
		b.extra.push_back({.binding = 6, .sampler = false, .heapSlot = normalSlot});
		b.extra.push_back({.binding = 7, .sampler = false, .heapSlot = ormSlot});
		b.extra.push_back({.binding = 8, .sampler = false, .heapSlot = emissiveSlot});
		b.extra.push_back({.binding = 12, .sampler = false, .heapSlot = shadowMapSlot});
		b.extra.push_back({.binding = 13, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(shadowSamplerSlot)
				* res.getSamplerHeap().getDescriptorSize()});
		b.extra.push_back({.binding = 15, .sampler = false, .heapSlot = evssmMapSlot});
		b.extra.push_back({.binding = 16, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(samplerSlot)
				* res.getSamplerHeap().getDescriptorSize()});
		// 簇 buffer 固定 binding（§10.2）：17=顶点池 18=簇表 19=Tris 20=Remap
		// 21=逐簇可见标志（★1-a2-i，🔴 无条件传入：mesh SPV 无条件声明 binding 21，缺 mapping
		// 就是 VVL 错误；批 M 过滤按声明烘，声明了 ⟹ 照烘，门关时那张表内容 = 全 1，
		// 见 addMeshletEntry 接口注释）。
		// 描述符内容 = 装配层 wireMeshletBindings 写入这些槽（storage buffer 描述符，
		// ensureIzbSlots fallback 同法）；本条目只烘槽号。
		static constexpr std::array<uint32_t, 5> kClusterBindings{17u, 18u, 19u, 20u, 21u};
		for (size_t i = 0; i < kClusterBindings.size(); ++i)
			b.extra.push_back({.binding = kClusterBindings[i], .sampler = false,
				.heapSlot = clusterSlots[i]});
		// P2b：与 addModelEntry 同一组恒定映射（透明族 frag 的 transmission 分支声明 55/63）。
		// 历史点光 RGBA8 槽（binding 14）保留追加作条目兼容；P2-I I1 新 SPV 不声明它。
		b.extra.push_back({.binding = 55, .sampler = false, .heapSlot = transmissionColorSlot});
		b.extra.push_back({.binding = 14, .sampler = false, .heapSlot = pointShadowSlot});
		b.extra.push_back({.binding = 63, .sampler = false, .heapSlot = res.pointVisibilitySlot()});
		// 与 addModelEntry 成对：Tiled 剔除列表 binding 81（透明/模型 frag 的 shadeLights 读）。
		b.extra.push_back({.binding = 81, .sampler = false, .heapSlot = res.diTileLightSlot()});
		// 与 addModelEntry 成对：静态点光阴影图集 binding 82/83/84。
		appendStaticPointShadowSlots(b, "meshlet entry");
		const std::string entryName = fmt::format("meshlet.{}.t{}.n{}.o{}.e{}.s{}{}", specName,
			textureSlot, normalSlot, ormSlot, emissiveSlot, samplerSlot, kVariantSuffix[vi]);
		auto entry = PipelineEntry{
			.name = entryName,
			.pipeline = Knodax::RenderPipeline(device.getDevice(), loadShaderEffect(*spec), b,
				entryName),
			.spec = *spec, .bindings = b};
		const uint32_t index = static_cast<uint32_t>(entries.size());
		indexByName[entry.name] = index;
		meshletEntryByKey[key] = index;
		entries.push_back(std::move(entry));
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("pipeline entry: meshlet.{} (base slot {} / cluster slots {}/{}/{}/{} / "
				"variant {}（0=base 1=debug 2=tint）) → 下标 {}",
				specName, textureSlot, clusterSlots[0], clusterSlots[1], clusterSlots[2],
				clusterSlots[3], vi, index);
		return index;
	}

	void ShaderRegistry::bindMeshletToAsset(uint32_t assetId, uint32_t entryIdx) {
		assets.bindMeshletPipeline(assetId, entryIdx);
	}

	void ShaderRegistry::appendLightEnvBindings(Knodax::PipelineBindings& b) const {
		// 批次 2 refine：env cubemap（9）+ sky sampler（10）——本 pass 低段 binding 被
		// G-buffer 连号占用，env 排尾（light.frag envMapL/envSamplerL）。env 已上传 = 正常绑定；
		// 未上传 = 占位槽 0（shader 端 mipRange=0 不采样，黑天/常 ambient 回落，见 light.frag）。
		if (const auto* envAsset = env.get()) {
			b.extra.push_back({.binding = 9, .sampler = false, .heapSlot = envAsset->heapSlot});
			b.extra.push_back({.binding = 10, .sampler = true,
				.samplerHeapOffset = env.ensureSkySampler(envAsset->mipLevels) *
					res.getSamplerHeap().getDescriptorSize()});
		} else {
			b.extra.push_back({.binding = 9, .sampler = false, .heapSlot = 0});
			b.extra.push_back({.binding = 10, .sampler = true, .samplerHeapOffset = 0});
		}
	}

	uint32_t ShaderRegistry::addLightEntry(uint32_t albedoSlot, uint32_t normalSlot,
			uint32_t positionSlot, uint32_t metalRoughSlot, uint32_t emissiveSlot,
			uint32_t samplerSlot, uint32_t shadowMapSlot, uint32_t shadowSamplerSlot,
			uint32_t evssmMapSlot, uint32_t aoSlot, uint32_t directGtSlot,
			uint32_t rtgiDiffuseSlot, uint32_t rtgiDiOutSlot,
			uint32_t contactShadowSlot, uint32_t pointShadowSlot, uint32_t hiZSlot,
			std::string_view stateName, std::string_view specName,
		std::optional<ShadowMode> shadowMode) {
		if (auto idx = pipelineIndex(stateName))
			return *idx;
		// 批 11.3-1e 红线终态：门 = 选 spec 变体（IZB 消费版 frag SPV），不是运行时 flag 分支
		// ——slang 对源码差异的 fp 重排会让「门关 flag=0」也逐位漂移（2026-10-02 实测教训）。
		// 批 N6b：判据来自形态决策表的 `consumeIzbMask`（= configs/shadow.lua 的 `izb`）。
		// S4.5：装配层按资源表逐条建变体时显式给 specName；空串 = 旧逻辑逐字不变。
		const bool izbGate = activeShadowFormPlan().consumeIzbMask;
		const std::string specStr = specName.empty()
			? std::string{izbGate ? "light_izb" : "light"} : std::string{specName};
		const bool izbSpec = specStr == "light_izb";
		// 显式软影档走 findSpecBase + shadowVariantSpecFor（不读全局当前档），让 24 条
		// light 变体能同一装配并存；空档保持旧 findSpec 路径逐位不变。
		const Knodax::PipelineSpec* spec = shadowMode
			? shadowVariantSpecFor(findSpecBase(specStr.c_str()), *shadowMode)
			: findSpec(specStr.c_str());
		if (!spec)
			throw std::runtime_error("pipeline spec not found: light");
		const uint32_t descriptorSize = res.getDescriptorHeap().getDescriptorSize();
		Knodax::PipelineBindings b{};
		b.descriptorSize = descriptorSize;
		b.slotVertex = 0;   // binding 0/1 占位槽号（light mesh 不声明 = 批 M 过滤不烘）
		b.slotIndex = 1;
		sceneData.ensure();  // 幂等创建 scene data buffer + 各子范围槽（批 N+1 起无返回槽号）
		fillSceneRegionSlots(b);  // scene data 子范围载体（binding 表以该函数为准，别在此抄）
		//（恒带上，SPV 未声明的那条由批 M 过滤自动裁掉——C++ 侧不登记谁用）
		b.hasSceneData = true;
		const uint32_t samplerHeapOffset =
			samplerSlot * res.getSamplerHeap().getDescriptorSize();
		// extra：4 G-buffer RT 采样槽（resource heap，4-7 = kGBufferAttachments 前 4 序）
		// + 共享 sampler（sampler heap，8）+ emissive 第 5 RT（Phase 8 批次 B，排尾 11——
		// 4-10 已被旧布局占用）
		b.extra = {
			{.binding = 4, .sampler = false, .heapSlot = albedoSlot},
			{.binding = 5, .sampler = false, .heapSlot = normalSlot},
			{.binding = 6, .sampler = false, .heapSlot = positionSlot},
			{.binding = 7, .sampler = false, .heapSlot = metalRoughSlot},
			{.binding = 8, .sampler = true, .samplerHeapOffset = samplerHeapOffset},
		};
		appendLightEnvBindings(b);  // binding 9/10（含未上传回落）
		b.extra.push_back({.binding = 11, .sampler = false, .heapSlot = emissiveSlot});
		// Phase 11 批 11.2：阴影图 12 + 专用 sampler 13（binding 号与 shadow.slang 的声明
		// 成对；原「与 forward 模型条目同号 = 两条光照路共用一份采样代码」的理由已随刀②.2 失效）。
		b.extra.push_back({.binding = 12, .sampler = false, .heapSlot = shadowMapSlot});
		b.extra.push_back({.binding = 13, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(shadowSamplerSlot)
				* res.getSamplerHeap().getDescriptorSize()});
		// 批 11.6d-2：EVSSM 矩图集 15 + 矩 sampler 16（无条件传入 + 复用共享 LINEAR，
		// 细则见 addModelEntry 同名注释；不声明 = 批 M 过滤不烘）。
		b.extra.push_back({.binding = 15, .sampler = false, .heapSlot = evssmMapSlot});
		b.extra.push_back({.binding = 16, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(samplerSlot)
				* res.getSamplerHeap().getDescriptorSize()});
		// 债-178 接触阴影（binding 17 = R8 可见度 / 18 = 共享 LINEAR sampler，与 8/16/45 同一枚
		// sampler 的堆槽，不新发号）。**恒绑定、不看门**（同 46/47/52 那条纪律：被强制的是
		// mapping 存在，实测删掉 = 启动期 VUID-11292）。门关时调用点传的是 **1×1 白纹理**
		//（`AssetTable::getTexture(0).heapSlot`）⟹ shader 读到恒 1.0 ⟹ `shadowFactor × 1.0`
		// 是 IEEE 精确旁路 ⟹ 出厂截图锚逐位不变。细则 → addLightEntry 接口注释里
		// `contactShadowSlot` 那一段。
		b.extra.push_back({.binding = 17, .sampler = false, .heapSlot = contactShadowSlot});
		b.extra.push_back({.binding = 18, .sampler = true,
			.samplerHeapOffset = static_cast<vk::DeviceSize>(samplerSlot)
				* res.getSamplerHeap().getDescriptorSize()});
		// 历史点光硬阴影 RGBA8 槽（binding 19）：P2-I I1 后 shader 改读 binding 63 可见度 SSBO，
		// 本条映射只保留旧条目兼容，新 SPV 未声明 19 时由批 M 过滤不烘。
		b.extra.push_back({.binding = 19, .sampler = false, .heapSlot = pointShadowSlot});
		// P2-I I1：点光可见度按灯数伸缩 storage buffer（shadeLights 点光分支读；binding 63）。
		b.extra.push_back({.binding = 63, .sampler = false, .heapSlot = res.pointVisibilitySlot()});
		// 光栅直接光 Tiled 剔除列表（binding 81，lights.slang 声明；pbr::shadeLights 读）。
		// 与 addModelEntry / addMeshletEntry 成对：light.frag 全六变体都声明它。
		b.extra.push_back({.binding = 81, .sampler = false, .heapSlot = res.diTileLightSlot()});
		// 静态点光八面体阴影图集（binding 82/83/84；light/transparent/model/meshlet 成对）。
		appendStaticPointShadowSlots(b, "light entry");
		// 光栅直接光阶段 3 批 3B：共享 Hi-Z 金字塔全 mip sampled 槽（binding 85 `hiZTex`）。
		// `di.raster` 下绑真 hi_z（Top-2 点光近场接触阴影读 mip0 深度）；`di.restir` / 无 Hi-Z
		// 时由调用方传 1×1 fallback，且 `!diTileListActive()` 早退一次都不读。恒绑定、不看门。
		b.extra.push_back({.binding = 85, .sampler = false, .heapSlot = hiZSlot});
		// RTGI 静态烘焙：9 枚 SH9 系数 3D 纹理（binding 36..44）+ 采样器（45，复用共享
		// LINEAR）。槽号由 Resources 发号（幂等）：烘焙已跑 = 真图；门关 = 1×1×1 零占位。
		// 🔴 槽号必须在**本条目生成之前**存在（mapping 烘焙后不能换槽）；发号与烘焙侧覆写
		// 走同一批号，见 ensureRtgiGridSlots 的两段式注释。
		auto gridSlots = res.ensureRtgiGridSlots();
		if (!gridSlots)
			throw std::runtime_error("light entry: rtgi grid slots: "
				+ gridSlots.error().describe());
		for (uint32_t i = 0; i < gridSlots->size(); ++i)
			b.extra.push_back({.binding = 36u + i, .sampler = false,
				.heapSlot = (*gridSlots)[i]});
		b.extra.push_back({.binding = 45, .sampler = true, .samplerHeapOffset = samplerHeapOffset});
		// 自发光烘焙探针场（binding 64..72；与 model 条目成对追加）。
		appendRtgiEmissiveSlots(b, "light entry");
		// AO 可见度（binding 46）：light.frag 采它乘在 GI 间接漫反射上（AO 只剩 RTAO）。
		// 恒绑（图形态启动期定死，与 addModelEntry
		// 的 transparent 条目同一枚槽号）；不采的那条路径像素逐位不变。
		b.extra.push_back({.binding = 46, .sampler = false, .heapSlot = aoSlot});
		// 🔴 debug-only（binding 47，direct-GT 屏幕纹理）：light.frag SPV **恒声明**
		// （VVL 静态活性 = 恒绑定，同 46 的纪律），门 `rtgi.direct_gt` 关时 shader 分支不读，
		// 内容全 0 不坏像素。槽号 = Resources::ensureDirectGtSlot 发号（调用点保证先于本条目
		// ——mapping 烘焙后不能换槽）。
		b.extra.push_back({.binding = 47, .sampler = false, .heapSlot = directGtSlot});
		// RTGI 表面探针消费端（阶段 3）：binding 48..51，与 addModelEntry **成对追加**
		// （同一组堆槽；只在一处加 = 另一处 SPV 声明了未绑，细则 → 声明处注释）。
		appendRtgiSurfaceSlots(b, "light entry");
		// C3d：统一场景辐亮度场镜面层（binding 75..80；与 addModelEntry 成对）。
		appendSceneFieldSlots(b, "light entry");
		// 实时 RTGI 的 `rtgi_diffuse_full`（binding 52，**SAMPLED_IMAGE** 槽）：与 addModelEntry 成对
		// （`rtgi.slang` 无条件声明 ⟹ 两个条目都必须绑）。恒绑定、不看门，门关 = 1×1 fallback，
		// 细则 → addModelEntry 同名注释与声明处。
		b.extra.push_back({.binding = 52, .sampler = false, .heapSlot = rtgiDiffuseSlot});
		// ReSTIR DI 点光源直出（binding 57，**SAMPLED_IMAGE** 槽）：恒绑定、不看门，门关 =
		// 1×1 fallback；shader 门位 `readRtgiDiConsume` 为 0 时一次都不读。与 binding 52 同一
		// 条「声明了未绑 = VVL」纪律，槽号必须在本条目生成之前存在。
		b.extra.push_back({.binding = 57, .sampler = false, .heapSlot = rtgiDiOutSlot});
		// 批 11.3-1e：IZB mask 位图 14（仅门开变体声明该 binding = VVL 静态活性须绑；
		// 门关原版 frag 无 binding 14 = 不占槽不绑定）。门关也预写 16B 零 fallback 于
		// 发号处（Resources::ensureIzbSlots），防门开首帧 IzbShadow 构造前的时序坑。
		if (izbSpec) {
			auto izb = res.ensureIzbSlots();
			if (!izb)
				throw std::runtime_error("light entry: izb slots: " + izb.error().describe());
			b.extra.push_back({.binding = 14, .sampler = false, .heapSlot = izb->mask});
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
			logger->debug("pipeline entry: {} (gbuffer slots {}/{}/{}/{}/{}, env {}) → 下标 {}",
				stateName, albedoSlot, normalSlot, positionSlot, metalRoughSlot, emissiveSlot,
				env.get() ? "on" : "off", index);
		return index;
	}

	// 阴影段与遮挡 pass 的**全部条目装配**（addShadowEntry / addShadowMaskEntry / addIzbMaskEntry
	// 及 bind/查询 + ★18-B1 / ★M-1b 簇路径与真 MDI 变体）定义在 partition shader_registry:shadow
	// （缝 = pass 族：主渲染 forward/deferred/light 条目住本单元，阴影段条目住那份；拆的直接
	// 触发条件 = 阶段 3 追加 binding 48..51 后本单元 485 代码行贴 500 红线，先例 = :fullscreen
	// 与那份分区头注；契约注释在接口 shader_registry.cppm）。纯搬移零行为变化。

	Knodax::ShaderEffect ShaderRegistry::loadShaderEffect(const Knodax::PipelineSpec& spec) {
		auto meshResult = Knodax::loadShaderSpv(spec.meshSpv);
		if (!meshResult) throw std::runtime_error(meshResult.error().describe());
		auto fragResult = Knodax::loadShaderSpv(spec.fragSpv);
		if (!fragResult) throw std::runtime_error(fragResult.error().describe());

		Knodax::ShaderEffect effect;
		effect.meshStageSpv = std::move(*meshResult);
		effect.fragStageSpv = std::move(*fragResult);
		// taskSpv **非空才读**（空 = 无 task stage，其余条目零影响）。🔴 非空却读不到 = 直接抛：
		// 配错路径绝不能静默退化成"没有 task"——那条管线的 mesh 正在等 payload，退化 = 静默画错。
		if (!spec.taskSpv.empty()) {
			auto taskResult = Knodax::loadShaderSpv(spec.taskSpv);
			if (!taskResult) throw std::runtime_error(taskResult.error().describe());
			effect.taskStageSpv = std::move(*taskResult);
		}
		return effect;
	}

void ShaderRegistry::bindPipelineToAsset(const char* name, uint32_t assetId) {
		auto idx = pipelineIndex(name);
		if (!idx)
			throw std::runtime_error(fmt::format("pipeline entry not found: {}", name));
		assets.setPipelineIndex(assetId, *idx);
	}

/**
 * 批 11.5/11.6 + S4.5a-2：软阴影变体 spec 查表/建表。后缀来自形态决策表的 `spvSuffix`
 * （"两门同开"这枚非法组合在枚举里表达不出来，让位链随 N6b 结构性消失）。只对 light
 * 采样 frag 一族加后缀：包含 `light.frag_IZB_CONSUME.spv`（拼出 ..._EVSSM_SOFT 与
 * kdx_shader_defined2 同源）；depth-only 的 shadow.frag 不加（四档本就同一份 SPV）。
 * 两档都不开时原样返回 base = 原版 SPV 红线构造性保证（运行时 flag 分支会被 slang fp
 * 重排坑穿，2026-10-02 实测教训）。
 */
const Knodax::PipelineSpec* ShaderRegistry::shadowVariantSpecFor(const Knodax::PipelineSpec* base,
	ShadowMode mode) const {
	if (!base)
		return base;
	const auto plan = shadowFormPlan(shadowConfig(), mode);
	if (plan.spvSuffix.empty())
		return base;
	const std::string_view path{base->fragSpv};
	const auto slash = path.find_last_of("/\\");
	const std::string_view file = slash == std::string_view::npos ? path : path.substr(slash + 1);
	static constexpr std::array<std::string_view, 1> kShadowConsumers{"light.frag"};
	bool consumer = false;
	for (const auto prefix : kShadowConsumers)
		consumer = consumer || file.starts_with(prefix);
	if (!consumer)
		return base;
	// 🔴 缓存键必须带 suffix：pcss / evssm 共用同一份 base frag，旧键（只按 fragSpv）
	// 会让两档互相覆盖——24 条变体同装配并存时这是静默选错 SPV 的形态。
	static std::map<std::string, Knodax::PipelineSpec> variantSpecs;  // 启动期单线程
	const std::string key = std::string{base->fragSpv} + "|" + std::string{plan.spvSuffix};
	if (auto it = variantSpecs.find(key); it != variantSpecs.end())
		return &it->second;
	Knodax::PipelineSpec variant = *base;
	const auto dot = variant.fragSpv.rfind(".spv");
	variant.fragSpv.insert(dot == std::string::npos ? variant.fragSpv.size() : dot, plan.spvSuffix);
	// 条目名后缀 = spv 后缀的小写短名（表里没有的后缀不会走到这里，故无需兜底分支）
	variant.name = base->name
		+ (plan.spvSuffix == "_EVSSM_SOFT" ? "_evssm" : "_pcss");
	return &variantSpecs.emplace(key, std::move(variant)).first->second;
}

/** 当前档入口（契约见接口）：解析档覆盖配置档，单一来源 = shadowVariantSpecFor。 */
const Knodax::PipelineSpec* ShaderRegistry::softShadowVariantSpec(const Knodax::PipelineSpec* base) const {
	return shadowVariantSpecFor(base, resolvedShadowMode().value_or(shadowConfig().mode));
}

}  // namespace Knodax
