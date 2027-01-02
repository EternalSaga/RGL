module;
export module shader_registry;

import kdxstd;
import kdxvk;
import kdxlogger;

import vk_device;
import vk_resources;
import scene_data;  // SceneDataService（架构债务续账步骤 1：scene data 槽移出内核）
import environment;  // Environment（架构债务续账步骤 3：env 单例/sky sampler 移出内核）
import asset_table;  // AssetTable（F 拆出：不再经内核透传）
import shader;
import scene_render_config;  // PipelineSpec（SPV 路径）。**不 import scene_config**：那份模块
                             // 带着 entities[].physics 与整份场景配置，kdxframe 只要这一枚
                             //（docs/物理模块化_plan.md §1.2 第一条易漏边）
import runtime_config;  // RuntimeConfig（pickMeshletMeshVariant 入参：overlay 门 + instrument 三态位）
import shadow_config;   // ContactShadowMode（addContactShadowEntry 按档选 spec：_ss / _rt）
import material_types_generated;
import vkerror;

namespace Knodax {

/**
 * 克隆管线用途（Phase 10 批 10.5 引入 picking、10.7 加 highlight）。
 *
 * 两者机制完全同构：把 model 族条目的 mesh SPV 配上一个**只写固定输出、不做完整
 * 光照**的替换 frag，录制期按 draw 重放一遍。故共用一套 remap 表（cloneRemap），
 * 用途做第一维索引——新增用途（如将来的 outline）只需加一个枚举值 + 一次
 * addCloneEntries 调用，不动既有表与下标语义。
 */
export enum class ClonePurpose : uint8_t {
	picking = 0,    // 批 10.5：写 objectIndex+1 进 r32ui object_id（回读取 id）
	highlight = 1,  // 批 10.7：菲涅尔边缘发光 alpha 混合叠加 scene_hdr（视觉高亮）
	// D 批（债-35 ②）：蒙皮速度 prepass。与上面两条同属「model 族条目重放」，但 mesh **也换**
	// （多输出 prevClip varying）+ bindings 追加 binding 60/61（上一帧历史 buffer）。
	velocitySkinned = 2,
	kCount = 3,     // 用途计数（remap 表第一维长度；非有效用途）
};

/**
 * 簇路径叠加条目的 **mesh SPV 变体**（★1-a1ii-α debug 档 + ★0.5-b2 tint 档；
 * 债-129 S2 起由配置键 `meshlet.instrument` 三态直接选档，原 `meshlet.debug`/`meshlet.tint`
 * 两布尔的「同真 ⟹ tint 优先」让位规则随合并**结构性消失**——该非法态写不出来）。
 *
 * 门 = 选 SPV 变体不是运行时 flag（2026-10-02 slang fp 重排教训，同 IZB/PCSS/EVSSM 纪律）：
 *  · `base`        = `meshlet.mesh.spv`（正常叠加：共面 + eLess ⟹ 零写入）
 *  · `debugOffset` = `meshlet.mesh_MESHLET_DEBUG_OFFSET.spv`（clip.z 拉向相机 + 翻法线）
 *  · `tint`        = `meshlet.mesh_MESHLET_TINT.spv`（着色输入写常数、clip 不动；共面双臂
 *                    的阳性对照，`meshlet.coplanar` 的 equal/ne 两臂靠它做非空洞证明）
 */
export enum class MeshletMeshVariant : uint8_t {
	base = 0,        ///< 正常叠加档
	debugOffset = 1, ///< `meshlet.instrument = "offset"`：沿视向偏移 + 翻法线
	tint = 2,        ///< `meshlet.instrument = "tint"`：着色输入写常数、深度不动
};

/**
 * 叠加 mesh SPV 变体选档（★0.5-b2 的三档 base/debug/tint + **债-105** 的归属裁决 +
 * **债-129 S2** 的类型消灭：原「tint 与 debug 同真 = tint 优先」的让位分支已删——
 * 配置层是一枚三值 `MeshletInstrument`，同真形态**不可表示**，无需也让位）。
 *
 * 🔴 变体位**归叠加段所有**：`mode != "overlay"` 时**一律 base**——这是**条目级**开关（变体经
 * `bakeMeshletEntries` 的 `variant` 烘进**条目**），而那批条目同时是 β-1 原位取代的宿主
 * （`makeOpaqueCall` 读 `asset.meshletPipelineIndex`）⟹ 叠加段不开也能改产品路的几何
 * （DEBUG_OFFSET 把 clip.z 拉向相机 = 取代段整体错位；TINT 把着色输入写死 = 产品路变平色块）。
 * 这不是「仪器没宿主」而是「仪器渗进产品」。孤立组合（仪器开了但被强制归 base）的出声
 * 自债-106 起在 **gate_lint**（meshlet.instrument 规则）——原就近 warn
 * `warnMeshletVariantInstruments` 的判据是纯配置组合，同一根因不许多处各喊一条
 * （影子真相源），随迁移删除。
 *
 * 三档返回语义（债-129 S2 合并前后逐字不变）：none→base、offset→debugOffset、tint→tint。
 * 住在 shader_registry（= `MeshletMeshVariant` 与 SPV 路径表的 owner）= 单测可达：
 * 原住 `module main:meshlets` 实现分区，kdx_tests 链不到 main（既有覆盖缺口，本刀收口）。
 * @param cfg 运行配置（读 mode 选路档 + instrument 三态位）
 * @return 本跑该烘的 mesh SPV 变体
 */
export inline MeshletMeshVariant pickMeshletMeshVariant(const RuntimeConfig& cfg) {
	if (!cfg.modeIsOverlay())
		return MeshletMeshVariant::base;
	if (cfg.instrumentIsTint())
		return MeshletMeshVariant::tint;
	if (cfg.instrumentIsOffset())
		return MeshletMeshVariant::debugOffset;
	return MeshletMeshVariant::base;  // instrument = none = 正常叠加档
}

/**
 * 管线表一条（Phase 4 批次 2：从 vkrenderer.cppm 迁入，Vulkan 层零 entt）：
 * shader 风格名 + 其 RenderPipeline（shader object + 烘焙的 descriptor heap binding mapping）
 * + 显式 push constant 元数据（L5 解决：argsSize/pushDataSet 替代旧 "set 0 被两种 struct
 * 隐式共享"）。argsSize = 该管线 push constant 字节数（Phase 7b+ DrawArgs 仅 objectIndex
 * = 4B，material_types_generated static_assert 与 shader 反射一致）；pushDataSet = 0（显式）。
 */
export struct PipelineEntry {
	std::string name;                             // 条目名（模型 = "{规格}.v{顶点槽}.t{base槽}.n{normal槽}.o{orm槽}"，light 固定名）
	Knodax::RenderPipeline pipeline;                 // shader object + 烘焙 binding mapping（见 PipelineBindings）
	uint32_t argsSize = sizeof(Knodax::DrawArgs);    // push constant 字节数（DrawArgs 4B，仅 objectIndex）
	uint32_t pushDataSet = 0;                     // 显式 push constant set 号（vkCmdPushDataEXT 用）
	// Phase 10 批 10.4 热重载重建参数（buildReplacement 消费）：条目建成的两份输入存下
	// 即可原位重建——heap 槽运行期不漂移（binding mapping 恒可复用），SPV 由 hot reload
	// 侧提供新字节。默认值 = 未填（light 等一次性条目不影响：热重载只处理填了 spec 的条目）。
	Knodax::PipelineSpec spec;                       // SPV 规格路径（源 .slang 名 = basename 换扩展）
	Knodax::PipelineBindings bindings;               // 烘焙 mapping 参数（heap 槽/形态位/extra）
	bool modelEntry = false;                      // addModelEntry 建的模式位（picking 克隆范围判据 = mesh 接口是 ModelVertexOutput）
	/** 债-140 §27 直派模拟位（gfx1151 workaround，上游 Mesa#16670）：本条目的 task 是
	 *  MDI_DIRECT 变体 ⟹ 执行器对 `drawCount > 1` 的发 `drawMeshTasksEXT(drawCount,1,1)` 直派
	 *  而非间接命令。**唯一产地 = `addShadowMeshletMdiEntry` 的选路参数**（与 task SPV 同源，
	 *  派发形态与接口变体按构造不可分家）；消费点唯一 = `Renderer::drawOne`。 */
	bool directTaskDispatch = false;
	/** fragment 输出接口签名（`spvFragmentOutputSignature` 产物；空 = 未采集）。
	 *  🔴 DGC execution set 的**准入判据**：成员必须与 set 初始 shader 逐位同接口
	 *  （VUID-vkUpdateIndirectExecutionSetShaderEXT-None-11148），判据在
	 *  `DgcCommands::createExecutionSet` 构造期执行——不同族的条目（shadow 空输出 /
	 *  全屏 pass 单输出）混进去就是那条 VUID。 */
	std::string fragOutputSig;
};

/**
 * light 管线 spec（普通 / IZB 消费变体；findSpec 默认表 helper，批 11.3-1e 拆出控复杂度）。
 * IZB 变体 = 同一 light.frag.slang 的 -DIZB_CONSUME 编译产物（kdx_shader_defined）；
 * 门关选原版 = 原版 SPV 逐位不变（红线构造性保证）。
 * @param name spec 名
 * @return 命中 light/light_izb = spec 指针；否则 nullptr
 */
inline const PipelineSpec* findLightSpec(const char* name) {
	const bool izb = std::strcmp(name, "light_izb") == 0;
	if (izb) {
		static const PipelineSpec defaultLightIzb{
			"light_izb", "generated_shaders/light.mesh.spv",
			"generated_shaders/light.frag_IZB_CONSUME.spv"};
		return &defaultLightIzb;
	}
	if (std::strcmp(name, "light") != 0)
		return nullptr;
	static const PipelineSpec defaultLight{
		"light", "generated_shaders/light.mesh.spv", "generated_shaders/light.frag.spv"};
	return &defaultLight;
}

/**
 * 管线表（Phase 4：从 Renderer 迁出，零 entt——只认 slot/资产 id，不认场景实体）：
 *   条目全部按需动态加入：模型 / proc_* 预设 = addModelEntry、延迟光 = addLightEntry；
 *   模型条目按 (规格, 顶点 slot, base 纹理 slot, normal slot,
 *   orm slot) 五元组组合去重——binding mapping 是 shader object 级状态（无法运行时换），
 *   同组合的映射恒等，故共享一条条目而非每 primitive 一条（Phase 4 验收：392 primitive
 *   → 12 条；Phase 8 ③a 扩 normal/orm 槽后条目数仍 ≤ 材质贴图组合数）。
 * 渲染 system 经资产记录的 pipelineIndex（数值）取条目，录制路径零字符串查找（E2.4）。
 * 条目下标写回资产记录经 bindToAsset / bindPipelineToAsset（启动期一次）。
 */

export class ShaderRegistry {
   public:
	/**
	 * 构造（main.cpp 初始化层构造顺序第 5 站：Resources→ShaderRegistry→Renderer）：
	 * specs 来自 configs/scene.lua（name → SPV 路径），按 name 索引；条目全按需建
	 *（模型 / proc_* 预设 = addModelEntry、延迟光 = addLightEntry）——
	 * 画不画 = entity 有无，无内容专属的构造期恒建条目。
	 * @param device 设备层（RenderPipeline 创建）
	 * @param res 资源层（heap / sampler 槽 / env——binding mapping 烘焙）
	 * @param sceneData scene data 服务（幂等创建 buffer + 各子范围槽，架构债务续账步骤 1）
	 * @param env 环境服务（env 槽/sky sampler binding 4/5 烘焙，架构债务续账步骤 3）
	 * @param specs 管线规格（scene.lua pipelines 表，name → SPV 路径；缺条目时
	 *   findSpec 回落默认路径）
	 * @param hdrScRgb true = swapchain 为 scRGB（tonemap 换 `TonemapScRgb` 泛型特化，
	 *   ACES 后乘 203/80；SDR 路径仍用 `TonemapSdr` 原版 SPV）
	 * @param tonemapCurve tonemap 曲线档（configs/runtime.lua `tonemap.curve`，P1-F1）：
	 *   aces（默认）= 上面那两份原版 SPV；filmic = 自有 filmic 特化（SDR / scRGB 各一份）。
	 */
	ShaderRegistry(Knodax::DeviceContext& device, Knodax::Resources& res,
		Knodax::SceneDataService& sceneData, Knodax::Environment& env, Knodax::AssetTable& assets,
		std::span<const Knodax::PipelineSpec> specs, bool hdrScRgb = false,
		TonemapCurve tonemapCurve = TonemapCurve::aces)
		: device(device),
		  res(res),
		  sceneData(sceneData),
		  env(env),
		  assets(assets),
		  hdrScRgb(hdrScRgb),
		  tonemapCurve(tonemapCurve),
		  tonemapHdrSpec{"tonemap", "generated_shaders/light.mesh.spv",
		      "generated_shaders/tonemap.frag_HDR_SCRGB.spv"},
		  tonemapFilmicSpec{"tonemap_filmic", "generated_shaders/light.mesh.spv",
		      "generated_shaders/tonemap.frag_FILMIC.spv"},
		  tonemapFilmicHdrSpec{"tonemap_filmic", "generated_shaders/light.mesh.spv",
		      "generated_shaders/tonemap.frag_FILMIC_HDR_SCRGB.spv"} {
		for (const auto& spec : specs)
			styles[spec.name] = spec;
		if (hdrScRgb) {
			if (auto* logger = KDXLogger::getInstance())
				logger->info("tonemap: HDR scRGB variant (ACES * 203/80) selected");
		}
		if (tonemapCurve == TonemapCurve::filmic) {
			if (auto* logger = KDXLogger::getInstance())
				logger->info("tonemap: curve = filmic（自有 filmic，AgX-like；非标准 AgX）");
		}
	}

