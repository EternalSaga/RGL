module;
// main 接口分片（main:contract_tlas_slots）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_tlas_slots;
import :contract_graph_types;
import kdxstd;
import shadow_config;
import rtgi_bake;
import runtime_config;
import vk_device;

namespace Knodax {


// ── 烘焙后光追槽解析（定义住分区 main:shadow_slots；判据 = 生命周期阶段 + 输入输出类型，
//    文件头注释在那里）。四个函数/结构在 main.cppm 声明、main:impl 的 main() 经主接口可见。 ──

/** RTAO 的 TLAS 蕴含判点（rtao 落图而 TLAS 不在场即抛，未落图 = nullopt）。 */
export std::optional<uint32_t> rtaoTlasSlotOrThrow(bool rtaoDecorated,
	const RtgiBake& rtgiBake);

/** 接触阴影档位的 TLAS 蕴含判点（"rt" 档而 TLAS 不在场即抛，off/ss = nullopt）。 */
export std::optional<uint32_t> contactTlasSlotOrThrow(ContactShadowMode mode,
	const RtgiBake* rtgiBake);

/** 前向点光硬阴影档位的 TLAS 蕴含判点（"rt" 档而 TLAS 不在场即抛，off = nullopt）。 */
export std::optional<uint32_t> pointShadowTlasSlotOrThrow(PointShadowMode mode,
	const RtgiBake* rtgiBake);


/** 烘焙后一次查完的 TLAS 槽 + 两档阴影档位（时序契约 → main:shadow_slots 定义处）。 */
export struct PostBakeTlasSlots {
	std::optional<uint32_t> rtao;
	ContactShadowMode contactShadow = ContactShadowMode::off;
	std::optional<uint32_t> contact;
	PointShadowMode pointShadows = PointShadowMode::off;
	std::optional<uint32_t> point;
};


/** 取图事实 + 调三个 *OrThrow + 带出两档档位；必须在 move(graphResult) 之前调。 */
export PostBakeTlasSlots wirePostBakeTlasSlots(const CompiledGraphResult& graph,
	const RtgiBake& bake);


/**
 * ReSTIR DI 的**档位三元组**（门 + 两个互斥的非默认 mode）。
 *
 * 🔴 为什么是一枚 struct 而不是三个散 bool：`assembleBackEnd` 的实参是一长串同型 bool，
 * 中间插一格而漏改一处调用点 = 编译器不响、后面的 bool 整体串位（本仓实测过）。把这三枚
 * 由同一个配置源收敛成一个具名值，既堵住串位，又给"mode 的互斥/蕴含判点在哪一层"一个
 * 明确的落点（判点仍在 `assembleRtgiDi`，本结构只负责**带值**）。
 */
export struct RtgiDiModeConfig {
	bool di = false;         ///< 生效门 = `effectiveDiRestir()`（`di_producer` 单生产者槽 + `rtgi.di`）
	bool pairwise = false;   ///< `rtgi.di_pairwise`：spatial 的 pairwise MIS
	bool raytraced = false;  ///< `rtgi.di_raytraced`：temporal + spatial 的 ray-traced 纠正
};


/** 三枚键/谓词 → 一枚档位值的**唯一**读取点（散在调用点各读各的 = 串位的入口）。 */
export inline RtgiDiModeConfig diModeFromConfig(const RuntimeConfig& cfg) {
	return {.di = cfg.effectiveDiRestir(), .pairwise = cfg.rtgiDiPairwise,
		.raytraced = cfg.rtgiDiRaytraced};
}


/**
 * push data 容量契约（Phase 5）：shader object + descriptor heap 模式无 pipeline
 * layout，per-draw push data（DrawArgs 4B——Phase 7b+ 仅 objectIndex，vkCmdPushDataEXT）
 * 受设备硬限约束
 *（双驱动实测 256B）：① maxPushDataSize（descriptor heap 专属 limit，
 * VUID-VkPushDataInfoEXT-offset-11243）② maxPushConstantsSize（经典
 * VkPhysicalDeviceLimits）。超限 = 设备不支持，启动期报错优于运行时静默布局错配。
 * @note 超限 → 抛 std::runtime_error
 */
export void checkPushDataLimits(const DeviceContext& device);

}  // namespace Knodax
