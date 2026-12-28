module;
#include <glm/glm.hpp>   // glm::vec3 / mat4 / dvec3（纯采样算术）
export module rtgi_emissive_bake;

import kdxstd;
import vk_device;
import vk_resources;
import vkerror;
import rtgi_bake;                       // RtgiGridParams / gridProbeCount
export import model_types_generated;     // ModelVertex（装配层 CPU 顶点；公开签名类型）
export import rtgi_probe_grid_types_generated;  // RtgiEmissiveSample（两侧同源契约）

namespace Knodax {

/** 每枚自发光图元的确定性面积分层样本数（CPU 采样预算；着色器按样本总表逐探针积分）。 */
export inline constexpr uint32_t kRtgiEmissiveSamplesPerPrimitive = 64u;
/** 整个场景发射样本总上限（超过时均匀抽样并放大每样本面积以保通量；避免探针循环爆炸）。 */
export inline constexpr uint32_t kRtgiEmissiveMaxSamples = 2048u;

/**
 * 缓存命中时是否仍需重装**独立自发光场**（binding 64..72）——纯函数，零设备（判据单点）。
 *
 * 冷烘路径的自发光场由 `RtgiBakeInput::emissiveCellBake` 回调在 F0 读回之后烘焙并装上，
 * 但缓存命中会跳过整个回调（磁盘条目已含并入后的最终漫反射场）。主表面是否采样这 9 枚纹理
 * 取决于 `rtgi.slang::rtgiEmissiveBakeReady()`：它要求 `emissiveBakeConsume`（烘焙门开且有
 * 样本）且 `reservedGi0.y < 0.5`（主表面未被灯具点光抑制）。
 *  - 室内 / 纯烘焙档：`emissiveFixtureLights=true`（实时光追档下 `reservedGi0.y=1`）或
 *    `rtgiRealtime=false`（纯烘焙档主表面不消费实时独立场）⟹ 主表面不采样，缓存命中可零开销跳过；
 *  - 外景实时档（`rtgiRealtime=true && !emissiveFixtureLights`）⟹ `rtgiEmissiveBakeReady()` 为真，
 *    主表面会采样 binding 64..72，缓存命中若不重装就会与冷烘画面不一致 ⟹ 必须重烘约 1ms。
 * @param cacheHit 本次漫反射场是否命中磁盘（`RtgiBakeCacheHandoff::cacheHit`）
 * @param rtgiRealtime 运行配置 `rtgi.realtime`（动态 GI / 实时消费门）
 * @param emissiveFixtureLights 场景档 `emissive_fixture_lights`（灯具点光导出 → 主表面抑制位）
 * @param emissiveBakeEnabled 运行配置 `rtgi.emissive_bake`（独立自发光场门）
 * @param hasSamples 场景是否有发射面样本（门开但无样本时消费位不点亮）
 * @return true = 缓存命中后需要调用一次 `RtgiEmissiveBake` 重装 9 枚纹理
 */
export inline bool needStandaloneEmissiveOnCacheHit(bool cacheHit, bool rtgiRealtime,
	bool emissiveFixtureLights, bool emissiveBakeEnabled, bool hasSamples) {
	return cacheHit && rtgiRealtime && !emissiveFixtureLights && emissiveBakeEnabled && hasSamples;
}

/**
 * 自发光烘焙输入（启动期一次性）。`emitters` 是装配层从材质 emissive 非零的图元采出的
 * 世界（RT 原点）空间发射面样本（2026-12-27 起装配层按 UV 采 emissiveTexture 的线性 RGB
 * 并乘入 emissiveFactor）；`params` 与主探针网格共用同一 AABB/分辨率/空间。
 * `scale`/`range` 对应 `rtgi.emissive_scale`/`rtgi.emissive_range`。
 */
export struct RtgiEmissiveBakeInput {
	uint64_t tlasAddress = 0;
	uint64_t tlasSize = 0;
	std::vector<RtgiEmissiveSample> emitters;
	RtgiGridParams params;
	float scale = 1.0f;
	float range = 0.0f;
};

/**
 * 自发光纹理采样视图（CPU 侧解码后的 RGBA8，行序 top-down；渲染端同一张图走 sRGB 纹理路径）。
 * 空指针/0 尺寸 = 无纹理 → 按白色（因子-only）回落，与 GPU 端白纹理回落同口径。
 * `clamp` = 整枚 primitive 使用的纹理槽是否 clamp（判据同 `prefersClampToEdgeSampler`：
 * 任一纹理槽 CLAMP 则整 primitive 走 clamp 槽），false = wrap/repeat。
 */
export struct RtgiEmissiveTextureView {
	const uint8_t* rgba = nullptr;  ///< width×height×4 字节（sRGB 编码的 RGB + A）
	uint32_t width = 0;             ///< 纹理宽（像素）
	uint32_t height = 0;            ///< 纹理高（像素）
	bool clamp = false;             ///< true = clamp-to-edge；false = repeat
};

/**
 * 把一枚图元（三角形展开顶点 + 世界矩阵）按**面积分层**采成至多 `maxSamples` 个发射面样本。
 * 纯 CPU、确定性：每样本权重 = 世界总面积 / S；位置/法向在 RT 原点空间（world 先变换再减
 * `rtOrigin`，double 域做差后才收窄）；法向由世界三角形叉积得，绕序错误由着色器 `abs` 吸收。
 * 退化三角形/空顶点/非三角数/无面积/零或负均匀缩放 = 空（不产坏样本）。
 * 提供 `texture` 时每样本按插值 UV 做确定性的双线性采样（sRGB→线性后乘 `emissive`），
 * 无纹理/空数据时回落纯 `emissive`（与 GPU 端无纹理=白、白×factor 同一语义）。
 * @param vertices 去索引展开的 ModelVertex 序列（每 3 个一三角）
 * @param world    实体绝对层世界矩阵（double）
 * @param rtOrigin RT 原点（绝对层 double；减后才收窄）
 * @param emissive 线性域自发光色 × 强度（已含 KHR_materials_emissive_strength）
 * @param maxSamples 每图元样本数（须 >0；0 = 空）
 * @param texture  可选自发光贴图视图（缺省 = 无纹理）
 */
export [[nodiscard]] std::vector<RtgiEmissiveSample> buildEmissiveSamples(
	std::span<const ModelVertex> vertices, const glm::dmat4& world,
	const glm::dvec3& rtOrigin, const glm::vec3& emissive, uint32_t maxSamples,
	const RtgiEmissiveTextureView& texture = {});

/**
 * 自发光烘焙：把 `RtgiEmissiveBakeInput::emitters` 投影成 9 系数 SH9 3D 纹理并装进
 * `Resources` 的自发光网格槽（binding 64..72）。门控对象由调用方按 `rtgi.emissive_bake`
 * 决定是否构造；门关 = 该类一行不构造，零分配零命令。
 */
export class RtgiEmissiveBake {
   public:
	/** 只存设备/资源引用；门位取 DeviceContext::rtgiEnabled()（不在此碰 GPU）。 */
	RtgiEmissiveBake(DeviceContext& device, Resources& resources);
	/** 销毁烘焙临时 buffer/shader object（已安装的 9 张图归 Resources）。 */
	~RtgiEmissiveBake();
	/** 禁拷贝：持有独占 GPU 资源与 shader object。 */
	RtgiEmissiveBake(const RtgiEmissiveBake&) = delete;
	/** 禁拷贝赋值：同上。 */
	RtgiEmissiveBake& operator=(const RtgiEmissiveBake&) = delete;
	/**
	 * 跑一次烘焙并安装纹理槽。成功后 `consumable()` 才可真（还要求 RGBA32F 线性过滤）。
	 * @param input 发射面样本 + 网格参数 + TLAS + 强度/范围
	 * @return 成功 = 已 dispatch/读回/9 纹理安装；Error = 门关/输入非法/资源或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtgiEmissiveBakeInput& input);
	/** @return 烘焙成功且设备支持 RGBA32F 线性过滤（消费端门位真值）。 */
	[[nodiscard]] bool consumable() const;
	/**
	 * @return 烘焙读回的 SH9 探针网格 CPU 镜像（cell 布局，长度 = probeCount × kGridCellFloats；
	 *         未烘焙/失败 = 空）。供装配层把自发光 9 个 SH 平面并入主体体场（SH9 线性）。
	 */
	[[nodiscard]] const std::vector<float>& fieldCells() const;
   private:
	/** 实现体（Vulkan 类型/资源都在 :impl 分区）。 */
	struct Impl;
	/** 实现容器（不完整类型 + 出线构造/析构）。 */
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