	/**
	 * 条目名 → 下标（启动期解析用：bindPipelineToAsset / 防御检查；每帧路径经资产
	 * 记录的 pipelineIndex 直接取，零字符串查找）。
	 * @param name 条目名（见 PipelineEntry.name 规则）
	 * @return 条目下标；nullopt = 无此条目
	 */
	[[nodiscard]] std::optional<uint32_t> pipelineIndex(std::string_view name) const {
		auto it = indexByName.find(std::string(name));
		return it == indexByName.end() ? std::nullopt : std::optional<uint32_t>(it->second);
	}
	/**
	 * 下标 → 条目（Renderer draw 循环 / 截图回读路径取整条目：pushDataSet + pipeline）。
	 * @param index 条目下标
	 * @return 条目 const 引用（无界检查，调用方保证下标有效）
	 */
	[[nodiscard]] const PipelineEntry& entry(uint32_t index) const { return entries[index]; }
	/**
	 * 全管线表 const 视图（Phase 7b：DGC execution set 构造期逐条目一次性写 mesh/frag
	 * shader——容量 = 2×entries.size()）。
	 * @return entries 的 const span（下标 = 绘制契约 = 资产 pipelineIndex）
	 */
	[[nodiscard]] std::span<const PipelineEntry> entriesView() const { return entries; }

	/**
	 * S4.5：本注册表创建过的 fullscreen 条目 state 名（基础 + 运行期变体）。
	 * Renderer 构造期用它补 `fullscreenPipelineIdx`，不再 import scene 的资源表。
	 * @return state 名（创建序；可能含基础名，emplace 幂等）
	 */
	[[nodiscard]] std::span<const std::string> fullscreenStateNames() const {
		return fullscreenStates;
	}

	/**
	 * 热重载重建 · 第一步（Phase 10 批 10.4；调用方 = shader_hot_reload）：用条目存的
	 * spec/bindings + 新 SPV 造一条**新的** RenderPipeline——在役条目不动，旧 pipeline
	 * 仍活着（execution set 此刻仍可安全指向旧句柄）。签名守卫（同签名判定）在调用方
	 * 完成，本函数不做校验。
	 * @param index 条目下标
	 * @param effect 新编译的 mesh + frag SPV
	 * @throws vk::SystemError 等（vkCreateShadersEXT 失败 = 新 SPV 不可加载，调用方
	 *         catch 后保留旧管线）
	 */
	[[nodiscard]] Knodax::RenderPipeline buildReplacement(uint32_t index, const Knodax::ShaderEffect& effect) {
		return Knodax::RenderPipeline(device.getDevice(), effect, entries[index].bindings,
			entries[index].name);
	}

	/**
	 * 热重载重建 · 提交（第二步，时序契约）：**调用方前置 = waitForIdle + execution set
	 * 槽已指向新句柄**（旧句柄零 in-flight 引用 + 集合内零残留引用），本函数 move 覆盖
	 * 条目 = 旧 VkShaderEXT 在赋值点销毁。pipelineIndex 不变 = 资产表/cull 序列表零改动。
	 * @param index 条目下标
	 * @param fresh buildReplacement 产物
	 */
	void commitReplacement(uint32_t index, Knodax::RenderPipeline&& fresh) {
		entries[index].pipeline = std::move(fresh);
	}

	/**
	 * 克隆条目（Phase 10 批 10.5 picking / 10.7 highlight 共用机制）：把当前表
	 * **全部 model 族条目**克隆出指定 frag 的变体——mesh SPV = 原条目 mesh、frag SPV
	 * = 传入的克隆 frag、bindings 原样（批 M：克隆 frag 不声明的 binding 由 RenderPipeline
	 * 按 mesh+frag 并集的 SPV 声明过滤在烘焙期滤掉，不再白烘；克隆 frag 若声明了 bindings
	 * 形态里没有的号，仍是「声明未 mapping」VVL 错误——两侧同向约束不因克隆放松）。非 model 条目（天空盒/光 = mesh 输出接口非
	 * ModelVertexOutput）不克隆——重放路对其跳过。
	 * 装配时序契约 = main 于模型注册完成后调用（门 = diagnostics.picking；先于
	 * addLightEntry 等杂项条目 = 克隆段追加在 model 条目后）；既有条目下标语义零改动。
	 * @param purpose 克隆用途（进 remap 表键，见 cloneEntryFor）
	 * @param fragSpvPath 克隆 frag 的 SPV 相对路径（generated_shaders/ 下）
	 * @throws std::runtime_error 克隆 frag / model mesh SPV 读失败（装配期 fail-fast）
	 */
	void addCloneEntries(ClonePurpose purpose, const std::string& fragSpvPath);

	/**
	 * D 批（债-35 ②）：model 族条目的**蒙皮速度 prepass** 克隆（ClonePurpose::velocitySkinned）。
	 * 与 addCloneEntries 同构，但 mesh SPV 也换（独立入口 velocity_skinned.mesh，多输出 prevClip），
	 * 且每条克隆的 bindings 在 model 族原 bindings 上**追加两枚** storage 描述符：
	 * binding 60 = 上一帧调色板（paletteSlot）、binding 61 = 上一帧对象矩阵（matrixSlot）。
	 * 门关 = 装配层根本不调 ⟹ 零条目零命令。调用时序 = 模型注册完成后、light 等杂项条目之前
	 * （同 addCloneEntries 的 remap 下标稳定性契约）。
	 */
	void addVelocitySkinnedEntries(uint32_t paletteSlot, uint32_t matrixSlot);

	/**
	 * 克隆条目反查（执行器 picking / highlight 重放路逐 draw 调用）。
	 * @param purpose 克隆用途
	 * @param entry 原条目下标（DrawCall.pipeline）
	 * @return 克隆条目下标；nullopt = 该条目无此用途的克隆（天空盒/克隆条目本身）
	 */
	[[nodiscard]] std::optional<uint32_t> cloneEntryFor(ClonePurpose purpose,
		uint32_t entry) const {
		if (static_cast<size_t>(purpose) >= cloneRemap.size())
			return std::nullopt;
		const auto& remap = cloneRemap[static_cast<size_t>(purpose)];
		if (entry >= remap.size() || remap[entry] == kNoClone)
			return std::nullopt;
		return remap[entry];
	}

	/**
	 * 模型管线条目（资产上传期）：用管线规格创建 RenderPipeline，binding mapping 显式烘焙
	 * 顶点 slot + 纹理槽（binding 0 = 顶点 buffer 槽、binding 1 = resource heap 的
	 * baseColor SAMPLED_IMAGE 描述符槽、binding 2 = sampler heap 槽——OpTypeSampler 映射，
	 * 共享一份 sampler 描述符，偏移 = samplerSlot * samplerHeap.getDescriptorSize()；
	 * scene data 各子范围载体（fillSceneRegionSlots）、4/5 = env 恒传入（批 M 按 SPV 声明
	 * 过滤烘焙）；binding 6/7 =
	 * normal/orm 贴图槽
	 *（Phase 8 ③a）、binding 8 = emissive 贴图槽（Phase ③，extra 追加，见 impl））。
	 * 首参 specName = 管线规格名（Phase 4 批次 3：风格→规格名映射在装配层经
	 * resolvePrimitiveSpecName（按数值 RenderMode 查两族模式表）完成，本函数只认规格名）；
	 * 按 (规格, 顶点 slot, base 纹理 slot, normal slot,
	 * orm slot, emissive slot, sampler slot) 七元组组合去重——同组合返回既有条目下标（不重复建
	 * shader object）；新组合建条目并记入 indexByName / 去重表。sampler 进键是 P1 的修正：
	 * 同一组纹理槽配 REPEAT 与 CLAMP_TO_EDGE 两个 sampler 时 binding 2 的偏移不同，旧键会
	 * 错误复用第一个条目（条目名也带 sampler 槽，同一处拼写）。返回条目下标，调用方经
	 * bindToAsset 写回资产记录（renderListSystem 经资产表解析管线，无字符串约定）。失败（规格缺失 /
	 * SPV 加载失败等）抛出（同构造期路径）。
	 * @param specName 管线规格名（resolvePrimitiveSpecName 产物 / findSpec 回落词表）
	 * @param vertexSlot 顶点 buffer heap 槽（binding 0；模型顶点/索引共享同一 buffer）
	 * @param textureSlot baseColor 纹理 SAMPLED_IMAGE heap 槽（binding 1；白纹理 = 纹理首槽）
	 * @param normalSlot normal 贴图 SAMPLED_IMAGE heap 槽（binding 6；无贴图 = 中性法线纹理槽）
	 * @param ormSlot ORM 贴图 SAMPLED_IMAGE heap 槽（binding 7；无贴图 = 白纹理槽）
	 * @param emissiveSlot emissive 贴图 SAMPLED_IMAGE heap 槽（binding 8；无贴图 = 白纹理槽）
	 * @param samplerSlot 本条目使用的 sampler heap 槽（binding 2；默认 = 共享 REPEAT 槽
	 *        ensureShared，材质任一实际纹理槽 CLAMP_TO_EDGE 时 = ensureMaterialClamp）
	 * @param shadowMapSlot 阴影图 SAMPLED_IMAGE 槽（**binding 12**，Phase 11 批 11.2；无条件
	 *        传入，批 M 按 SPV 声明过滤烘焙——不 import shadow.slang 的风格不声明 = 不烘，
	 *        import 了 = 声明了 = 必有此条）
	 * @param shadowSamplerSlot 阴影专用 NEAREST sampler 槽（**binding 13**；不能用共享的 LINEAR，
	 *        深度格式无 filterable 能力）
	 * @param evssmMapSlot EVSSM 矩图 SAMPLED_IMAGE 槽（**binding 15**，批 11.6d-2；无条件
	 *        传入（同 binding 12 纪律），门关 = -DEVSSM_SOFT 变体不存在、binding 不声明 =
	 *        批 M 过滤不烘；binding 16 = 矩 sampler **复用本条目共享 LINEAR sampler**（矩图集
	 *        linear 过滤 = mip 高斯核；uv 恒 clamp 在块内 → wrap 模式无关））
	 * @param rtgiDiffuseSlot 实时 RTGI 的 `rtgi_diffuse_full` **SAMPLED_IMAGE** 槽（**binding 52**，
	 *        实时单帧消费这一刀）。与 36..45 / 48..51 同一条「恒绑定」纪律：`rtgi.slang` 恒声明
	 *        该 binding，而 shader object 创建期要求 SPV 资源接口里每枚 binding 都有 mapping
	 *        （实测删掉 = 启动期 `VUID-VkShaderCreateInfoEXT-flags-11292`），故**不看**
	 *        `rtgi.realtime`；门关 = 槽指向 1×1 fallback，shader 门位 0 一次都不读（被强制的只是
	 *        **mapping 存在**，不是**槽的内容**——细则 → `kRtgiAccumFallbackName` 声明处）。
	 *        槽号来源 = `ensureRtgiDiffuseFullSlot`（须先于本条目——mapping 烘后不能换槽）。
	 *        transparent 条目 = 本函数路，与 addLightEntry **成对**（只在一处加 = 另一处启动期红）
	 * @param aoSlot AO 可见度（r8_unorm，RTAO 产出）的 SAMPLED_IMAGE 槽（**binding 46**；
	 *        `transparent.frag` 采它乘在 GI 项上）。与 36..45 / 48..52 同一条「无条件追加」纪律，
	 *        未声明该 binding 的变体由批 M 过滤裁掉。槽号来源 = 装配层 **C1 之前**的
	 *        `ensureAoSlot`（与 addLightEntry 的 binding 46 同一枚号，mapping 烘后不能换槽）
	 * @param transmissionColorSlot 透射背景副本 `transmission_color` 的 SAMPLED_IMAGE 槽
	 *        （**binding 55**，P2b；`transparent.frag` 的 transmission 分支按屏幕 uv 采它）。
	 *        **无条件传入**：特性落图 = `ensureTransmissionColorSlot` 的真槽（C1 之前领），
	 *        特性关 = 1×1 白纹理槽（`AssetTable::getTexture(0).heapSlot`）⟹ SampleLevel 恒 1.0、
	 *        不越界。未声明 binding 55 的条目由批 M 过滤裁掉。
	 * @param pointShadowSlot 点光硬阴影旧 RGBA8 附件的 SAMPLED_IMAGE 槽（历史 **binding 14**；
	 *        P2-I I1 后 shader 改读 binding 63 可见度 SSBO，本参数仅为既有 descriptor 条目/
	 *        图形态兼容保留，SPV 未声明该 binding 时由批 M 过滤裁掉）。
	 * @return 条目下标（新组合 = entries 追加）
	 */
	[[nodiscard]] uint32_t addModelEntry(const std::string& specName, uint32_t vertexSlot,
		uint32_t textureSlot, uint32_t normalSlot, uint32_t ormSlot, uint32_t emissiveSlot,
		uint32_t samplerSlot, uint32_t shadowMapSlot, uint32_t shadowSamplerSlot,
		uint32_t evssmMapSlot, uint32_t rtgiDiffuseSlot, uint32_t aoSlot,
		uint32_t transmissionColorSlot, uint32_t pointShadowSlot);

