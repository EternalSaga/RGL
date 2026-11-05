module;
// GMF 只有 glm：本模块是**纯值**，零设备、零 Vulkan、零 entt。
#include <glm/glm.hpp>
export module rtgi_tlas_desc;

import rlstd;

/**
 * rtgi_tlas_desc —— 一枚 TLAS 实例的**输入描述**（纯值，rlbase）
 *
 * ## 为什么单独成模块（而不是住在 rt_assembly 里，像它以前那样）
 * 这个类型有两个持有者，而它们能承受的依赖**重量差一个数量级**：
 *  - `rt_assembly`（rlgfx）是它的消费者 —— 那里本来就要 rlvk / VmaRaii / offgraph_sync；
 *  - `frame_draw_list`（rlscene）要把它**装进逐帧绘制契约** `FrameDrawList::rtgiTlasInstances`
 *    （RTGI 逐帧 refit，门 `rtgi.dynamic_tlas`）。而那个模块的存在理由写在它自己的文件头：
 *    「ecs / llm_debug / main 只 import 本模块即可表达契约，**不必拖入整个 Renderer**」——
 *    为了一个三个字段的结构体去 import 装配表，等于把 rlvk + VmaRaii + vk_device +
 *    offgraph_sync + coordinate_rebase 一起塞进每个 import 绘制契约的 TU（含全部 tests/）。
 *
 * 分层判据本身也站在这一边（AGENTS「这段逻辑需不需要一个 VkDevice 才能跑」）：本类型
 * **一个 VkDevice 都不碰**，纯值 ⟹ 属 rlbase。搬过来之后 `rt_assembly` 用
 * `export import` 把它重新导出，所有 `import rt_assembly;` 的既有调用点一个都不必改。
 *
 * ## 它刻意**不**含的东西
 * 没有 BLAS 地址、没有 Vulkan 类型、没有坐标空间换算 —— 地址由 `assetId` 经装配表的地址表
 * 查出（调用方拿不到"把地址填错一位"这个口子），减原点由 `placeTlasInstances` 那一处做。
 * 理由逐条 → `rt_assembly.cppm` 里 `placeTlasInstances` 的注释。
 */

namespace RGL {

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
	 * 红线 → `docs/rtgi批2_场景TLAS.md` §1.1 决定 B。
	 */
	glm::dmat4 world{1.0};
};

}  // namespace RGL
