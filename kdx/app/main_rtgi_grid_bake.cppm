module;
module main:rtgi_grid_bake;
import kdxentt;
import kdxglm;
import kdxfmt;
import :contract_assets;
import :contract_rtgi;

/**
 * main 的 **RTGI 网格烘焙驱动分区**（方案 A 自 `main:rtgi_boot` 拆出）。
 *
 * ## 这条缝按什么切
 * 同 `main:rtgi_emissive` 当年的拆法（「生命周期阶段 = 门开时驱动某一个 RTGI 模块」）：
 * 本分区答「`RtgiBakeInput` 怎么从 registry/资产表/配置成形、自发光采样与回调怎么注入、
 * 烘焙/Specular 阶段怎么依次调用」，`main:rtgi_boot` 仍答「TLAS 之后各 RTGI 模块的固定时序
 * 与 fail-fast」。直接触发条件 = 方案 A 在网格烘焙输入里加自发光样本 + 回调后
 * `main:rtgi_boot` 实测 530/500 代码行，按项目硬规矩按职责拆出该模块驱动并把导入面收窄
 * （不压行数、不挪进职责不符的模块）。`gridParamsFrom` 同刀搬到 `main:rtgi`（两处共用）。
 *
 * 本分区只被 `main:rtgi_boot` 的 `runRtgiStartupPasses` 调用（经 main 接口声明的
 * `runRtgiGridBake`），不持有任何跨帧资源。
 */
import :rtgi;  // collectRtgiInstance* / collectRtgiEmissiveSamples / gridParamsFrom / rtgiWetBakeParamsOf
import kdxstd;
import scene_context;  // MeshRef / MaterialRef / Transform / Camera / SceneEnv / RtgiGridTuning
import asset_table;    // MaterialAsset::baseColor
import rt_assembly;    // RtAssembly / tlasDeviceAddress / tlasWorldMatrices
import rtgi_bake;      // RtgiBake / RtgiBakeInput / RtgiGridParams / resolveBakeAmbient
import rtgi_emissive_bake;  // 方案 A：自发光场前置并入 F0 的回调里跑 RtgiEmissiveBake
import rtgi_specular_bake;  // C2c：镜面探针 atlas 烘焙（复用同一 RtgiBakeInput 快照）
import camera;         // Camera::farPlane（已由调用方传入；仅类型/字段同源注释）
import render_list;    // fillLightData（Light → GpuLight 的唯一换算点，逐帧前向同一份）
import light_predicates;  // hitDirectLightsEmptyOf（restir_init 无直接光特化变体的启动期判定）
import frame_draw_list;  // FrameDrawList（fillLightData 的出参载体；只取灯数组那几格）
import runtime_config;
import vkerror;        // Error::describe（装配失败的 fail-fast 消息）
import kdxlogger;

