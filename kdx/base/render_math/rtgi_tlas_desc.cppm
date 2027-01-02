module;
// GMF 只有 glm：本模块是**纯值**，零设备、零 Vulkan、零 entt。
export module rtgi_tlas_desc;
import kdxglm;

import kdxstd;

/**
 * rtgi_tlas_desc —— 一枚 TLAS 实例的**输入描述**（纯值，kdxbase）
 *
 * ## 为什么单独成模块（而不是住在 rt_assembly 里，像它以前那样）
 * 这个类型有两个持有者，而它们能承受的依赖**重量差一个数量级**：
 *  - `rt_assembly`（kdxgfx）是它的消费者 —— 那里本来就要 kdxvk / VmaRaii / offgraph_sync；
 *  - `frame_draw_list`（kdxscene）要把它**装进逐帧绘制契约** `FrameDrawList::rtgiTlasInstances`
 *    （RTGI 逐帧 refit，门 `rtgi.dynamic_tlas`）。而那个模块的存在理由写在它自己的文件头：
 *    「ecs / 截图落盘模块 / main 只 import 本模块即可表达契约，**不必拖入整个 Renderer**」——
 *    为了一个三个字段的结构体去 import 装配表，等于把 kdxvk + VmaRaii + vk_device +
 *    offgraph_sync + coordinate_rebase 一起塞进每个 import 绘制契约的 TU（含全部 tests/）。
 *
 * 分层判据本身也站在这一边（AGENTS「这段逻辑需不需要一个 VkDevice 才能跑」）：本类型
 * **一个 VkDevice 都不碰**，纯值 ⟹ 属 kdxbase。搬过来之后 `rt_assembly` 用
 * `export import` 把它重新导出，所有 `import rt_assembly;` 的既有调用点一个都不必改。
 *
 * ## 它刻意**不**含的东西
 * 没有 Vulkan 类型、没有坐标空间换算 —— 地址默认由 `assetId` 经装配表的地址表查出，减原点
 * 由 `placeTlasInstances` 那一处做。理由逐条 → `rt_assembly.cppm` 里 `placeTlasInstances`。
 *
 * ⚠ C1 起多了一枚 **`blasAddress` 覆盖**（默认 0 = 照旧走资产表）：骨骼动画实例每枚有自己的
 * 动态 BLAS，地址只能由装配表在启动/每帧现查，不能抄进本描述的生产侧（否则又是一份会漂的
 * 地址副本）。`collectTlasInstances` 恒填 0；按服务覆盖发生在 `buildSceneTlas` 与
 * `Renderer::recordTlasUpdate` 两处，且只认装配表给的非零值。
 */