	/**
	 * 簇化轴 ★1-a1ii-α：簇路径**影子叠加**管线条目（docs/mdi_plan.md §10.2）。
	 *
	 * 与 addModelEntry 的差别只有两处：
	 *  · **mesh SPV 换成 meshlet.mesh**（variant 选正常/DEBUG_OFFSET/TINT 变体——门 = 选
	 *    SPV 变体不是运行时 flag，2026-10-02 slang fp 重排教训）；
	 *    frag 与同规格模型条目**同一个 SPV**（输出接口同为 ModelVertexOutput）。
	 *  · 去重键 = (规格, base/normal/orm/emissive 纹理槽, sampler 槽, variant)，**不含顶点槽**——
	 *    簇路径全局只有一份顶点池（§10.2「条目退化成按纹理集键控」）；sampler 槽进键的
	 *    理由与 addModelEntry 同（wrap 不同的条目 binding 2 不同，不能复用）。
	 * 材质绑定与模型条目逐条同值（binding 1/2/6/7/8/12/13/15/16 + 3 + 4/5），追加簇 buffer 的
	 * **固定 binding**（17=顶点池 / 18=簇表 / 19=Tris / 20=Remap / 21=逐簇可见标志，
	 * §10.2「全局单例进固定 binding，不进 per-entry 描述符」；描述符内容由装配层
	 * wireMeshletBindings 写入这些 Runtime 段槽）。
	 * 🔴 binding 21（★1-a2-i）**无条件传入**：mesh SPV 只有一份、shader 侧无条件声明该 binding，
	 * 而 descriptor heap 下「声明了 binding 却无 mapping」是 VVL 错误。批 M 的按声明过滤
	 * **不豁免它**——真声明了 ⟹ 照烘（依据从「多烘一条空转无害」变成「声明了就必须烘」，
	 * 未声明的条目侧传了才被滤）。门关时那张表的内容是全 1（= 全可见），不是「没有这张表」。
	 * modelEntry 位 = false：picking/highlight 克隆与 DGC 候选都不吃本条目（叠加不参与
	 * 候选序对账）。
	 * @param specName 管线规格名（与同 primitive 的模型条目同名 = 同一 frag）
	 * @param textureSlot/normalSlot/ormSlot/emissiveSlot 材质纹理 heap 槽（同模型条目）
	 * @param samplerSlot 本条目使用的 sampler heap 槽（binding 2；与同 primitive 的模型条目选
	 *        同一个槽：默认共享 REPEAT，材质任一实际纹理槽 CLAMP_TO_EDGE 时 = clamp 槽）
	 * @param shadowMapSlot/shadowSamplerSlot 阴影图 + NEAREST sampler（binding 12/13）
	 * @param evssmMapSlot EVSSM 矩图槽（binding 15）
	 * @param clusterSlots 5 个簇 buffer 描述符槽（vertexPool/clusters/tris/remap/clusterVisible
	 *        序 = binding 17-21 升序，🔴 binding 号 ≠ 槽号：这里传的是**槽号**）
	 * @param variant mesh SPV 变体（base/debugOffset/tint，见 MeshletMeshVariant）
	 * @param transmissionColorSlot 透射背景副本 SAMPLED_IMAGE 槽（binding 55，与
	 *        addModelEntry 同名同值：特性落图 = 真槽，特性关 = 白纹理槽）
	 * @param pointShadowSlot 点光硬阴影旧 RGBA8 附件 SAMPLED_IMAGE 槽（历史 binding 14，
	 *        同 addModelEntry；P2-I I1 后 shader 改读 binding 63 可见度 SSBO，仅作条目兼容）
	 * @return 条目下标（同键重复调用返回既有下标）
	 */
	[[nodiscard]] uint32_t addMeshletEntry(const std::string& specName, uint32_t textureSlot,
		uint32_t normalSlot, uint32_t ormSlot, uint32_t emissiveSlot, uint32_t samplerSlot,
		uint32_t shadowMapSlot, uint32_t shadowSamplerSlot, uint32_t evssmMapSlot,
		std::array<uint32_t, 5> clusterSlots, MeshletMeshVariant variant,
		uint32_t transmissionColorSlot, uint32_t pointShadowSlot);

	/** 簇路径叠加条目写回资产记录（★1-a1ii-α，与 bindShadowToAsset 同节奏）。
	 * @param assetId mesh 资产记录 id
	 * @param entryIdx addMeshletEntry 返回的条目下标
	 */
	void bindMeshletToAsset(uint32_t assetId, uint32_t entryIdx);

	/**
	 * 天空盒管线条目（addSkyEntry）已随 forward 绘制机制删除（2026-10-18 图变体收敛
	 * 刀②.2，git:docs/archive/图变体收敛_plan.md §6.2：执行 skybox DrawCall 的 pass 只存在于已删的
	 * forward 图；deferred 的天穹对应物 = env.intensity 总闸）。
	 */