namespace Knodax {

namespace {

/**
 * 缓存命中后按需重装**独立自发光场**（binding 64..72）——方案 A 外景实时档的冷热一致性。
 *
 * 冷烘路径的自发光场随 F0 由 `emissiveCellBake` 回调烘焙；缓存命中跳过回调（磁盘条目已含
 * 并入后的漫反射体场），但外景实时档主表面仍采样独立自发光场 ⟹ 这里补跑一次
 * `RtgiEmissiveBake`（约 1ms）。判定条件单点 = `needStandaloneEmissiveOnCacheHit`；
 * 室内档（`emissiveFixtureLights=true` ⟹ `reservedGi0.y=1`）与纯烘焙档零开销早退。
 * 抽成独立函数（不是压行数）：让 `runRtgiGridBake` 保持「成形输入 → 调烘焙」的骨架，
 * 这条缓存收尾的失效形态（漏重装 → 冷热画面不一致）与输入成形不重叠。
 */
void reinstallStandaloneEmissiveOnCacheHit(Knodax::DeviceContext& vkDevice,
	Knodax::Resources& vkResources, const RtAssembly& rtAssembly, const RuntimeConfig& runtime,
	const RtgiBakeInput& input, bool cacheHit, bool emissiveFixtureLights) {
	if (!needStandaloneEmissiveOnCacheHit(cacheHit, runtime.rtgiRealtime, emissiveFixtureLights,
			runtime.rtgiEmissiveBake, !input.emissiveSamples.empty()))
		return;
	RtgiEmissiveBake standaloneBake(vkDevice, vkResources);
	const RtgiEmissiveBakeInput emInput{
		.tlasAddress = rtAssembly.tlasDeviceAddress(),
		.tlasSize = rtAssembly.tlasSize(),
		.emitters = input.emissiveSamples,
		.params = input.params,
		.scale = runtime.rtgiEmissiveScale,
		.range = runtime.rtgiEmissiveRange,
	};
	if (auto ran = standaloneBake.run(emInput); !ran)
		throw std::runtime_error(fmt::format(
			"rtgi: 缓存命中后重装独立自发光场失败：{}", ran.error().describe()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: 缓存命中，外景实时档重装独立自发光场（{} 枚发射样本 → binding 64..72）",
			input.emissiveSamples.size());
}

}  // namespace

/**
 * RTGI 批 2 刀 5：门开时跑一次启动期 SH9 探针网格烘焙（契约见 main.cppm 声明处；
 * brief → `git:docs/rtgi批2_场景TLAS.md` §1.11）。
 *
 * 颜色表按 **objectSlot 稠密排布**（决定 A 的兑现点，同 TLAS 实例数组）：扫
 * `view<MeshRef, MaterialRef>`，每枚实体把 `AssetTable::getMaterial(...).baseColor` 的
 * **线性域 rgb** 写进 `colors[objectSlot]`。两条自洽守卫（坏形态都在装配层这一跳发生，
 * shader 与闭式侧都看不见）：① 同一 slot 被两枚实体领 = 排布坏了（`NextObjectSlot` 单调
 * 领取的契约被破坏）；② 有 slot 没填到颜色 = TLAS 实例数组与 registry 视图不同序。
 * 🔴 baseColor 不许在这里做任何色彩空间换算——线性域是 glTF 契约（loader 原样透传），
 * 闭式侧从数据档读的也是线性域，两侧同域才谈得上对拍（决定 C）。
 */

bool runRtgiGridBake(RtgiBake& bake, Knodax::DeviceContext& vkDevice, Knodax::Resources& vkResources,
	std::optional<RtgiSpecularBake>& specularBake, const RtAssembly& rtAssembly, entt::registry& rg,
	AssetTable& assets, const UploadedAssets& uploaded, const RuntimeConfig& runtime,
	const std::string& skyHdr, float tMax) {
	const uint32_t instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size());
	// 方案 A：自发光场前置——构造烘焙输入前按面积采样一次发射面（门关 = 空表、零采集）。
	// 门开但无样本 = 只 WARN 不抛（场景可以没有自发光），且不点亮消费位（见启动流出参）。
	std::vector<RtgiEmissiveSample> emissiveSamples;
	if (runtime.rtgiEmissiveBake) {
		emissiveSamples = collectRtgiEmissiveSamples(rtAssembly, rg, assets, uploaded);
		if (emissiveSamples.empty() && KDXLogger::getInstance())
			KDXLogger::getInstance()->warn(
				"rtgi: rtgi.emissive_bake=true 但场景没有带 emissive 的图元样本"
				"——自发光探针场保持占位（不采样）");
	}
	const bool emissiveIncluded = runtime.rtgiEmissiveBake && !emissiveSamples.empty();
	std::vector<RtgiProbeGridColor> colors = collectRtgiInstanceMaterials(rtAssembly, rg, assets);
	// 🔴 债-169 的**显式声明**：静态派生材质表 r/g/b 只存 baseColorFactor（bistro 132 枚
	// 材质 factor 多为隐式纯白）；命中面真实 albedo = factor × baseColorTexture 由命中 shader
	// 在命中处采样后重派生（`rtgi_hit_material.slang`）。这里仍打印纯白 factor 实例数，
	// 让"factor-only 静态参考值"与画面对账；normal/顶点色/空间 wet 仍未接。
	if (auto* logger = KDXLogger::getInstance()) {
		const auto white = std::ranges::count_if(colors, [](const RtgiProbeGridColor& c) {
			return c.r >= 0.999f && c.g >= 0.999f && c.b >= 0.999f;
		});
		logger->info("rtgi: 命中面材质表 = 统一 MaterialLobes 静态派生（命中处采 baseColorTexture/ORM 后"
					 "重派生；含资产 wet_film；仍不含 normal/顶点色/空间 wet），baseColorFactor 纯白 {} / {} 个实例",
			white, colors.size());
	}
	// M1：命中处的几何访问表（与颜色表同序；长度校验在 RtgiBake::run）
	std::vector<RtgiInstanceGeometry> geoms
		= collectRtgiInstanceGeometries(rtAssembly, rg, assets, &uploaded);
	std::vector<RtgiInstanceMask> masks = collectRtgiInstanceMasks(rtAssembly, rg, assets);
	// M1b 自检输入（alpha 平面搬出资产表；自检 = 拿第二份数据复采每条被接受的命中）
	std::vector<RtgiMaskAlphaMap> alphaMaps = collectRtgiMaskAlphaMaps(assets, masks);
	// 命中面着色的光照快照：与逐帧前向**同一份**收集逻辑（`fillLightData` 是 Light → GpuLight
	// 的唯一换算点），在启动期取一次。为什么不能绑 scene data：它的逐帧内容由 renderListSystem
	// 在渲染循环里写，此刻还没发生过（绑 = 读全 0 = 静默把 GI 关掉）。取 `sceneData.light`
	// 而不是自己归一化主光 = 与运行期消费头区的那个值逐字段同源。
	// pointLightsViaDi = false：烘焙要**全部**灯（不按 DI 图事实分家，那是屏幕直出的路由）。
	FrameDrawList lightingScratch;
	fillLightData(rg, rg.ctx().get<Camera>().position, rtAssembly.rtOrigin(), lightingScratch,
		false);
	const float envIntensity = rg.ctx().get<SceneEnv>().intensity;  // 建天空表时乘一次（单一收敛点）
	// ambient 的施加条件统一走 `resolveBakeAmbient`（判据 = `pbr.shadeAmbient`：环境在场时
	// 整项不用，只有无环境回落分支才加）；与表面烘焙取 `SceneEnv.intensity` 同口径。
	const float envMipRange = rg.ctx().get<SceneEnv>().mipRange;
	// restir_init 无直接光特化变体的启动期判定：直接光灯数组全为空/灯具点光，且 VFX 关
	// （闪光灯会在运行期动态进入灯数组，开 VFX 时保守走完整版，避免漏算）。
	const bool restirHitDirectLightsEmpty
		= !runtime.vfx.enabled && hitDirectLightsEmptyOf(lightingScratch.sceneData.lightArray);
	// 🔴 指定初始化（债-118，同 runRtgiProbe 那条理由）
	const RtgiBakeInput input{
		.tlasAddress = rtAssembly.tlasDeviceAddress(),
		.tlasSize = rtAssembly.tlasSize(),
		// C2b：上一帧几何的两枚 TLAS 地址（ring 在 buildTlas 时建；dynamic_tlas=false = 0，
		// 烘焙会兜底指当前 TLAS）。这两枚地址启动期固定，DI temporal 只换 push 选中槽。
		.prevTlasAddress0 = rtAssembly.previousTlasDeviceAddress(0u),
		.prevTlasAddress1 = rtAssembly.previousTlasDeviceAddress(1u),
		.instanceCount = instanceCount,
		.instanceColors = std::move(colors),
		.instanceGeometries = std::move(geoms),
		// W-C4：TLAS 世界矩阵（RT 原点空间）入缓存键——位置/朝向/尺度变了必须重烘。
		.instanceTransforms = rtAssembly.tlasWorldMatrices(),
		.instanceMasks = std::move(masks),
		.maskAlphaMaps = std::move(alphaMaps),
		.debugEmitRgbCycle = runtime.rtgiGridDebugEmitRgbCycle,  // 验证通道，默认 false = 交付路径
		.params = gridParamsFrom(rg.ctx().get<RtgiGridTuning>(), runtime,
			rtAssembly.rtOrigin()),  // 债-164：AABB 住 RT 原点空间
		// 多弹射 Neumann 修正轮数（默认 0 = 现行单弹射烘焙逐位不变；上界由烘焙输入校验硬失败）。
		.fieldIterations = runtime.rtgiGridFieldIterations,
		// C2c-4：镜面烘焙参数快照进缓存键 specular 组（默认值唯一源 = RuntimeConfig 成员初始化）。
		.specularEnabled = runtime.rtgiSpecularEnabled,
		.specularFaceSize = runtime.rtgiSpecularFaceSize,
		.specularMipCount = runtime.rtgiSpecularMipCount,
		.specularRaysPerTexel = runtime.rtgiSpecularRaysPerTexel,
		.specularPrefilterSamples = runtime.rtgiSpecularPrefilterSamples,
		// C2c 设备容量：门开时显式查询设备镜面探针上限（入缓存键 + 收敛期望网格）；门关 = 0。
		.specularMaxProbes = runtime.rtgiSpecularEnabled
			? specularMaxProbesForDevice(vkDevice) : 0u,
		.rtOrigin = rtAssembly.rtOrigin(),  // 只喂落盘边界（加回绝对空间给 imgqa）
		.tMax = tMax,
		// W-C4：动态 BLAS > 0 = 蒙皮/逐帧几何，缓存强制旁路（RtgiBakeInput 声明处）。
		.dynamicBlasCount = rtAssembly.dynamicBlasCount(),
		.skyHdrPath = skyHdr,  // 债-172：miss 回落的天空表从这张 env 建（空 = 输入非法）
		// 天空亮格划分（2026-12-08 legacy 臂退役后 = ReSTIR 唯一生产段的无条件判据）：
		// 开 = 烘焙顺手算判据并上传 B-only 天空表。
		// 🔴 判据住在烘焙是因为**天空表本体只在这里成形**（`buildSkyTableData`）；另建一处去读回
		// 那张表 = 第二个真相源，而「被划出去的 A 格」与「NEE 补回的那一格」必须逐字节同源。
		// ReSTIR 分支自己就把 A 格接走了（`restir_init` 绑 B-only + `restir_resolve` 那根确定性
		// 阴影射线），不再有任何 `sky_nee` 旋钮：那一格留在随机候选里是**能量偏低 5.10%** 的
		// 成因，不是可选的去噪档。门条件 = 动态 GI 在不在（`rtgi.realtime`）：
		// 它关时 ReSTIR pass 不在图里，划分没有消费者（也保住非实时档的启动日志与读数逐字不变）。
		// ⚠ 这里只有一个判定点：两个消费者读的仍是下面那**一个** `RtgiTraceSlots::skyNee`。
		//   两个起点才是双计/漏计，一个起点放宽条件不是。
		.skyNee = runtime.rtgiRealtime,
		// 命中面着色的光照快照（见上）。位置相对 RT 原点 ⟹ 与命中点同一空间。
		.lights = std::move(lightingScratch.sceneData.lightArray),
		.hitDirectLightsEmpty = restirHitDirectLightsEmpty,
		.sunDirection = lightingScratch.sceneData.light.direction,
		.sunColor = lightingScratch.sceneData.light.color,
		.ambient = resolveBakeAmbient(envMipRange, lightingScratch.sceneData.light.ambient),
		.envIntensity = envIntensity,
		// A3c 收尾：命中面湿面调制快照（与 deferred_geometry / restir_init 同一份 WetTuning；
		// sceneRadius = 启动期未聚合前的 SceneBounds 由 aggregateSceneBounds 现算，理由见
		// rtgiWetBakeParamsOf）。
		.wetBake = rtgiWetBakeParamsOf(runtime, rg),
		// 方案 A：自发光场前置并入 F0（样本/scale/range 入缓存键 emissive 组）。
		.emissiveEnabled = runtime.rtgiEmissiveBake,
		.emissiveScale = runtime.rtgiEmissiveScale,
		.emissiveRange = runtime.rtgiEmissiveRange,
		.emissiveSamples = std::move(emissiveSamples),
		// 回调由装配层注入（rtgi_emissive_bake 反向 import rtgi_bake ⟹ 库侧不能直接 import 它）；
		// 冷烘路径在 F0 读回之后、修正轮之前调用，缓存命中不调用。
		.emissiveCellBake = [&vkDevice, &vkResources, &rtAssembly, &runtime](
			const RtgiGridParams& params, const std::vector<RtgiEmissiveSample>& samples)
			-> std::expected<std::vector<float>, Error> {
			RtgiEmissiveBake emissiveBake(vkDevice, vkResources);
			const RtgiEmissiveBakeInput emInput{
				.tlasAddress = rtAssembly.tlasDeviceAddress(),
				.tlasSize = rtAssembly.tlasSize(),
				.emitters = samples,
				.params = params,
				.scale = runtime.rtgiEmissiveScale,
				.range = runtime.rtgiEmissiveRange,
			};
			if (auto ran = emissiveBake.run(emInput); !ran)
				return std::unexpected(std::move(ran).error());
			return emissiveBake.fieldCells();
		},
	};
	// C2c-4：统一 v5 缓存交接（漫反射段落盘/命中由 RtgiBake 负责；镜面门开时写盘延后到
	// 镜面冷烘之后，一条缓存同时含 header + probe 表 + 两枚 atlas 全 mip 字节）。
	RtgiBakeCacheHandoff handoff;
	if (auto ran = bake.run(input, &handoff); !ran) throw std::runtime_error(
		fmt::format("rtgi: 网格烘焙运行失败：{}", ran.error().describe()));
	// 外景实时档缓存命中：补装独立自发光场（室内/纯烘焙档由判据早退零开销，理由见 helper）。
	reinstallStandaloneEmissiveOnCacheHit(vkDevice, vkResources, rtAssembly, runtime, input,
		handoff.cacheHit, rg.ctx().get<RtgiGridTuning>().emissiveFixtureLights);
	// C2c-2/3/4：镜面探针 atlas 阶段（同一 RtgiBakeInput 快照；门关零设备调用并出声，
	// 缓存命中走 installCached，冷烘由 runRtgiSpecularStage 合并写回 v5 条目并汇总）。
	if (auto ran = runRtgiSpecularStageFromConfig(vkDevice, vkResources, specularBake, input,
			runtime, bake.consumable(), handoff); !ran)
		throw std::runtime_error(fmt::format("rtgi: 镜面探针烘焙失败：{}", ran.error().describe()));
	return emissiveIncluded;
}

}  // namespace Knodax
