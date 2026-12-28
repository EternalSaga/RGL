module;
#include <glm/glm.hpp>  // glm::dvec3（仅纯函数签名/头文件注释外的值语义）
#include <fmt/format.h> // 参数校验消息拼装（第三方头）
export module rtgi_specular_bake;

/**
 * rtgi_specular_bake —— C2c-2/3：启动期一次性镜面探针 radiance 场烘焙（RGBA16F cube-compatible
 * 2DArray atlas：mip0 raw radiance + 盒式链 + GGX 预滤波 mip1..L−1）。
 *
 * ## 边界
 * - 几何/探针表复用 `RtgiBakeInput::params`（同 AABB/res/探针数）与 `buildSceneSpecularProbes`；
 *   命中面着色复用 `rtgi_hit_path.slang`，预滤波数学复用 `ggx_prefilter.slang`。
 * - 单次命中 + 命中面漫反射出射；能力边界与 units/envIntensity 口径见 shader 文件头。
 * - 输出经 `Resources::installSceneRadianceField` 装入 binding 75..80（atlas0 75 / sampler 76 /
 *   header 77 / probes 78 / fallback 79 / atlas1 80）；装配期 `ensureSceneRadianceFieldSlots` 已占位。
 * - 默认值唯一真相源 = `RuntimeConfig::rtgiSpecular*` 成员初始化；本模块的 `RtgiSpecularParams`
 *   由装配层显式构造传入。
 *
 * ## 门关 / 能力不足
 * 门关（`rtgi.specular.enabled=false`）时装配层根本不调用 `run`（零分配零命令）；门开而设备
 * 缺 RGBA16F 存储/线性过滤能力或 maxArrayLayers<6（或探针超出两枚 atlas 上限）时 `run`
 * **硬失败**（ERROR 日志 + `ErrorCode::FeatureUnavailable`）让启动期报错退出，绝不静默跳过
 * 回落旧 envMap。设备容量上限经 `specularMaxProbesForDevice` 进入自适应收敛（`specularMaxProbes`
 * 同时入缓存键）。
 */
import kdxstd;
import vk_device;
import vk_resources;
import vkerror;
import rtgi_bake;  // RtgiBakeInput / RtgiGridParams / gridProbeCount / buildSceneSpecularProbes /
                  // sceneSpecularAtlasLayers / kSkyNeeMinFluxFraction / SkyTableData
export import scene_radiance_field_types_generated;  // SceneRadianceFieldHeader / SceneSpecularProbe
import runtime_config;  // RuntimeConfig::rtgiSpecular*（默认值唯一真相源）