	/**
	 * Phase 7 D1：deferred light pass 管线条目（单条目；原仿 addSkyEntry，该条目已随刀②.2 删除）。spec = "light"
	 *（全屏 mesh + 采样 frag）。binding：0/1 占位槽号（light mesh 不声明 = 批 M 过滤不烘）
	 * + 3 sceneData
	 *（readSceneLight 单灯）+ extra：4-8 → 5 个 G-buffer RT 的 SAMPLED_IMAGE 堆槽
	 *、8 → 共享 sampler、9/10 → env、**11 → emissive 第 5 通道**（Phase 8 剩余批次 B；
     * emissive 排尾——4-10 已被旧布局占用，勿按 kGBufferAttachments 序推断 binding）。
	 * 前提 = 5 G-buffer RT 已 ensureRtAttachment（其堆槽由调用点取入，跨 resize 复用不变）。幂等。
	 * @param albedoSlot G-buffer albedo RT 的 SAMPLED_IMAGE heap 槽（binding 4）
	 * @param normalSlot G-buffer normal RT 槽（binding 5）
	 * @param positionSlot G-buffer position RT 槽（binding 6）
	 * @param metalRoughSlot G-buffer metalRough RT 槽（binding 7）
	 * @param emissiveSlot G-buffer emissive RT 槽（binding 11，RGBA16F）
	 * @param samplerSlot 共享 sampler 的 sampler heap 槽（binding 8，sampler 映射）
	 * @param shadowMapSlot 阴影图 SAMPLED_IMAGE 槽（**binding 12**，与 shadow.slang 声明成对）
	 * @param shadowSamplerSlot 阴影专用 NEAREST sampler 槽（**binding 13**）
	 * @param evssmMapSlot EVSSM 矩图 SAMPLED_IMAGE 槽（**binding 15**，批 11.6d-2；
	 *        无条件传入（批 M 按声明过滤烘焙）+ binding 16 复用本条目 LINEAR sampler，
	 *        细则见 addModelEntry）
	 * @param aoSlot AO 可见度 SAMPLED_IMAGE 槽（**binding 46**；light.frag 采它乘在 GI 间接
	 *        漫反射上，AO 只剩 RTAO 一条通道。恒传入 = 图形态启动期定死；与 addModelEntry 的
	 *        transparent 条目同一枚槽号）
	 * @param directGtSlot 🔴 debug-only（门 `rtgi.direct_gt`）：direct-GT 屏幕纹理
	 *        （RGBA32F，`/gt-direct` 帧边界拷入）的 SAMPLED_IMAGE 槽（**binding 47**）。
	 *        恒传入 = light.frag SPV 恒声明（VVL 静态活性）；门关路径 shader 不读，
	 *        内容全 0 不坏像素。槽号来源 = Resources::ensureDirectGtSlot（须先于本条目）
	 * @param rtgiDiffuseSlot 实时 RTGI 的 `rtgi_diffuse_full` SAMPLED_IMAGE 槽（**binding 52**）：
	 *        门 `rtgi.realtime` 开时 `rtgiIrradiance` 采它（半分辨率**时域累积后**的辐亮度 L，消费者
	 *        乘 π）。与 36..45 / 48..51 同一条「恒绑定」纪律——恒传入、不看门（被强制的是
	 *        mapping 存在，实测删掉 = 启动期 VUID-11292），门关 = 1×1 fallback。
	 *        槽号来源 = `ensureRtgiDiffuseFullSlot`（须先于本条目）。
	 *        与 addModelEntry（transparent 条目）**成对追加**，细则 → appendRtgiSurfaceSlots
	 * @param rtgiDiOutSlot ReSTIR DI 直出 `rtgi_di_out` 的 SAMPLED_IMAGE 槽（**binding 57**）：
	 *        `light.frag` 门 `readRtgiDiConsume` 为 1 时直接加（出射 radiance，点光源）。
	 *        🔴 恒绑定、不看门（同 46/47/52 那条纪律）；门关 = 1×1 fallback（shader 不读）。
	 *        槽号来源 = `ensureRtgiDiOutSlot`（图事实 `rtgiDiDecorated`；须先于本条目）。
	 * @param contactShadowSlot 接触阴影可见度（R8）的 SAMPLED_IMAGE 槽（**binding 17**）+
	 *        binding 18 = 复用本条目已有的共享 LINEAR sampler（`samplerSlot` 算出的字节偏移，
	 *        与 16/45 同一枚，不新发号）。
	 *        🔴 **门关 = 白纹理 1×1**（`AssetTable::getTexture(0).heapSlot` = 纹理段首槽，契约在
	 *        `texture_pool`）⟹ `SampleLevel` 恒 1.0，而 `shadowFactor × 1.0` 是 **IEEE 精确**的
	 *        旁路（x·1.0 == x 逐位，对 [0,1] 内的有限值与 ±0 都成立）⟹ 出厂截图锚逐位不变。
	 *        恒绑定、不看门（同 46/47/52 那条纪律：被强制的是 mapping 存在，实测删掉 = 启动期
	 *        VUID-11292；门关只是 shader 乘 1.0，不是不绑）。
	 * @param pointShadowSlot 点光硬阴影旧 RGBA8 附件的 SAMPLED_IMAGE 槽（历史 binding 19；
	 *        P2-I I1 后 visibility 改经按灯数伸缩的 `PointShadowWord` storage buffer
	 *        binding 63 读取，本参数只保留 descriptor 映射兼容，SPV 未声明时过滤不烘）。
	 *        槽号来源 = 装配层 `ensurePointShadowSlot`（须先于本条目——mapping 烘后不能换槽）。
	 * @param hiZSlot 共享 Hi-Z 金字塔全 mip sampled 槽（**binding 85** `hiZTex`，阶段 3 批 3B）：
	 *        `di.raster` 不透明段 Top-2 点光屏幕空间近场接触阴影读 mip0 深度；`di.restir` /
	 *        无 Hi-Z 落图时传 1×1 fallback 槽（shader `!diTileListActive()` 早退一次都不读）。
	 *        恒绑定、不看门（同 46/47/52 一条纪律：SPV 恒声明 binding 85 ⟹ 缺 mapping = VVL）。
	 * @param stateName S4.5 条目名（= 图上 `pass.entryState`）。默认 "light" = 出厂基础条目；
	 *        变体名由 `variantStateName` 产出，调用点不手写组合。用于去重 / `PipelineEntry.name`
	 *        / fullscreenStateNames / 日志。
	 * @param specName S4.5 管线规格名。空 = 保持旧逻辑（`consumeIzbMask ? "light_izb" : "light"`），
	 *        显式给出时按它选 SPV 且 `== "light_izb"` 才烘 binding 14（IZB mask）。
	 * @param shadowMode S4.5 显式软影档（空 = 旧行为：走 `activeShadowFormPlan` 的当前档）。
	 *        非空时按 `shadowFormPlan(shadowConfig(), *shadowMode).spvSuffix` 生成 light 采样
	 *        frag 的变体 SPV——**不读全局当前档**，这样 24 条变体可以在同一装配里并存。
	 *        `none`/`csm` 无后缀与 base 同 SPV；depth-only shadow 条目四档本就同一份，不在此列。
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addLightEntry(uint32_t albedoSlot, uint32_t normalSlot,
		uint32_t positionSlot, uint32_t metalRoughSlot, uint32_t emissiveSlot,
		uint32_t samplerSlot, uint32_t shadowMapSlot, uint32_t shadowSamplerSlot,
		uint32_t evssmMapSlot, uint32_t aoSlot, uint32_t directGtSlot, uint32_t rtgiDiffuseSlot,
		uint32_t rtgiDiOutSlot, uint32_t contactShadowSlot, uint32_t pointShadowSlot,
		uint32_t hiZSlot,
		std::string_view stateName = "light", std::string_view specName = {},
		std::optional<ShadowMode> shadowMode = {});

	/**
	 * Phase 8 批次 ①：tonemap pass 管线条目（单条目，仿 addLightEntry）。spec = "tonemap"
	 *（mesh 复用 light.mesh.spv 全屏大三角 + ACES frag）。binding：0/1 占位 + 3 sceneData
	 *（@56 曝光 / Phase 11 批 11.4 起 @60 AO 强度）+ extra：4 → scene_hdr RT 的
	 * SAMPLED_IMAGE 堆槽、5 → 共享 sampler、**6 → ao RT 的 SAMPLED_IMAGE 堆槽**
	 * （r8_unorm 遮蔽量；施加强度 0 时逐位旁路，故该绑定恒在不影响基线）。
	 * 前提 = scene_hdr / ao 两个 RT 已 ensure + 领槽。幂等。
	 * @param sceneHdrSlot scene_hdr RT 的 SAMPLED_IMAGE heap 槽（binding 4）
	 * @param aoSlot ao RT（r8_unorm）的 SAMPLED_IMAGE heap 槽（binding 6）
	 * @param samplerSlot 共享 sampler 的 sampler heap 槽（binding 5）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addTonemapEntry(uint32_t sceneHdrSlot, uint32_t aoSlot,
		uint32_t samplerSlot, std::string_view stateName = "tonemap");

	/**
	 * 2026-11-06 AO 双通道重构：**RTAO 通道**的管线条目（条目名 = pass state = `"rtao"`）。
	 * spec = "rtao"（mesh 复用 light.mesh.spv 全屏大三角 + `rtao.frag.spv`）。「砍旧退化链」
	 * 之后这是 AO 的**唯一**通道（旧的 SSAO `addAoEntry` 已删）。
	 *
	 * ## 为什么条目名必须等于 state 名
	 * 执行器按 `pass.state` 去本表查固定全屏条目（vkrenderer_draws 的 fullscreenPipelineIdx），
	 * 而 `ao.rtao` plan 把那条 AO pass 的 state 改成了 `"rtao"` ⟹ 本条目不在 = Renderer
	 * 构造期 throw 点名 state（既有核对机制，不是本刀新加的分支）。
	 *
	 * ## binding（号 = `fragment_bindings_generated` 按 binding 变量名查，债-185；不手抄）
	 *  4 = `depthTex`（深度图，eDepth aspect）  5 = `pointSampler`（AO 专用 point sampler，深度图不可过滤）
	 *  6 = `normalTex`（`gbuffer_normal` 的 SAMPLED_IMAGE 堆槽，oct 法线，`Load` 直取不占 sampler）
	 *  7 = `g_tlas`（TLAS 的 ACCELERATION_STRUCTURE 堆槽）
	 * 🔴 6 号槽的**图侧前提**：`ao.rtao` plan 给那条 pass 追加了 `gbuffer_normal` 的
	 * sampleRead，否则采一张从未被转到 SHADER_READ_ONLY 的图 = VVL 报布局不符（装配层负责
	 * 两件事同门，缺一即抛，见 main:scene 的调用点）。
	 * 🔴 7 号槽**来源唯一** = `RtgiBake::traceSlots()->tlas`（与 `rtgi_trace` 同一枚；本函数不
	 * allocSlot、不写描述符——那是烘焙持有的那一份，另建一枚 = 第二个真相源，且逐帧 refit
	 * 只打中其中一枚）。
	 * @param depthSlot 深度图 SAMPLED_IMAGE heap 槽（binding 4）
	 * @param normalSlot gbuffer_normal 的 SAMPLED_IMAGE 堆槽（binding 6）
	 * @param tlasSlot TLAS 的 ACCELERATION_STRUCTURE 堆槽（binding 7）
	 * @param samplerSlot AO 专用 point sampler 的 sampler heap 槽（binding 5）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addRtaoEntry(uint32_t depthSlot, uint32_t normalSlot,
		uint32_t tlasSlot, uint32_t samplerSlot);

	/**
	 * GTAO（`ao.gtao`，docs/ssgi_gtao_plan.md 阶段 2）的**联合双边上采样**全屏条目
	 * （条目名 = pass state = spec 名 = `"gtao_upsample"`）。spec = `"gtao_upsample"`
	 * （mesh 复用 light.mesh.spv 全屏大三角 + `gtao_upsample.frag.spv`）。
	 *
	 * ## binding（号 = `fragment_bindings_generated` 按 binding 变量名查，同 addRtaoEntry）
	 *  4 = `depthTex`（全分辨率主深度，eDepth aspect）
	 *  5 = `pointSampler`（point sampler，深度图不可过滤）
	 *  6 = `normalTex`（`gbuffer_normal` 的 SAMPLED_IMAGE 堆槽，oct 法线）
	 *  7 = `gtaoRawTex`（半分辨率 `gtao_raw` 的 SAMPLED_IMAGE 堆槽）
	 * 🔴 图侧前提：`planGtao` 给 `gtao_upsample` 追加了 `gtao_raw` / `gbuffer_normal` /
	 * `depth` 的 sampleRead；装配层必须同门领槽（缺一即抛）。
	 * @param depthSlot 深度图 SAMPLED_IMAGE heap 槽（binding 4）
	 * @param normalSlot gbuffer_normal 的 SAMPLED_IMAGE 堆槽（binding 6）
	 * @param gtaoRawSlot gtao_raw 的 SAMPLED_IMAGE 堆槽（binding 7）
	 * @param samplerSlot point sampler 的 sampler heap 槽（binding 5）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addGtaoUpsampleEntry(uint32_t depthSlot, uint32_t normalSlot,
		uint32_t gtaoRawSlot, uint32_t samplerSlot);

	/**
	 * SSGI（`gi.ssgi`，docs/ssgi_gtao_plan.md 阶段 3）的**联合双边上采样 + 预乘加色 apply**
	 * 全屏条目（条目名 = pass state = spec 名 = `"ssgi_apply"`）。spec = `"ssgi_apply"`
	 * （mesh 复用 light.mesh.spv 全屏大三角 + `ssgi_apply.frag.spv`）。
	 *
	 * ## binding（号 = `fragment_bindings_generated` 按 binding 变量名查，同 addGtaoUpsampleEntry）
	 *  4 = `depthTex`（全分辨率主深度，eDepth aspect）
	 *  5 = `pointSampler`（point sampler，深度图不可过滤）
	 *  6 = `albedoTex` / 7 = `normalTex` / 8 = `positionTex` / 9 = `metalRoughTex` /
	 *  10 = `emissiveTex`（G-buffer 五通道 + emissive MaterialClass tag）
	 *  11 = `aoTex`（R8 ao 附件，施加 aoOnGi）
	 *  12 = `ssgiRawTex`（半分辨率 `ssgi_raw` 的 SAMPLED_IMAGE 堆槽）
	 *  + scene 段（fillSceneRegionSlots，含 54 材质扩展表）+ 镜面场 75..80（appendSceneFieldSlots）
	 * 🔴 图侧前提：`planSsgi` 给 `ssgi_apply` 追加了 `ssgi_raw` / `depth` / `ao` /
	 * `gbuffer_*` 的 sampleRead；装配层必须同门领槽（缺一即抛）。
	 * @param sceneHdrSlot scene_hdr 的 SAMPLED_IMAGE 堆槽（写目标，颜色附件）
	 * @param depthSlot 深度图 SAMPLED_IMAGE heap 槽（binding 4）
	 * @param albedoSlot G-buffer albedo 堆槽（binding 6）
	 * @param normalSlot G-buffer normal 堆槽（binding 7）
	 * @param positionSlot G-buffer position 堆槽（binding 8）
	 * @param metalRoughSlot G-buffer metalrough 堆槽（binding 9）
	 * @param emissiveSlot G-buffer emissive 堆槽（binding 10）
	 * @param aoSlot ao RT 的 SAMPLED_IMAGE 堆槽（binding 11）
	 * @param ssgiRawSlot ssgi_raw 的 SAMPLED_IMAGE 堆槽（binding 12）
	 * @param samplerSlot point sampler 的 sampler heap 槽（binding 5）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addSsgiApplyEntry(uint32_t sceneHdrSlot, uint32_t depthSlot,
		uint32_t albedoSlot, uint32_t normalSlot, uint32_t positionSlot,
		uint32_t metalRoughSlot, uint32_t emissiveSlot, uint32_t aoSlot, uint32_t ssgiRawSlot,
		uint32_t samplerSlot);

	/**
	 * 债-178 **接触阴影** pass 的管线条目（条目名 = pass state = `"contact_shadow"`）。
	 * spec 按档选：`"contact_shadow_ss"` / `"contact_shadow_rt"`（mesh 都复用 light.mesh.spv
	 * 全屏大三角，只换 frag）。🔴 **pass.state 恒为基础名 `"contact_shadow"`**（StateKit /
	 * 图外锚点只认它）；S4.5a-2 起 rt 档另建一条 `contact_shadow_rt` 条目，由
	 * `pass.entryState` 选择。执行器按 entryState（空则 state）去本表查（vkrenderer_draws 的
	 * fullscreenPipelineIdx）⟹ 条目不在 = Renderer 构造期 throw 点名 state（既有核对机制
	 * `findMissingGraphEntry`，不是本刀新加的分支）。
	 *
	 * ## 与两条 AO 通道的关系（别读成"第三个 AO"）
	 * 三条 pass 写三张不同的附件、乘在三个不同的光照项上：`ao`/`rtao` 写 `ao` 附件乘 IBL 漫反射
	 * 或 GI 间接漫反射，本条目写 `contact_shadow` 附件乘**直接光**的阴影因子。
	 * 施加点的分工 = `docs/rtgi_plan.md` §4.3 那张表，本条是「直接光 | 接触阴影缺 | 该补接触」
	 * 那一格的实现体（台账 = 债-178）。
	 *
	 * ## binding（号 = 两份 shader 文件「绑定面」段的手抄号，本函数按**并集**一次绑好）
	 *  4 = 深度图 SAMPLED_IMAGE 堆槽（**只有 ss 档声明**）
	 *  5 = point sampler（深度图不可过滤；**只有 ss 档声明**）
	 *  6 = `gbuffer_position` 的 SAMPLED_IMAGE 堆槽（两档都声明，`Load` 直取）
	 *  7 = `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（两档都声明，`Load` 直取）
	 *  8 = TLAS 的 ACCELERATION_STRUCTURE 堆槽（**只有 rt 档声明，也只有 rt 档追加**）
	 * 🔴 **为什么绑并集而不是按档各写一份**：`bakeBindingMappings` 按 SPV 真声明的集合裁 mapping
	 * （批 M），多绑的那几条被裁掉、无害；而「按档各写一份 binding」= 两份会漂移的真相源，
	 * 且漂移不报错。号本身两档**共用**（6/7 同号）也是同一条理由。
	 * 🔴 **8 号按档追加**（不是"绑着无害"）：无 TLAS 时装配层根本不建 rt 档条目（那份 SPV
	 * 声明 RayQueryKHR，能力没开时建条目就是 VVL 错误）。4/5 两枚则**恒可绑**：
	 * `ensureDepthSampleSlot` / `ensurePointSampler` 都幂等、与 rtgi 无关。
	 * 🔴 8 号槽**来源唯一** = `RtgiBake::traceSlots()->tlas`（与 `rtgi_trace` / RTAO 同一枚；
	 * 本函数不 allocSlot、不写描述符——那是烘焙持有的那一份，另建一枚 = 第二个真相源，且逐帧
	 * refit 只打中其中一枚）。
	 * 🔴 图侧前提 = 图上那条 `contact_shadow` pass 的输入集合：`planContactShadowSs` 声明 depth
	 * 的 sampleRead、`planContactShadowRt` 不声明（两档 = 两个 feature id，同源在目录那侧）。ss 档少了那条读边，就是采一张
	 * 从未被转到 SHADER_READ_ONLY 的图 = VVL 报布局不符。
	 * @param mode 接触阴影档位（off 不该走到这里——off = 装饰器没落图 = 调用方不建条目）
	 * @param depthSlot 深度图 SAMPLED_IMAGE 堆槽（binding 4）
	 * @param samplerSlot point sampler 堆槽（binding 5）
	 * @param positionSlot gbuffer_position 的 SAMPLED_IMAGE 堆槽（binding 6）
	 * @param normalSlot gbuffer_normal 的 SAMPLED_IMAGE 堆槽（binding 7）
	 * @param tlasSlot TLAS 的 ACCELERATION_STRUCTURE 堆槽（binding 8；**仅 rt 档读**）
	 * @param stateName S4.5 条目名（= 图上 `pass.entryState`）。默认 "contact_shadow" = ss 档
	 *        基础条目；rt 档由 `variantStateName` 产出 "contact_shadow_rt"。档位仍由 `mode`
	 *        选 SPV，条目名只决定执行器查哪条绑定表（pass.state 恒为基础名）。
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addContactShadowEntry(ContactShadowMode mode, uint32_t depthSlot,
		uint32_t samplerSlot, uint32_t positionSlot, uint32_t normalSlot, uint32_t tlasSlot,
		std::string_view stateName = "contact_shadow");

	/**
	 * 前向点光硬阴影 pass 管线条目（条目名 = pass state = spec 名 = `"point_shadow"`；
	 * 与 contact shadow 同形：执行器按 state 查固定全屏条目，缺条目 = Renderer 构造期 throw）。
	 *
	 * 门关 = 装饰器没落图 = 调用方**不建**这条条目（图里根本没有这条 pass）。
	 * mesh 复用 light.mesh.spv 全屏大三角；frag = point_shadow.frag.spv（旧 "rt" 档）或
	 * point_shadow.frag_POINT_SHADOW_POLICY.spv（I2 Phase 2 的 rt_ssp/evssm/hybrid 三档；
	 * 选哪份由形态决策表的 pointShadows 决定，见 `shader_registry_fullscreen.cppm` 实现）。
	 *
	 * ## binding（号 = point_shadow.frag.slang「绑定面」段的手抄号）
	 *  6 = gbuffer_position（SAMPLED_IMAGE 堆槽，`Load` 直取）
	 *  7 = gbuffer_normal（SAMPLED_IMAGE 堆槽，`Load` 直取）
	 *  8 = TLAS（ACCELERATION_STRUCTURE 堆槽，唯一来源 = RtgiBake::traceSlots()->tlas）
	 *  63 = 点光可见度输出 `RWStructuredBuffer<PointShadowWord>`（P2-I I1；按灯数伸缩）
	 *  no sampler / no depth（本 pass 只 Load G-buffer，不像 ss 档 contact shadow 采深度）。
	 * 22/24/31/35 = scene data 子范围载体（fillSceneRegionSlots，含 binding 24 灯数组；
	 * 策略变体还读 73 = PointShadowPolicyBlock / 74 = PointShadowFaceBlock）。
	 * 🔴 **策略变体额外**（I2 Phase 3c，point_shadow_evssm.slang）：
	 *  15 = 点光矩图全 mip SAMPLED_IMAGE 堆槽（Resources::ensurePointEvssmSampleSlot）
	 *  16 = 线性 clamp sampler 的 sampler heap 偏移（SamplerLibrary::ensureMaterialClamp）
	 *  旧 "point_shadow" 规格不声明 15/16 ⟹ 旧档的行数/堆账不变。
	 * 🔴 position/normal 两个参数都是 uint32_t：写反不报错，症状是射线原点读到 oct 法线
	 * （RG16_SNORM）、法向读到 RGBA32F 位置 = 一片脏影而日志全绿（先例 → main:assets 注释）。
	 * @param positionSlot gbuffer_position SAMPLED_IMAGE 堆槽（binding 6）
	 * @param normalSlot gbuffer_normal SAMPLED_IMAGE 堆槽（binding 7）
	 * @param tlasSlot TLAS 堆槽（binding 8；RT 设备能力是硬前置，TLAS 在场判点在装配层）
	 * @param pointEvssmSampleSlot 点光矩图 SAMPLED_IMAGE 堆槽（binding 15，仅策略变体）
	 * @param pointEvssmSamplerSlot 线性 clamp sampler 的 sampler heap 槽（binding 16，仅策略变体）
	 * @param stateName S4.5 条目名（= 图上 `pass.entryState`）。只有 "point_shadow" 一档，
	 *        默认即基础名；显式传入仅为让装配层统一吃 `RgRuntimeResourcePlan`。
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addPointShadowEntry(uint32_t positionSlot, uint32_t normalSlot,
		uint32_t tlasSlot, uint32_t pointEvssmSampleSlot, uint32_t pointEvssmSamplerSlot,
		std::string_view stateName = "point_shadow");

	/**
	 * Phase 14 批 14.4：逐像素速度场 pass 管线条目（单条目，仿 addRtaoEntry）。S4.5 起
	 * resident 模式无条件调用（运行期可切换），未启用时条目闲置。spec = "velocity"（mesh 复用 light.mesh.spv 全屏
	 * 大三角 + 速度场 frag）。binding：0/1 占位 + 3 sceneData（@64 invViewProj +
	 * TAA 尾区 @723456 起两帧矩阵与内容位移）+ extra：4 → 深度图 SAMPLED_IMAGE 堆槽。
	 *
	 * **无 sampler 绑定**（与 ao 的唯一差别）：本 shader 用 `depthTex.Load(像素)` 直取，
	 * 不过滤 ⟹ 不需要也不该占 sampler 堆槽（`vkresources.cppm:350` 记的 2026-10-04
	 * sampler 槽相撞事故就是"自己算偏移"造成的；不占 = 不参与该风险）。
	 * 前提 = 深度图 usage 含 eSampled 且已领采样槽（Resources::ensureDepthSampleSlot，
	 * 与 ao 复用同一槽）。幂等。
	 * @param depthSlot 深度图 SAMPLED_IMAGE heap 槽（binding 4）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addVelocityEntry(uint32_t depthSlot);

	/**
	 * 批 12.6 TAA pass 管线条目（单条目，仿 addTonemapEntry）。S4.5 起 resident 模式
	 * 无条件建基础条目，并可按 `stateName` 建色链变体（taa_ssr）。spec = "taa"（mesh 复用 light.mesh.spv 全屏大三角 + 时域滤波
	 * frag）。binding：0/1 占位 + 3 sceneData（@723456 prevViewProj / @723520 motion /
	 * @723584 params / @64 invViewProj 深度重建）+ extra：4 → 本帧 scene_hdr RT 的
	 * SAMPLED_IMAGE 堆槽、5 → taa_hist RT 的 SAMPLED_IMAGE 堆槽、6 → 深度图堆槽
	 * （重投影的世界坐标来源）、7 → 共享 sampler（历史亚像素查找取 LINEAR；本帧色
	 * 在像素中心采样与点采等价）、8 → **point sampler**（D32Sfloat 深度不可过滤，
	 * 同 addRtaoEntry 的理由）、9 → **ao RT 的 SAMPLED_IMAGE 堆槽**（批 13.6：AO 施加点搬进
	 * taa pass = 时域滤波**之前**，与 Filament 同构；tonemap 据 scene data @723600.z 跳过）。
	 * 前提 = 两个 TAA RT 已 ensure + 领槽（ensureTaaSlots）+ 深度采样槽已领 + ao RT 已领槽。
	 * 幂等。
	 * @param colorSlot 本帧场景色（scene_hdr）SAMPLED_IMAGE heap 槽（binding 4）
	 * @param historySlot taa_hist RT 的 SAMPLED_IMAGE heap 槽（binding 5）
	 * @param depthSlot 深度图 SAMPLED_IMAGE heap 槽（binding 6，同 ao 条目复用同槽）
	 * @param samplerSlot 共享 sampler 的 sampler heap 槽（binding 7）
	 * @param pointSlot point sampler 的 sampler heap 槽（binding 8，ensurePointSampler）
	 * @param aoSlot ao RT 的 SAMPLED_IMAGE heap 槽（binding 9，同 tonemap 条目复用同槽）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addTaaEntry(uint32_t colorSlot, uint32_t historySlot,
		uint32_t depthSlot, uint32_t samplerSlot, uint32_t pointSlot, uint32_t aoSlot,
		std::string_view stateName = "taa");
	/**
	 * 批 14.5 第三批：AO 施加专用 pass 管线条目（单条目，仿 addTonemapEntry——本 pass 的
	 * 绑定面就是 tonemap 的前半段，去掉 ACES/曝光）。spec = "ao_apply"，mesh 复用
	 * light.mesh.spv 全屏大三角。binding 0/1 顶点/索引占位、3 → scene data（@60 AO 强度
	 * + @723584 TAA 参数取 c_t 做 baseUv）+ extra：4 → 本帧场景色 RT 的 SAMPLED_IMAGE 堆槽、
	 * 5 → 共享 sampler（**必须 linear**：AO 走 baseUv 分数坐标，点采会随相位跳纹素，
	 * 见 shaders/ao_apply.frag.slang 纪律②）、6 → ao RT 的 SAMPLED_IMAGE 堆槽。
	 * 前提 = ao_applied RT 已 ensure + 领槽、ao RT 已领槽。幂等。
	 * @param colorSlot 本帧场景色（scene_hdr 或 taa_out）SAMPLED_IMAGE heap 槽（binding 4）
	 * @param aoSlot ao RT 的 SAMPLED_IMAGE heap 槽（binding 6，同 tonemap/taa 条目复用同槽）
	 * @param samplerSlot 共享 sampler 的 sampler heap 槽（binding 5）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addAoApplyEntry(uint32_t colorSlot, uint32_t aoSlot,
		uint32_t samplerSlot, std::string_view stateName = "ao_apply");

	/**
	 * 批 15.3-B：SSR **march** pass 管线条目（半分辨率，写 ssr_trace RT）。S4.5 起
	 * deferred 图无条件建条目（运行期可切换），未启用时条目闲置。spec = "ssr_trace"（mesh 复用 light.mesh.spv 全屏大三角 + ssr_trace.frag）。
	 * binding：0/1 占位 + 3 sceneData（binding 31 的 `SsrParamsBlock.viewProj` = 本帧**抖动后** proj·view，ray march
	 * 把命中点投回屏幕 uv 用）+ extra：4 → 本帧场景色（**恒 scene_hdr**，理由见 addSsrTraceEntry
	 * 定义处注释）、5/6/7 → G-buffer normal/position/metalrough 采样槽（通道号镜像 light.frag）、
	 * 8 → 深度图采样槽（与 ao/velocity/taa 复用同一份 ensureDepthSampleSlot 的槽）、
	 * 9 → G-buffer albedo 采样槽（Schlick fresnel 的 F0 = lerp(0.04, albedo, metal)——金属
	 *   表面的 F0 就是 albedo，不绑它等于把所有表面当介质，靶的金属地面反射会整个不出来）、
	 * 10 → 共享 LINEAR/ClampToEdge sampler（**只有**命中点取反射色用它；直通路径与逐像素自身
	 *   量全走 `Load`，判据根据见 ssr_trace.frag.slang 绑定面那条 ⚠）、
	 * 11/12 → env cubemap 采样槽 + sky sampler（批 15.2 子步 C：命中处减 IBL specular 的镜像
	 *   重算源；env 不是图附件，走 extra = light pass 9/10 同法，图零改动；env 未上传 = 占位
	 *   0/0，shader 端 mipRange=0 恒不采样）、
	 * 13 → G-buffer emissive 采样槽（.a = MaterialClass tag：IBL 相减按 light.frag 的分类口径
	 *   走，植被镜面归零/光源强制电介质/clearcoat-sheen 扩展都由它决定；P1-D1 补）。
	 * 前提 = ssr_trace RT 已 ensure + 领槽、G-buffer 5 槽已领、深度采样槽已领。幂等。
	 * @param colorSlot scene_hdr 的 SAMPLED_IMAGE heap 槽（binding 4）
	 * @param normalSlot G-buffer normal RT 槽（binding 5）
	 * @param positionSlot G-buffer position RT 槽（binding 6）
	 * @param metalRoughSlot G-buffer metalrough RT 槽（binding 7）
	 * @param depthSlot 深度图 SAMPLED_IMAGE heap 槽（binding 8，同 ao 条目复用同槽）
	 * @param albedoSlot G-buffer albedo RT 槽（binding 9）
	 * @param samplerSlot 共享 sampler 的 sampler heap 槽（binding 10）
	 * @param emissiveSlot G-buffer emissive RT 槽（binding 13，MaterialClass tag）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addSsrTraceEntry(uint32_t colorSlot, uint32_t normalSlot,
		uint32_t positionSlot, uint32_t metalRoughSlot, uint32_t depthSlot,
		uint32_t albedoSlot, uint32_t samplerSlot, uint32_t emissiveSlot);

	/**
	 * 批 15.3-B：SSR **模糊+合成** pass 管线条目（全分辨率，写 ssr_applied）。
	 * spec = "ssr"（mesh 复用 light.mesh.spv 全屏大三角 + ssr_apply.frag）。binding：0/1 占位
	 * + 3 sceneData（本 pass 不读 ssrViewProj——模糊/加法全在屏幕空间，抖动只影响采样位置）
	 * + extra：4 → 本帧场景色（恒 scene_hdr，与 trace 同槽）、5 → ssr_trace RT 采样槽
	 * （预乘契约：rgb = weight·(F·reflected − iblSpec)，a = weight）、6 → G-buffer metalrough
	 * 采样槽（模糊核宽度 = roughness 的函数）、7 → 共享 LINEAR/ClampToEdge sampler（金角
	 * 螺旋 5 taps 采样半分辨率 trace RT 用；sampler 条目烘字节偏移，红线同 trace）、
	 * 8 → G-buffer normal、9 → G-buffer position（2026-12-20 材质启发式火点钳制的 n·v 与
	 * 视线重建；同 addSsrTraceEntry 的 G-buffer 槽）。
	 * 前提 = ssr_applied/ssr_trace RT 均已 ensure + 领槽。幂等。
	 * @param colorSlot scene_hdr 的 SAMPLED_IMAGE heap 槽（binding 4）
	 * @param traceSlot ssr_trace RT 的 SAMPLED_IMAGE heap 槽（binding 5）
	 * @param metalRoughSlot G-buffer metalrough RT 槽（binding 6）
	 * @param normalSlot G-buffer normal RT 槽（binding 8）
	 * @param positionSlot G-buffer position RT 槽（binding 9）
	 * @param samplerSlot 共享 sampler 的 sampler heap 槽（binding 7）
	 * @return 条目下标；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addSsrApplyEntry(uint32_t colorSlot, uint32_t traceSlot,
		uint32_t metalRoughSlot, uint32_t normalSlot, uint32_t positionSlot,
		uint32_t samplerSlot);

	/**
	 * Phase 11 批 11.2：阴影 depth-only 管线条目。spec = "shadow"（shadow.mesh.spv + 空壳
	 * shadow.frag.spv）。
	 *
	 * **为何按 vertexSlot 去重而不按六元组**：模型条目要区分 baseColor/normal/orm/
	 * emissive 四个纹理槽，而阴影 mesh 只读 modelVertexBuffer（binding 0）与 scene data
	 * 子范围载体（对象 MVP / 阴影 VP / ObjectDraw）
	 * ——纹理槽外的一切都不消费，因此唯一变量就是 vertexSlot。
	 * 每个 16MB 拼接块一个槽 → bistro 约 8 个条目（而不是 1591 个）。
	 *
	 * **为何不经模型条目的组合去重表**：阴影管线不读纹理逻辑（只读位置），
	 * 不存在“同纹理槽但纹理槽不同”的需求；新建独立去重表会让“两套不同的去重键”
	 * 同时存在（模型空闲槽为什么不能用阴影空闲槽——两者绑的不是同一个纹理 buffer）。
	 *
	 * binding 映射：0 = 顶点 buffer 槽；1 = 索引槽（占位槽号，shadow mesh 不声明 = 批 M
	 * 过滤不烘）；3 = scene data（VP 区 + 对象矩阵表 + ObjectDraw 表）。**不纹理 / 不 sampler /
	 * 不 env**——shadow mesh/frag 两个文件都不声明它们（批 M 前是「烘了空转」，现在传了也
	 * 不烘；若将来 shader 声明了其中之一，条目侧必须补传——「声明了未 mapping」仍是 VVL 错误）。
	 * @param vertexSlot 顶点 buffer heap 槽（binding 0）
	 * @return 条目下标（同槽重复调用返回既有下标）
	 */
	[[nodiscard]] uint32_t addShadowEntry(uint32_t vertexSlot);