namespace Knodax {

/**
 * TLAS 实例掩码的两枚**唯一取值**（SSOT；`rt_assembly` 的 `fillInstance` 与 shader
 * `rtgi_di_visibility.slang` 的 `kDiVisibilityMask*` 同值对账）。
 *
 * 约定：**bit 1 = 自发光灯具实例**，**bit 2 = 透射实例（玻璃/灯罩）**。
 *  - `kTlasMaskNormal = 0xFD`：非灯具、非透射实例（bit1=0，bit2=1，其余位=1）。
 *  - `kTlasMaskEmissiveFixture = 0x02`：自发光灯具实例（仅 bit1=1）。
 *  - `kTlasMaskTransmissive = 0x04`：透射实例（仅 bit2=1；RTGI 次级/可见性射线在硬件遍历层
 *    直接跳过，语义 = 旧的软件 tStart 穿透重打，但不再逐命中重追）。
 *
 * 既有全部光追 pass 用 `instanceMask = 0xFF`（全位），与三者相与都非 0 ⟹ 对它们 100% 透明；
 * DI 灯具可见性射线用 `instanceMask = 0xFD`（bit1=0）即可在 TLAS 硬件遍历层直接跳过灯具
 * 自身实例；RTGI 次级/可见性射线用 `instanceMask = 0xFB`（bit2=0）跳过透射面（仍可见灯具）。
 */
export constexpr uint8_t kTlasMaskNormal = 0xFDu;
export constexpr uint8_t kTlasMaskEmissiveFixture = 0x02u;
export constexpr uint8_t kTlasMaskTransmissive = 0x04u;
/** RTGI 次级/可见性射线掩码：bit2=0（跳过透射实例），bit1 保持 1（灯具仍可被命中）。 */
export constexpr uint8_t kTlasMaskRaySkipTransmissive = 0xFBu;
static_assert(kTlasMaskNormal != 0u && kTlasMaskEmissiveFixture != 0u
		&& kTlasMaskTransmissive != 0u,
	"三类实例掩码都必须与 0xFF 射线掩码相交（否则既有 pass 会漏掉该类实例）");
static_assert((kTlasMaskNormal & kTlasMaskEmissiveFixture) == 0u,
	"0xFD 射线掩码要跳过 0x02 灯具实例：两者 bit1 必须互斥");
static_assert((kTlasMaskRaySkipTransmissive & kTlasMaskTransmissive) == 0u,
	"0xFB 射线掩码必须跳过 0x04 透射实例");
static_assert((kTlasMaskRaySkipTransmissive & kTlasMaskNormal) != 0u
		&& (kTlasMaskRaySkipTransmissive & kTlasMaskEmissiveFixture) != 0u,
	"0xFB 射线掩码必须仍命中普通实例与灯具实例");

/**
 * 一枚 TLAS 实例的**输入**描述（装配层喂给 `RtAssembly::buildTlas` / `updateTlasInstances`）。
 *
 * 🔴 `world` 是**绝对空间**的 `Transform::absolute`（逐帧 refit 时是"本帧 spin 复合过的那份
 * 绝对矩阵"）：减 RT 原点那一步由 `placeTlasInstances` 在内部做（原点也是它要的入参），
 * 调用方**不许**先自己减——否则第二个调用点会发明第二种"相对化"次序（先减后收窄 / 先收窄后减
 * 只差一次舍入，而对账判据看不到那个差）。
 */
export struct TlasInstanceDesc {
	/** = `MeshRef.objectSlot`：🔴 **实例数组下标**（决定 A；刀 4 拿它当 objectIndex 查表）。 */
	uint32_t objectSlot = 0;
	/** = `MeshRef.asset`：选哪枚 BLAS（= `blasDeviceAddresses()` 的数组下标）。 */
	uint32_t assetId = 0;
	/**
	 * 世界矩阵（**绝对空间**，double = 唯一被写的那份世界矩阵那一层）。
	 * 取 double 而不是 float：减 RT 原点 + 收窄只发生在 `placeTlasInstances` 一处（且被单测钉住），
	 * 而"谁负责收窄"若散在调用点，第二个消费者出现时就会有两种答案。⚠ 它与光栅那份的对账
	 * 红线 → `git:docs/rtgi批2_场景TLAS.md` §1.1 决定 B。
	 */
	glm::dmat4 world{1.0};
	/**
	 * 骨骼动画 C1：**本槽的 BLAS 设备地址覆盖**（0 = 照旧按 `assetId` 查资产表）。
	 *
	 * 🔴 只有装配表（`RtAssembly::dynamicBlasAddress(objectSlot, frameSlot)`）能给出非 0 值；场景侧 collect 恒填 0，
	 * 否则"地址从哪来"就有两个真相源。`placeTlasInstances` 消费这枚覆盖，0 值路径与 C1 之前
	 * 逐位相同（门关 = 出厂锚不变）。
	 */
	uint64_t blasAddress = 0;
	/**
	 * TLAS 实例可见性掩码（`VkAccelerationStructureInstanceKHR::mask` 的输入值）。
	 * 默认 `kTlasMaskNormal`：非自发光灯具实例；`collectTlasInstances` 把 `Light::ownerSlot`
	 * 命中的那些槽标成 `kTlasMaskEmissiveFixture`。既有构造/单测不填时逐位安全（0xFD 与全仓
	 * 其他 pass 的 0xFF 射线掩码相交）。
	 */
	uint8_t instanceMask = kTlasMaskNormal;
};

}  // namespace Knodax