namespace Knodax {

/** 镜面预烘焙精度分档参数（RuntimeConfig `rtgi.specular` 子表）。 */
export struct RtgiSpecularParams {
	uint32_t faceSize = 16;        ///< mip0 面边长（2 的幂）
	uint32_t mipCount = 5;         ///< 总 mip 数（mip0 raw + 1..L−1）
	uint32_t raysPerTexel = 1;     ///< 每 cube face texel 原始射线数
	uint32_t prefilterSamples = 128;  ///< 每 texel GGX 预滤波样本数
};

export inline constexpr uint32_t kSpecularMinFaceSize = 2u;
export inline constexpr uint32_t kSpecularMaxFaceSize = 512u;
export inline constexpr uint32_t kSpecularMaxRaysPerTexel = 64u;
export inline constexpr uint32_t kSpecularMaxPrefilterSamples = 4096u;
/** raw 射线阶段每批探针上限（每批独立 CB + submit+waitIdle，避免单次 dispatch 撞 GPU watchdog）。 */
export inline constexpr uint32_t kSpecularBatchProbes = 128u;

/**
 * 镜面探针 flag 缓冲槽步长 = `sizeof(SceneSpecularProbeFlag)`（16B = minStorageBufferOffsetAlignment）：
 * atlas 描述符按 probeBase 偏移后 `pAddressRange->address` 必须 16 字节对齐（4B 紧排时
 * atlas1 的 341×4=1364 触发 VUID 报错）。值来自反射生成物，不抄数。
 */
export inline constexpr uint32_t kSpecularProbeFlagSlotBytes = sizeof(SceneSpecularProbeFlag);

// 网格容量纯函数定义住 `rtgi_bake:grid_math`（`RtgiGridParams` 的归属分区；`rtgi_bake:cache_spec`
// 也要吃同一份校验缓存段形状 ⟹ `rtgi_bake` 不能反向 import 本模块成环）。此处原样再导出，
// 镜面消费者照旧只 import 本模块即可拿到。
export using Knodax::specularMaxProbesForMaxLayers;
export using Knodax::fitSpecularGridToCapacity;

/**
 * 查询当前设备的镜面探针上限（= `specularMaxProbesForMaxLayers(maxArrayLayers)`）。
 * 设备缺 RGBA16F storage/linear 或 maxArrayLayers<6 ⟹ 0（调用方据此硬失败，不静默回落）。
 */
export uint32_t specularMaxProbesForDevice(DeviceContext& device);

/** mip level 面边长（= max(1, faceSize >> level)；faceSize 为 2 的幂；转发缓存/烘焙共用单源）。 */
export inline uint32_t specularMipSize(uint32_t faceSize, uint32_t level) {
	return rtgiSpecularMipSize(faceSize, level);
}

/**
 * 参数合法域（配置层不 clamp；唯一消费点 `RtgiSpecularBake::run` 与装配层用本函数拒启动）。
 * face_size：2 的幂 ∈ [2, 512]；mips ∈ [2, log2(faceSize)+1]；rays_per_texel ∈ [1, 64]；
 * prefilter_samples ∈ [1, 4096]。
 * @return 有值 = 人类可读问题；空 = 合法
 */
export inline std::optional<std::string> specularParamsIssue(const RtgiSpecularParams& p) {
	if (p.faceSize < kSpecularMinFaceSize || p.faceSize > kSpecularMaxFaceSize
		|| (p.faceSize & (p.faceSize - 1u)) != 0u)
		return fmt::format("face_size {}：须为 2 的幂且 ∈ [{}, {}]", p.faceSize,
			kSpecularMinFaceSize, kSpecularMaxFaceSize);
	uint32_t log2 = 0u;
	for (uint32_t v = p.faceSize; v > 1u; v >>= 1u)
		++log2;
	const uint32_t maxMips = log2 + 1u;
	if (p.mipCount < 2u || p.mipCount > maxMips)
		return fmt::format("mips {}：须 ∈ [2, {}]（log2(face_size)+1）", p.mipCount, maxMips);
	if (p.raysPerTexel < 1u || p.raysPerTexel > kSpecularMaxRaysPerTexel)
		return fmt::format("rays_per_texel {}：须 ∈ [1, {}]", p.raysPerTexel,
			kSpecularMaxRaysPerTexel);
	if (p.prefilterSamples < 1u || p.prefilterSamples > kSpecularMaxPrefilterSamples)
		return fmt::format("prefilter_samples {}：须 ∈ [1, {}]", p.prefilterSamples,
			kSpecularMaxPrefilterSamples);
	return {};
}

/**
 * 构造统一场头部（纯函数，单测直接打）：flags 按实际输入置位；`specularResX/Y/Z` 记录
 * 镜面探针网格分辨率（可与漫反射体场不同，同一 AABB）。`SunInSkySH` 由调用方按天空表实测
 * （集中亮源判据）传入；`bounceCount` 仍是漫反射 Neumann 轮数（镜面第一版单次命中不由此字段表达）。
 */
export inline SceneRadianceFieldHeader makeSpecularHeader(const RtgiGridParams& diffuseGrid,
	const RtgiGridParams& specGrid, const RtgiSpecularParams& params, const RtgiBakeInput& input,
	bool diffuseReady, bool sunInSkySH, uint32_t specularAtlasProbes) {
	const uint32_t diffuseCount = gridProbeCount(diffuseGrid);
	const uint32_t specCount = gridProbeCount(specGrid);
	uint32_t flags = kSceneRadianceFieldFlagSpecular
		| kSceneRadianceFieldFlagSkyFallbackSkybox | kSceneRadianceFieldFlagSkyFallbackSkyTable
		| kSceneRadianceFieldFlagIncludesDirect | kSceneRadianceFieldFlagEnvIntensityAtBake;
	if (diffuseReady)
		flags |= kSceneRadianceFieldFlagDiffuse;
	if (sunInSkySH)
		flags |= kSceneRadianceFieldFlagSunInSkySH;
	return SceneRadianceFieldHeader{
		.magic = kSceneRadianceFieldMagic,
		.version = kSceneRadianceFieldVersion,
		.flags = flags,
		.bounceCount = diffuseReady ? input.fieldIterations : 0u,
		.diffuseProbeCount = diffuseCount,
		.specularProbeCount = specCount,
		.specularFaceSize = params.faceSize,
		.specularMipCount = params.mipCount,
		.specularAtlasLayers = sceneSpecularAtlasLayers(specCount),
		.skyFallbackMode = kSceneRadianceFieldSkyFallbackSkybox,
		.units = kSceneRadianceFieldUnitsRadianceProjection,
		.envIntensity = input.envIntensity,
		.specularAtlasProbes = specularAtlasProbes,
		.specularResX = specGrid.resX,
		.specularResY = specGrid.resY,
		.specularResZ = specGrid.resZ,
	};
}

/** 上次 run 的可观测健康读数（GPU 读回计数 + flags 聚合；诊断/单测用）。 */
export struct RtgiSpecularHealth {
	bool ran = false;               ///< true = 本次真的烘了并装槽（false = 门关/能力跳过/失败前）
	bool fromCache = false;         ///< true = 本次从缓存段直接上传装槽（跳过射线/盒式/预滤波）
	bool skippedUnsupported = false;///< 历史字段：设备能力不足时置位（现行门开一律硬失败，不再跳过）
	uint32_t probeCount = 0;
	uint32_t faceSize = 0;
	uint32_t mipCount = 0;
	uint32_t atlasLayers = 0;
	uint32_t atlasCount = 0;
	uint32_t probesPerAtlas = 0;
	uint32_t validProbes = 0;
	uint32_t fellBackProbes = 0;
	uint32_t hitRays = 0;
	uint32_t skyMisses = 0;
	uint32_t maskRejects = 0;
	uint32_t fallbackTexels = 0;
	double elapsedMs = 0.0;
};

/**
 * 镜面探针烘焙器（启动期一次性；接口 unit 不含 Vulkan 类型）。
 * 生命周期红线同 RtgiBake：必须在 DeviceContext/Resources 之后、与 rtAssembly 同作用域声明，
 * 析构先于 Resources/device（本类 Linux 上持有 atlas image/多块 buffer 与 shader objects）。
 */
export class RtgiSpecularBake {
   public:
	/** 构造只存引用与门位（不碰设备）。 */
	RtgiSpecularBake(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 析构：随成员逆序销毁 atlas/buffer/shader objects。 */
	~RtgiSpecularBake();
	/** 禁拷贝：持有独占 GPU 资源与 raii shader object。 */
	RtgiSpecularBake(const RtgiSpecularBake&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtgiSpecularBake& operator=(const RtgiSpecularBake&) = delete;

	/**
	 * 烘一次镜面探针 atlas：raw radiance mip0（共享命中路径）→ 盒式链 → GGX 预滤波 →
	 * 读回 flags/counter → `Resources::installSceneRadianceField` 装槽 + 汇总/回退出声。
	 * @param input 同一 `RtgiBakeInput` 快照（必须在漫反射场安装之后调用）
	 * @param params 精度分档参数（合法域见 specularParamsIssue）
	 * @param diffuseFieldReady = 漫反射体场 F_k 已安装且可硬件采样（决定命中面走 lambertOutgoing
	 *        还是回落旧式 rtgiHitRadiance）
	 * @return 成功 = 已烘/已装槽并出声；Error = 参数非法/设备能力不足/分配/提交/天空哨兵
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtgiBakeInput& input,
		const RtgiSpecularParams& params, bool diffuseFieldReady,
		std::optional<RtgiSpecularCacheSection>* outCache = nullptr);

	/**
	 * C2c-4：从缓存段直接安装镜面场（跳过射线/盒式链/预滤波/健康读回）。
	 * 只做形状/header 校验 → 创建 atlas 图 → 上传 header/probe/atlas 全 mip 字节 →
	 * `installSceneRadianceField` 装槽 → 发布屏障 → 汇总（fromCache=true）。
	 * @param input 同一 RtgiBakeInput 快照（校验形状/参数同一份）
	 * @param params 精度分档参数（须与缓存段一致）
	 * @param cached 从 `rtgi_grid` v4 缓存读出的镜面段
	 */
	[[nodiscard]] std::expected<void, Error> installCached(const RtgiBakeInput& input,
		const RtgiSpecularParams& params, const RtgiSpecularCacheSection& cached);

	/** @return 上次 run 的健康读数（见 RtgiSpecularHealth 字段）。 */
	[[nodiscard]] const RtgiSpecularHealth& health() const;

	/** @return 已成功烘并装槽（消费者可按 header Specular 位查）。 */
	[[nodiscard]] bool consumable() const;

   private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

/**
 * C2c-4：装配层镜面阶段统一编排（命中缓存安装 / 冷烘 + 合并写回 v4 缓存 + 汇总出声）。
 * 抽在此处让 main:rtgi_boot 的 runRtgiGridBake 保持行数与认知复杂度红线。
 * @param bake 已构造的镜面烘焙器
 * @param input 同一 RtgiBakeInput 快照（含 specular 参数）
 * @param params 镜面精度分档
 * @param diffuseFieldReady 漫反射体场 F_k 是否可读
 * @param handoff RtgiBake::run 产出的缓存交接（cacheEnabled/cacheHit/diffusePlanes/specular）
 * @return 成功 = 已装槽并出声；Error = 安装/烘焙失败
 */
export [[nodiscard]] std::expected<void, Error> runRtgiSpecularStage(RtgiSpecularBake& bake,
	const RtgiBakeInput& input, const RtgiSpecularParams& params, bool diffuseFieldReady,
	RtgiBakeCacheHandoff& handoff);

/**
 * C2c-4 装配层入口：按 RuntimeConfig 判门/取精度参数、按需构造镜面烘焙器并驱动
 * `runRtgiSpecularStage`；门关 = 零设备调用并 INFO 出声（消费者回落计 notReady）。
 */
export [[nodiscard]] std::expected<void, Error> runRtgiSpecularStageFromConfig(
	Knodax::DeviceContext& device, Knodax::Resources& resources,
	std::optional<RtgiSpecularBake>& bake, const RtgiBakeInput& input,
	const RuntimeConfig& runtime, bool diffuseFieldReady, RtgiBakeCacheHandoff& handoff);

}  // namespace Knodax