	/**
	 * 🔴 MASK cutout 的阴影 depth-only 管线条目（spec = "shadow_mask"：
	 * `shadow.mesh_SHADOW_ALPHA_TEST.spv` + `shadow.frag_SHADOW_ALPHA_TEST.spv`）。
	 *
	 * 与 `addShadowEntry` 的唯一差别 = **多烘两条纹理 binding**（1 = baseColor SAMPLED_IMAGE、
	 * 2 = 共享 sampler），因为 frag 要靠它们采 alpha 后 discard。去重键因此从 `vertexSlot`
	 * 扩成 `(vertexSlot, textureSlot)`：同块顶点流 + 同张贴图的图元共享一条。
	 *
	 * 谁调用 = 装配层对**材质 alphaModeMask 的 primitive** 调一次（非 MASK 不调 ⟹ 不建条目 ⟹
	 * 那些图元继续吃原版 SPV，交付图逐位不变）。
	 * @param vertexSlot 顶点 buffer heap 槽（binding 0）
	 * @param textureSlot baseColor SAMPLED_IMAGE 槽（binding 1）
	 * @param samplerSlot 共享 sampler 槽（binding 2，字节偏移由内部换算）
	 * @return 条目下标（同 (槽, 贴图) 重复调用返回既有下标）
	 */
	[[nodiscard]] uint32_t addShadowMaskEntry(uint32_t vertexSlot, uint32_t textureSlot,
		uint32_t samplerSlot);

	/**
	 * 批 11.3-1d 后半：IZB mask pass 管线条目（spec = "izb_mask"：光空间 mesh +
	 * 走链 frag）。形态 = addShadowEntry 镜像（vertexSlot 去重 + scene data），
	 * 追加 extra bindings：5/6/7 → IZB head/nodes/mask 堆槽（Resources::
	 * ensureIzbSlots 稳定槽号；描述符内容由 IzbShadow 构造时写）。
	 * argsSize = 12（ShadowDrawArgs 8B + gridDim 4B，重放点拼接）。
	 * @param vertexSlot 顶点 buffer heap 槽（binding 0）
	 * @return 管线条目下标
	 */
	[[nodiscard]] uint32_t addIzbMaskEntry(uint32_t vertexSlot);

	/**
	 * mask 条目查询（重放点：shadow draw 的条目 → vertexSlot → mask 条目）。
	 * @param vertexSlot 顶点槽（entry.bindings.slotVertex）
	 * @return 条目下标；nullopt = 该顶点槽未建 mask 条目（门关或资产缺）
	 */
	[[nodiscard]] std::optional<uint32_t> izbMaskEntryFor(uint32_t vertexSlot) const;

	/**
	 * I2 Phase 3a：阴影条目 → **点光 face 克隆**条目（evssm/hybrid 档才有）。
	 *
	 * `addShadowEntry` / `addShadowMaskEntry` 在 `activeShadowFormPlan().pointShadows` 为
	 * `evssm`/`hybrid` 时，为每条新建的阴影条目惰性追加一条同 bindings、同 argsSize 的克隆，
	 * 只把 mesh SPV 换成 `SHADOW_POINT_FACE` 变体（`shadow_point` / `shadow_point_mask`）。
	 * 映射在创建时记下；本方法是**只读查询**（从不创建条目）：
	 * 录制期按原条目下标查，`off`/`rt`/`rt_ssp` 或未建克隆 = nullopt，调用方回退原条目。
	 * @param shadowEntry 原阴影条目下标（addShadowEntry / addShadowMaskEntry 的返回值）
	 * @return 点光 face 克隆条目下标；nullopt = 无克隆
	 */
	[[nodiscard]] std::optional<uint32_t> pointFaceEntryFor(uint32_t shadowEntry) const;

	/** 给模型资产回填阴影管线条目（启动期一次，与 bindToAsset 同节奏）。
	 * @param assetId 资产记录 id
	 * @param entryIdx addShadowEntry 返回的条目下标
	 */
	void bindShadowToAsset(uint32_t assetId, uint32_t entryIdx);

	/** 给 MASK 材质的资产回填 **cutout 阴影**管线条目（与 bindShadowToAsset 同节奏）。 */
	void bindShadowMaskToAsset(uint32_t assetId, uint32_t entryIdx);

	/**
	 * 簇化轴 ★18-B1：阴影段**簇路径** depth-only 管线条目（spec = "shadow_meshlet"：
	 * shadow_meshlet.mesh.spv + **复用** shadow.frag.spv）。docs/mdi_plan.md §18.5 前置清单。
	 *
	 * ## 为什么全场景 **1 条目**而 addShadowEntry 是 ~8 条目
	 *
	 * `addShadowEntry` 的唯一去重变量是 `vertexSlot`（阴影 mesh 只读 modelVertexBuffer +
	 * sceneData，纹理槽外一切不消费 ⟹ 每个 16MB 拼接块一个条目，bistro ≈8）。**这个去重键在
	 * 簇路径不存在了**：簇路径不读 per-资产拼接顶点 buffer，读的是全局单例的簇四段 buffer
	 * （§10.2「全局单例进固定 binding，不进 per-entry 描述符」）⟹ 条目退化成常量一份
	 * （同 addLightEntry 的"全局单例 ⟹ 单条目"形态）。
	 *
	 * ## binding 映射
	 *
	 *  · 0/1 = 合法占位槽号：本管线的 mesh/frag **两个 stage 都不声明 binding 0/1**（mesh 不
	 *    import model，frag 是空壳）⟹ 批 M 的按声明过滤在烘焙期把这两条**滤掉**（批 M 前是
	 *    「烘了空转无害」，现在根本不烘）。🔴 方向别记反：「声明了未 mapping」才是 VVL 错误
	 *    ——过滤只敢滤「没声明的」，声明了的（如 3/17-20）照烘（addLightEntry 的
	 *    0/1 占位既证方向）。
	 *  · 3 = scene data（`hasSceneData = true`）：readObjectClusterRange / readObjectMatrix /
	 *    readShadowViewProj 三张表都在这一份 buffer 里。
	 *  · 17/18/19/20 = 簇四段 buffer（顶点池/簇表/Tris/Remap），内容 = 装配层
	 *    wireMeshletBindings 写入的 Runtime 段槽（与主 pass 的 meshlet 条目**同一批槽号**）。
	 *  · 🔴 **不传 binding 21**（`clusterVisible`）：本管线不声明它（阴影段本批不做逐簇剔除）
	 *    ⟹ 批 M 后即使条目侧传了也不会烘（没声明）；而「声明了未 mapping」仍是 VVL 错误
	 *    ⟹ 将来 shader 若声明它又漏传就是 VVL 错误——两侧同向（都不带 21）是当前形态的约束。
	 *  · 不传 env、不传 6/7/8/12/13/15/16：两个 shader 文件都不声明它们（`textured = false`；
	 *    批 M 后传了也不烘，但「不传」让槽号来源不参与账目）。
	 *
	 * 幂等：同名条目（"shadow_meshlet"）命中直接返回既有下标（同 addLightEntry 的写法）——
	 * 装配层逐 primitive 调用它，去重住在本函数。
	 * @param clusterSlots 4 个簇 buffer 描述符**堆槽号**（vertexPool/clusters/tris/remap 序 =
	 *        binding 17-20 升序；🔴 传的是槽号不是 binding 号，同 addMeshletEntry）
	 * @return 条目下标（重复调用返回同一个下标）；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addShadowMeshletEntry(std::array<uint32_t, 4> clusterSlots);

	/** 簇路径阴影条目写回资产记录（★18-B1，与 bindShadowToAsset 同节奏）。
	 * @param assetId mesh 资产记录 id
	 * @param entryIdx addShadowMeshletEntry 返回的条目下标
	 */
	void bindShadowMeshletToAsset(uint32_t assetId, uint32_t entryIdx);

	/**
	 * ★M-1b（docs/mdi_plan.md §19.2 D2 / §19.5）：阴影段**真 MDI** 管线条目
	 * （spec = "shadow_meshlet_mdi"：shadow_meshlet.mesh_MDI_SHADOW.spv + **复用**
	 * shadow.frag.spv）。与 addShadowMeshletEntry 的全部差别 = mesh SPV 换变体 +
	 * 多烘一枚 binding 34（行表），12B push / argsSize / scene data 面**一字节不动**
	 * （§19.5 表末「push 尺寸是条目属性」那行：word0 语义切行基址，尺寸不变）。
	 *
	 * 🔴 **声明与 mapping 同向**（§19.5）：MDI 变体 SPV 声明 binding 34 ⟹ 本条目**必须**烘
	 * 22（缺 mapping = VVL 错误）；旧 "shadow_meshlet" 条目不声明也不烘 22（两侧同向）。
	 * 🔴 **纯追加**：本条目只能排在 addShadowMeshletEntry（474）之后（§19.7 前置 1：插到
	 * 之前 = 旧资产字段指向的条目变掉，「门关用的还是今天那份 SPV」静默破）。调用侧的时序
	 * 契约见 main.cppm `wireMeshletPostRegistration`（烘焙在行表载体**建成之后**——argSlot
	 * 此刻才是真值，别拿启动期算不出来的东西凑槽号）。
	 * 幂等：同名条目（"shadow_meshlet_mdi"）命中直接返回既有下标（旧条目同法）。
	 * @param clusterSlots 4 个簇 buffer 堆槽号（binding 17-20，与旧条目同一批，口径同上）
	 * @param argsSlot 行表 heap 槽号（binding 34 = MeshletShadowArgsService::argSlot()；定案号 22
	 * 被 sceneHeader 占用，见 shadow_meshlet.mesh.slang 的 ⚠ 注）
	 * @param directEmu 债-140 §27 直派模拟（gfx1151 workaround，上游 Mesa#16670）：true = task 选
	 * MDI_DIRECT 变体 + 条目 `directTaskDispatch` 置位（执行器发直派替代间接命令）。
	 * 判据与语义等价实证 → git:docs/债140_跨驱动与上游取证.md §26/§27。与 shader_selfcheck 同开时
	 * 自证失效（调用侧出声）。
	 * @return 条目下标（重复调用返回同一个下标）；规格缺失抛 runtime_error
	 */
	[[nodiscard]] uint32_t addShadowMeshletMdiEntry(std::array<uint32_t, 4> clusterSlots,
		uint32_t argsSlot, bool directEmu);

	/** 真 MDI 阴影条目写回资产记录（★M-1b，与 bindShadowMeshletToAsset 同节奏）。
	 * @param assetId mesh 资产记录 id
	 * @param entryIdx addShadowMeshletMdiEntry 返回的条目下标
	 */
	void bindShadowMeshletMdiToAsset(uint32_t assetId, uint32_t entryIdx);

	/**
	 * 条目下标写回资产记录（启动期一次，调用点 = main 在 addModelEntry 后）。
	 * @param assetId mesh 资产 id
	 * @param entryIndex 管线条目下标
	 */
	void bindToAsset(uint32_t assetId, uint32_t entryIndex) {
		assets.setPipelineIndex(assetId, entryIndex);
	}
	/**
	 * 条目名 → 下标写回资产记录（启动期一次；条目缺失 = 配置/构建不一致，直接 throw）。
	 * @param name 条目名（见 PipelineEntry.name 规则）
	 * @param assetId mesh 资产 id
	 */
	void bindPipelineToAsset(const char* name, uint32_t assetId);

   private:
	/**
	 * 把 scene data 各**子范围**载体槽号一次填进 PipelineBindings（UBO 子范围 = 迁移批
	 * 1/2/3/S-1/S-2/S-3/S-4/S-5，逐对象表 SSBO 子范围 = 批 T1）。🔴 binding 号与字段的一一对应
	 * 以**本函数体为唯一真相源**，本文不抄表（抄一次漂一次，S-1 起每批都在加行）。	 *
	 * 15 处条目装配点（:impl 8 + :fullscreen 7）同一段赋值，抽成一处：这些 binding **恒带上、
	 * 不在 C++ 侧登记谁用**，SPV 没声明的那条由批 M 的声明过滤自动裁掉（§9.3/§9.7）——
	 * 「谁用哪张表」的唯一判据是 SPV 声明，C++ 侧再抄一份就是双源。
	 * 🔴 批 N+1 起 scene data **没有全区 binding 3 了**（`ByteAddressBuffer sceneData` 声明已删，
	 * 护栏 = check_shader_deps.py R6）⟹ 本函数就是 scene data 下发面的**全部**。
	 * @param b 待填的 mapping 烘焙参数（只写本函数体内出现的那些字段，其余不动）
	 */
	void fillSceneRegionSlots(Knodax::PipelineBindings& b);

	/**
	 * light 条目的 env cubemap / sky sampler 两枚 binding（9/10）。缝 = 回落策略：
	 * env 已上传就烘真槽，未上传烘 0（shader 端 mipRange=0 不采样）。这段 if/else
	 * 从 addLightEntry 抽出，只为把「规格选择 + 二十余枚 binding」那条超长函数按职责分开。
	 * @param b 待追加的 mapping（只写 9/10 两条）
	 */
	void appendLightEnvBindings(Knodax::PipelineBindings& b) const;

	/**
	 * 把 RTGI **表面探针消费端**（阶段 3）的四枚 storage-buffer 堆槽（binding 48..51：
	 * 探针记录 / 哈希格扁平表 / 格参数 / 回退计数）一次追加进 PipelineBindings。
	 * 🔴 **addLightEntry 与 addModelEntry 必须成对调用**（transparent 条目 = addModelEntry 路）：
	 * `rtgi.slang` 无条件声明这四条，两个条目吃同一组堆槽（binding 36..45 同先例）——只在
	 * 一处加 = 另一处「SPV 声明了未绑」当场 VVL。门关 = fallback 零 buffer + shader 运行时
	 * 分支不读（不看门、不看 SPV 声明，批 M 过滤不声明的变体，理由同 binding 12/13）。
	 * @param b   待填的 mapping 烘焙参数（extra 追加 4 条）
	 * @param who 条目名（抛错消息定位用："light entry" / "model entry"）
	 */
	void appendRtgiSurfaceSlots(Knodax::PipelineBindings& b, const char* who);

	/**
	 * 把自发光烘焙探针场（binding 64..72）的 9 枚 3D 纹理槽追加进 PipelineBindings。
	 * 与 appendRtgiSurfaceSlots 同一条「light / model 两条目成对追加」纪律；门关也绑 1×1×1
	 * 占位（shader 按 `reservedGi0.x = 0` 不采样）。
	 */
	void appendRtgiEmissiveSlots(Knodax::PipelineBindings& b, const char* who);

	/**
	 * C3d：统一场景辐亮度场镜面层（binding 75 atlas0 / 76 sampler offset / 77 header /
	 * 78 probes / 79 fallback counter / 80 atlas1）一次追加进 PipelineBindings。
	 * light / model / ssr_trace 三条条目全部调用（pbr 经 specular_field import 无条件声明
	 * 这六条；声明了就必须有 mapping，批 M 过滤不声明的变体）。槽号来自
	 * `Resources::ensureSceneRadianceFieldSlots`（幂等，先于条目烘焙占位）。
	 */
	void appendSceneFieldSlots(Knodax::PipelineBindings& b, const char* who);

	/**
	 * 静态点光八面体阴影图集三枚槽（binding 82 atlas / 83 sampler offset / 84 meta）追加进
	 * PipelineBindings。pbr 经 import static_point_shadow 无条件声明它们；声明了就必须有
	 * mapping（批 M 过滤不声明的变体）。槽号来自 `Resources::ensureStaticPointShadowFallback`
	 * （幂等，须先于条目烘焙占位）。@param b 待填 mapping @param who 条目名（抛错定位）
	 */
	void appendStaticPointShadowSlots(Knodax::PipelineBindings& b, const char* who);

	/**
	 * I2 Phase 3a：evssm/hybrid 档下给一条阴影条目惰性建**点光 face 克隆**（同 bindings /
	 * argsSize，只换 mesh SPV）。已有映射直接返回；`off`/`rt`/`rt_ssp` 不建（零额外条目）。
	 * 判据 = `activeShadowFormPlan().pointShadows`，与图/装配同源（本函数不重述配置）。
	 * @param shadowEntry 原条目下标
	 * @param pointSpecName 点光 face 规格名（shadow_point / shadow_point_mask）
	 * @param baseName 原条目名（克隆名 = baseName + ".point"）
	 * @param bindings 原条目的烘焙参数（逐字段复制）
	 * @param argsSize 原条目的 push 元数据（与原始条目同值）
	 * @return 克隆条目下标；不建 = nullopt
	 */
	std::optional<uint32_t> addPointFaceShadowClone(uint32_t shadowEntry,
		const char* pointSpecName, std::string_view baseName,
		const Knodax::PipelineBindings& bindings, uint32_t argsSize);

	/**
	 * 把一条 pipeline 规格对应的 mesh/fragment SPV 载入 ShaderEffect（SPV 路径来自 SceneConfig）。
	 * @param spec 管线规格（meshSpv / fragSpv 相对路径）
	 * @return 填好两阶段 SPV 的 ShaderEffect；任一路径加载失败抛 runtime_error（Error::describe）
	 */
	static Knodax::ShaderEffect loadShaderEffect(const Knodax::PipelineSpec& spec);

	/**
	 * 按名查找 pipeline 规格 + **当前档**软阴影变体替换（批 11.5/11.6，唯一入口 = 本函数，
	 * findSpecBase 为回落体）。显式档由 `shadowVariantSpecFor` 承担，二者共用同一份显式逻辑，
	 * 避免「当前档」与「变体档」两套真相源。
	 * @param name 规格名
	 * @return 规格 const 指针（pipelines 表命中或默认回落，可能已换变体）；未知名 = nullptr
	 */
	const Knodax::PipelineSpec* findSpec(const char* name) const {
		return softShadowVariantSpec(findSpecBase(name));
	}

	/**
	 * 软阴影变体 spec 查表/建表：显式档入口（S4.5a-2；实现在 impl unit）。
	 * 只对 light.frag 一族消费者加后缀（含 `light.frag_IZB_CONSUME`）；depth-only
	 * shadow.frag 等消费者原样透传。缓存键 = fragSpv + suffix，pcss/evssm 不会互相覆盖。
	 * @param base findSpecBase 结果（可空）
	 * @param mode 显式软影档（none/csm 无后缀 = base）
	 * @return base 或带后缀的缓存 spec
	 */
	const Knodax::PipelineSpec* shadowVariantSpecFor(const Knodax::PipelineSpec* base,
		ShadowMode mode) const;

	/**
	 * 当前档入口：把解析出的档（`resolvedShadowMode`，未设时回落 cfg.mode）喂给
	 * `shadowVariantSpecFor`。旧调用点（findSpec / 非 S4.5 变体）逐位不变。
	 * @param base findSpecBase 结果（可空）
	 */
	const Knodax::PipelineSpec* softShadowVariantSpec(const Knodax::PipelineSpec* base) const;

	/** 回落查表体（批 11.5 起为 findSpec 的内部底座：scene.lua pipelines 命中或默认回落词表
	 *  / light×2 / 尾部 kTailSpecs
	 *  （tonemap/shadow/shadow_meshlet/izb_mask/ao/rtao/taa/velocity/ao_apply/ssr_trace/ssr/
	 *  contact_shadow）；
	 *  不含 PCSS 变体替换。forward 规格与 skybox 的回落条目已随刀②.2 删除）。 */
	const Knodax::PipelineSpec* findSpecBase(const char* name) const {
		// HDR/scRGB：tonemap 换 `TonemapScRgb` 泛型特化（203/80 输出刻度）。放在 styles 之前：
		// 这是输出变换的正确性项，不允许自定义图把 tonemap 覆盖回 SDR 刻度（静默发灰）。
		// P1-F1：曲线档同样是**正确性/外观项**，与 scRGB 刻度同一优先级——filmic 档时连
		// styles 也不许把它覆盖回 ACES（配置写了 filmic、画出来是 ACES = 无声的假绿）。
		if (std::string_view(name) == "tonemap") {
			const bool filmic = tonemapCurve == TonemapCurve::filmic;
			if (hdrScRgb)
				return filmic ? &tonemapFilmicHdrSpec : &tonemapHdrSpec;
			if (filmic)
				return &tonemapFilmicSpec;
		}
		auto it = styles.find(name);
		if (it != styles.end())
			return &it->second;
		// forward 规格回落链（model/model_pbr/model_phong/model_pbr_ibl/skybox）已随刀②.2
		// 删除（git:docs/archive/图变体收敛_plan.md §5）；cube 那条随内建几何一并删除。
		// 模型 frag 的**硬编码回落表已删**（材质接线收敛 2.2）：规格的唯一真相源 =
		// `configs/material_wiring.lua` 的 specs 段，工厂路径经 loadSceneConfig 的同目录覆盖、
		// qa/合成/测试路径经 defaultSceneConfig() 的 3 条默认 pipelines 进入本函数上方的
		// `styles.find(name)`——所有生产路径都拿得到所需规格，不再需要第三份硬编码副本。
		// 数据档的结构校验在装载器（material_wiring），不是编译期表长。
		if (const Knodax::PipelineSpec* light = Knodax::findLightSpec(name))
			return light;
		// 尾部词表（tonemap/shadow/izb_mask/ao/taa）：批 12.6 起表驱动查表——旧 if 链
		// 每加一词控制复杂度 +1（taa 加进来正撞 16>15 红线），表长不受此税。
		// ★M-1b 追加 shadow_meshlet_mdi：表长 10 → **11**（改表忘改长度 = 编译期直接红，
		// brace-init 元素数与 std::array<N> 不符，编译器替我们盯着）。
		// 债-140 §27 追加 shadow_meshlet_mdi_direct：表长 12 → **13**。
		// ao / rtao（两条互斥的 AO 通道，2026-11-06 双通道重构）：表长 14 → **15**（同一条编译期
		// 护栏：改表忘改长度 = brace-init 元素数与 std::array<N> 不符，直接编不过）。
		// contact_shadow（债-178 接触阴影，2026-11-07）：表长 15 → **17**（同上）。**两档各一条**
		// spec（`_ss` / `_rt`），共用条目名 "contact_shadow"——加第二条时表长 +1，别以为改过了。
		// point_shadow（前向点光硬阴影，2026-11-21）：表长 17 → **18**（同上，纯追加，不改既有行）。
		// D 批（债-35 ②）velocity_skinned（表长 18 → **19**，纯追加不动既有行 ⟹ 门关选的还是
		// 今天那份 SPV / 那条条目，出厂锚逐位不变）：独立 mesh + frag，不是 model.mesh 的变体。
		// I2 Phase 2 point_shadow_policy（表长 19 → **20**，纯追加不动既有行）：点光策略变体
		// （`point_shadows = "rt_ssp"/"evssm"/"hybrid"` 由 addPointShadowEntry 按形态决策表选它；
		// 旧 "off"/"rt" 仍选上面那条原版 SPV ⟹ 逐位锚不变）。
		// I2 Phase 3a（表长 20 → **22**，纯追加不动既有行）：点光 EVSSM 的 face 深度变体。
		// 与 "shadow"/"shadow_mask" 共用同一 pass 与条目族，只换 mesh SPV（SHADOW_POINT_FACE）；
		// 由 addShadowEntry / addShadowMaskEntry 在 evssm/hybrid 档下惰性克隆（同 bindings），
		// 旧档不建 ⟹ 零额外条目 / 零额外管线。
		// docs/ssgi_gtao_plan.md 阶段 2：GTAO 联合双边上采样条目（表长 22 → **23**，纯追加
		// 不动既有行 ⟹ 门关选的还是今天那份 SPV / 那条条目）。spec 名 = 条目名 = state 名
		// = "gtao_upsample"，mesh 复用全屏大三角，只换 frag。
		// docs/ssgi_gtao_plan.md 阶段 3：SSGI 联合双边上采样 + 预乘加色 apply 条目（表长
		// 23 → **24**，纯追加不动既有行 ⟹ 门关选的还是今天那份 SPV / 那条条目）。spec 名 =
		// 条目名 = state 名 = "ssgi_apply"，mesh 复用全屏大三角，只换 frag。
		static const std::array<Knodax::PipelineSpec, 24> kTailSpecs{{
			{"tonemap", "generated_shaders/light.mesh.spv",
				"generated_shaders/tonemap.frag.spv"},  // mesh 复用全屏大三角（Phase 8 ①）
			{"shadow", "generated_shaders/shadow.mesh.spv", "generated_shaders/shadow.frag.spv"},
			// 2026-11-01：MASK cutout 的同一 pass（frag 采 baseColor 的 alpha 后 discard）。
			// 表尾纯追加：上面那条一字未动 ⟹ 非 MASK 图元仍选原版 SPV（交付图逐位）。
			{"shadow_mask", "generated_shaders/shadow.mesh_SHADOW_ALPHA_TEST.spv",
				"generated_shaders/shadow.frag_SHADOW_ALPHA_TEST.spv"},
			// 簇化轴 ★18-B1：阴影段簇路径（§18.5）。mesh 换 shadow_meshlet.mesh（读簇 buffer
			// @17-20 + 12B push），frag **复用** shadow.frag.spv（输出接口同为 ShadowVertexOutput
			// = 只一个 SV_Position，两 mesh 的 frag 侧完全等价）。
			{"shadow_meshlet", "generated_shaders/shadow_meshlet.mesh.spv",
				"generated_shaders/shadow.frag.spv"},
			// ★M-1b（docs/mdi_plan.md §19.2 D2）：真 MDI 变体 = frag 复用 shadow.frag.spv、
			// mesh 换 shadow_meshlet.mesh_MDI_SHADOW.spv（push word0 = rowBase + binding 34
			// 读 24B 行表）。🔴 **表尾纯追加**（同上方 shadow_meshlet 当年的加法）：旧
			// "shadow_meshlet" 规格一字未动 = 门关/出厂选的还是今天那份 SPV、那条条目。
			// ★M-3T-a（docs/mdi_plan.md §19.16）：第四元素 = taskSpv。本条目的 mesh 变体**不再
			// 声明** `SV_DrawIndex`（§19.9 实测它在 mesh 入口毒化 gfx1151 后续 mesh draw），行号与
			// 派发序号由这枚 task 经 payload 转交 ⟹ 挂 task 是这条条目的**正确性前提**，不是可选项。
			{"shadow_meshlet_mdi", "generated_shaders/shadow_meshlet.mesh_MDI_SHADOW.spv",
				"generated_shaders/shadow.frag.spv",
				"generated_shaders/shadow_meshlet.task.spv"},
			// 债-140 **A2 着色器自证**变体（门 `diagnostics.shader_selfcheck`）：frag 与上面
			// 那条**逐字相同**，task 与 mesh 各换成自证变体 SPV。
			// 🔴 mesh 也必须换：上一批的摄像头只装在 task（链的**首端**），而故障发生在链的
			//    **末端**（mesh 拿 range/clusterStart/条目内段偏移去解引用）⟹ 只换 task 等于
			//    装了个看不见案发现场的摄像头。本批起两 stage 同时带自证。
			// 🔴 为什么另开一条 spec 而不是改上面那条：门关必须选今天那份原版 SPV（实测原版
			//    与自证变体逐字节不同的唯一原因就是那份 #ifdef 代码），而 spec 是静态默认表——
			//    改表就等于把出厂形态换掉了。选哪条由 `addShadowMeshletMdiEntry` 按门决定。
			{"shadow_meshlet_mdi_selfcheck",
				"generated_shaders/shadow_meshlet.mesh_MDI_SHADOW_SHADOW_SELFCHECK.spv",
				"generated_shaders/shadow.frag.spv",
				"generated_shaders/shadow_meshlet.task_SHADOW_SELFCHECK.spv"},
			// 债-140 §26/§27 **直派模拟**变体（门 `meshlet.mdi_shadow_direct`，gfx1151 workaround，
			// 上游 Mesa#16670）：mesh SPV 与 MDI 变体**逐字节同一份**，只换 task（SV_GroupID 行号 +
			// gcX 早退）；执行器按条目 `directTaskDispatch` 位发 vkCmdDrawMeshTasksEXT 替代间接命令。
			// 语义等价实证 = §26.2（400 帧截图 sha256 逐位相同）+ 本批判据复跑。
			{"shadow_meshlet_mdi_direct", "generated_shaders/shadow_meshlet.mesh_MDI_SHADOW.spv",
				"generated_shaders/shadow.frag.spv",
				"generated_shaders/shadow_meshlet.task_MDI_DIRECT.spv"},
			{"izb_mask", "generated_shaders/izb_mask.mesh.spv",
				"generated_shaders/izb_mask.frag.spv"},
			// 2026-11-06 AO 双通道重构：RTAO 是 AO 单生产者槽的 ray 档（pass state / 条目名 /
			// SPV / 施加点四者同生同死；gtao 档见下面 `gtao_upsample`）。旧的 SSAO `ao` spec
			// 已随「砍旧退化链」删除。🔴 **spec 名 =
			// 条目名 = state 名 = "rtao"**，mesh 复用全屏大三角，只换 frag。
			{"rtao", "generated_shaders/light.mesh.spv",
				"generated_shaders/rtao.frag.spv"},
			// GTAO 全分辨率联合双边上采样（与 rtao 互斥的 AO 生产者、与 ao 同出口附件）：
			// spec 名 = 条目名 = state 名 = "gtao_upsample"，复用全屏大三角，只换 frag。
			{"gtao_upsample", "generated_shaders/light.mesh.spv",
				"generated_shaders/gtao_upsample.frag.spv"},
			// SSGI 全分辨率联合双边上采样 + 预乘加色合入 scene_hdr（`gi.ssgi` 的第二条
			// pass）：spec 名 = 条目名 = state 名 = "ssgi_apply"，复用全屏大三角，只换 frag。
			{"ssgi_apply", "generated_shaders/light.mesh.spv",
				"generated_shaders/ssgi_apply.frag.spv"},
			// 债-178 接触阴影（门 configs/shadow.lua 顶层 `contact_shadow`，**三档** off/ss/rt，
			// 默认 off）：施加点 = `light.frag` 的**直接光**阴影因子（两条 AO 通道都碰不到那一项，
			// 裁决 → docs/rtgi_plan.md §4.3）。与 rtao 同一条「另开一条 spec 而不是改既有那条」
			// 的理由：门关必须选今天那份原版 `light.frag.spv`（出厂截图锚的构造性保证），
			// 而 spec 是静态默认表——改表就等于把出厂形态换掉了。
			// 🔴 **两条 spec = 同一个门的两个档**（遮挡来源不同：屏幕空间深度步进 / TLAS 短射线），
			// 共用同一条 pass（state = "contact_shadow"）与同一张附件，只在装配期选一份 SPV
			// （`addContactShadowEntry(mode, …)`）。所以 spec 名带档后缀、**条目名不带**：
			// 执行器按 state 查固定全屏条目，条目名必须恒等于 state 名 "contact_shadow"。
			{"contact_shadow_ss", "generated_shaders/light.mesh.spv",
				"generated_shaders/contact_shadow_ss.frag.spv"},
			{"contact_shadow_rt", "generated_shaders/light.mesh.spv",
				"generated_shaders/contact_shadow_rt.frag.spv"},
			// 前向点光硬阴影（门 configs/shadow.lua 顶层 `point_shadows`，两档 off/rt，出厂 rt）：
			// 门关图里没有这条 pass、header pointShadowWords=0 精确旁路；"point_shadow" spec 是
			// 门开用的那一份（mesh 复用 light.mesh.spv 全屏大三角，只换 point_shadow.frag.spv）。
			{"point_shadow", "generated_shaders/light.mesh.spv",
				"generated_shaders/point_shadow.frag.spv"},
			{"taa", "generated_shaders/light.mesh.spv",
				"generated_shaders/taa.frag.spv"},  // mesh 复用全屏大三角（同 tonemap/ao）
			{"velocity", "generated_shaders/light.mesh.spv",
				"generated_shaders/velocity.frag.spv"},  // 批 14.4：速度场（同 ao/taa 复用大三角）
			{"ao_apply", "generated_shaders/light.mesh.spv",
				"generated_shaders/ao_apply.frag.spv"},  // 批 14.5：AO 施加（同复用大三角）
			{"ssr_trace", "generated_shaders/light.mesh.spv",
				"generated_shaders/ssr_trace.frag.spv"},  // 批 15.3-B：SSR march（同复用大三角）
			{"ssr", "generated_shaders/light.mesh.spv",
				"generated_shaders/ssr_apply.frag.spv"},  // 批 15.3-B：SSR 模糊+合成（同复用大三角）
			{"velocity_skinned", "generated_shaders/velocity_skinned.mesh.spv",
				"generated_shaders/velocity_skinned.frag.spv"},  // D 批：蒙皮速度 prepass（独立入口）
			// I2 Phase 2：点光策略变体（rt_ssp/evssm/hybrid）。与上面 "point_shadow" 共用
			// light.mesh 全屏大三角与条目名（state 恒 "point_shadow"），只换 frag。
			{"point_shadow_policy", "generated_shaders/light.mesh.spv",
				"generated_shaders/point_shadow.frag_POINT_SHADOW_POLICY.spv"},
			// I2 Phase 3a：点光 EVSSM 的 face 深度变体（mesh 换 SHADOW_POINT_FACE，frag 同原版）。
			// 条目由 addShadowEntry 惰性克隆，不单独占用阴影条目名。
			{"shadow_point", "generated_shaders/shadow.mesh_SHADOW_POINT_FACE.spv",
				"generated_shaders/shadow.frag.spv"},
			// MASK cutout 的点光 face 变体：mesh 双定义（面矩阵 + alpha test），frag 同 MASK。
			{"shadow_point_mask",
				"generated_shaders/shadow.mesh_SHADOW_POINT_FACE_SHADOW_ALPHA_TEST.spv",
				"generated_shaders/shadow.frag_SHADOW_ALPHA_TEST.spv"},
		}};
		for (const auto& s : kTailSpecs)
			if (std::strcmp(s.name.c_str(), name) == 0)
				return &s;
		return nullptr;
	}

	Knodax::DeviceContext& device;  // 设备层引用（RenderPipeline 创建）
	Knodax::Resources& res;         // 资源层引用（heap / sampler 槽 / env 烘焙）
	Knodax::SceneDataService& sceneData;  // scene data 服务引用（各子范围槽烘焙；架构债务续账步骤 1）
	Knodax::Environment& env;  // 环境服务引用（env 槽 + sky sampler binding 4/5 烘焙；架构债务续账步骤 3）
	Knodax::AssetTable& assets;  // 资产表引用（bindPipelineToAsset 回写；F 拆出）
	// HDR/scRGB 输出：tonemap 换成 `TonemapScRgb` 泛型特化（ACES 后乘 203/80）。SDR 路径
	// 仍走原版 `tonemap.frag.spv` ⟹ 出厂逐位锚不受影响。
	bool hdrScRgb;
	// P1-F1 tonemap 曲线档（configs/runtime.lua `tonemap.curve`）：aces = 原版 SPV；
	// filmic = 自有 filmic 特化。默认 aces ⟹ findSpecBase 选回原条目，出厂逐位不变。
	TonemapCurve tonemapCurve;
	Knodax::PipelineSpec tonemapHdrSpec;
	Knodax::PipelineSpec tonemapFilmicSpec;     // SDR 刻度 × filmic 曲线
	Knodax::PipelineSpec tonemapFilmicHdrSpec;  // scRGB 刻度 × filmic 曲线
	std::map<std::string, Knodax::PipelineSpec> styles;          // 规格名 → SPV 规格（scene.lua pipelines 表；成员名沿用历史）
	std::map<std::string, uint32_t> indexByName;              // 条目名 → 下标（启动期 name 解析）
	std::map<std::tuple<std::string, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, uint32_t> modelEntryBySlot;  // 模型条目去重表：(规格名, 顶点 slot, base 纹理 slot, normal slot, orm slot, emissive slot, sampler slot) → 下标。sampler 进键 = 同纹理集但 wrap 不同的条目不能复用（binding 2 烘的是 sampler 偏移）
	// 簇路径叠加条目去重表（★1-a1ii-α）：(规格名, base/normal/orm/emissive 纹理 slot,
	// sampler slot, variant) → 下标。**无顶点 slot**（全局一份顶点池，§10.2）；variant 进键 =
	// 三个 SPV 变体（base/debug/tint）结构上不可能共用条目；sampler 进键 = 与本体条目同一理由。
	std::map<std::tuple<std::string, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
		MeshletMeshVariant>, uint32_t>
		meshletEntryByKey;
	// 阴影条目去重表：唯一变量 = vertexSlot（见 addShadowEntry 注释）
	std::map<uint32_t, uint32_t> shadowEntryBySlot;
	// MASK cutout 阴影条目去重表：(vertexSlot, baseColor 纹理 slot) → 下标
	std::map<std::pair<uint32_t, uint32_t>, uint32_t> shadowMaskEntryByKey;
	// 批 11.3-1d：IZB mask 条目表（vertexSlot → 条目下标；izbMaskEntryFor 消费）
	std::map<uint32_t, uint32_t> izbMaskEntryBySlot;
	// I2 Phase 3a：阴影条目 → 点光 face 克隆条目（evssm/hybrid 档，addPointFaceShadowClone
	// 惰性填；pointFaceEntryFor 只读）。off/rt/rt_ssp = 空表（零克隆零额外管线）。
	std::map<uint32_t, uint32_t> pointFaceEntryByShadowEntry;
	bool pointFaceCloneLogged = false;  // 克隆生效的 debug 日志只打一次
	std::vector<PipelineEntry> entries;                       // 管线表（下标 = 绘制契约）
	std::vector<std::string> fullscreenStates;                // S4.5：本表建过的 fullscreen state 名（含变体）
	// 克隆反查表（批 10.5 picking / 10.7 highlight，addCloneEntries 填）：第一维 =
	// ClonePurpose，第二维 = 原条目下标 → 克隆条目下标。kNoClone = 该条目无此用途克隆；
	// 调用时刻之后新增条目不在表内（天然 nullopt）
	static constexpr uint32_t kNoClone = 0xFFFFFFFFu;
	std::vector<std::vector<uint32_t>> cloneRemap;
};

}  // namespace Knodax
