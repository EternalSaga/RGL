module;
// 本分区 GMF 只有两个第三方头（glm 值类型 + fmt 消息拼装），一个 Vulkan 类型都不碰——
// 这是它能独立成缝的**前提**而不是结果（判据见下面文件头的表第三行）。
#include <glm/glm.hpp>   // glm::vec3（instanceColors 的元素类型）
#include <fmt/format.h>  // 问题描述串拼装
export module rtgi_bake:input;

/**
 * rtgi_bake 的**烘焙输入分区**（实时链 compute pass 档第三刀，自 `:impl` 拆出）。
 *
 * ## 这条缝按什么切
 *
 * 按**输入侧 vs 设备侧**这条数据流方向切，不是按文件余量：
 *
 * | | 本分区 `:input` | `:impl` |
 * |---|---|---|
 * | 回答的问题 | 「这次烘焙**能不能跑**、跑的话**发射色是什么**」 | 「GPU 资源怎么装配、两档怎么烘、读回后怎么出声」 |
 * | 数据流 | `RtgiBakeInput` → `optional<string>` / `vector<RtgiProbeGridColor>` | 同 → VmaBuffer / 堆槽 / shader object / 命令缓冲 |
 * | 失效形态 | **放过坏输入**（格点阵退化、表长与实例数不等、地址为 0）或**发错颜色** | 分配失败 / 描述符写错 / barrier 漏 / 提交炸 |
 * | 抓法 | 无设备无窗口，`just test` 毫秒级 | 要真设备（`just gates` 的 rtgi-gate-on 门开冒烟） |
 *
 * 三行都不同轴，其中**抓法**那一行最硬：本分区的三个函数全是纯函数（入参只有 `RtgiBakeInput`
 * 与其字段），搬进接口分区后它们第一次变成 `just test` 够得着的东西；留在 `:impl` 的匿名
 * namespace 里则永远测不到——而 `bakeInputIssue` 判的恰恰是「产物有没有意义」这种**值得单独钉**
 * 的判据（它的每一条都对应一种"GPU 上跑不出错、只静默产出坏数据"的形态，逐条见函数体注释）。
 * 同模块先例 = `:mask`（"纯 CPU 判据，单测直接打"）、`:sky`（"表/解码/覆盖 vs GPU 资源装配"）。
 *
 * ## 为什么是**接口分区**且主接口**不** re-export
 *
 * 三个函数只被兄弟分区 `:impl` 消费。主接口 `export import :input;` 会把 `RtgiBakeInput`
 * 的校验细节抬成 `rtgi_bake` 的公开面（而它是模块内部契约），且与 `:mask` 那条断环理由相冲
 * （分区 import 主接口 ⟹ 主接口不能再 export import 本分区）。形态先例 = `render_graph:usage`
 * （"外部模块 import 不到，公开面一个名字都没多"）。
 *
 * ## 搬移是**纯的**
 *
 * 三个函数体自 `:impl` 逐字搬入，一个判断、一条消息、一个浮点都未改。无损性由两处共同证明：
 *  ① `just gates` 的 rtgi-gate-on 逐位锚（224096bdd848b3cf）——发错颜色它当场红；
 *  ② 非注释行多重集差 = 0（本次搬移实测，见任务报告）。
 *
 * ## 触发条件（不是"顺手拆"）
 *
 * `:impl` 实测 **498/500** 代码行，本刀要往里加 trace 槽的存储与访问器（≈ +8 行）——直接顶破
 * 红线。按项目规矩（撞护栏按职责拆，不许压行数/挪进有余量的模块/加抑制），把这条**本来就
 * 不同轴**的输入侧搬出去，`:impl` 因此回到 ~440 行并留有余量。
 */
import rtgi_bake;   // RtgiBakeInput / RtgiInstanceGeometry / RtgiInstanceMask（clang 不给 partition 隐式 import 主接口）
import kdxstd;
import vkerror;  // Error（W-C4 把 run 的启动前置校验收进本分区，供 impl 复用）
import rtgi_probe_grid_types_generated;  // RtgiProbeGridColor（发射色的契约类型，布局两侧同源）

namespace Knodax {

/**
 * 实例几何表 / MASK 表的前提校验（M1/M1b）。与颜色表同序同长；几何项必须有可读的顶点池
 * （0 地址/0 步长会让命中处读同一顶点或空地址，而 UV 只喂 alpha-test，画面"看起来还行"）。
 * 从 `bakeInputIssue` 抽出 = 认知复杂度红线。
 *
 * 🔴 导出 = 接口分区的可见性要求（匿名 namespace 的名字是 TU 内部链接，兄弟分区 import
 * 不到）；主接口**不** `export import :input`，所以 `rtgi_bake` 的公开面一个名字都没多
 * （形态先例 = `render_graph:usage`、`rtgi_bake:dump`）。
 */
export std::optional<std::string> instanceTableIssue(const RtgiBakeInput& input) {
	if (input.instanceGeometries.size() != input.instanceCount)
		return fmt::format("实例 {} / 几何 {}：几何表长度须等于 TLAS 实例数",
			input.instanceCount, input.instanceGeometries.size());
	if (input.instanceMasks.size() != input.instanceCount)
		return fmt::format("实例 {} / MASK {}：MASK 表长度须等于 TLAS 实例数",
			input.instanceCount, input.instanceMasks.size());
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		const auto& g = input.instanceGeometries[i];
		if (g.vertexAddress == 0u || g.vertexStride == 0u)
			return fmt::format("实例 {}：顶点地址 0x{:x} / 步长 {}（命中处无法取 UV）", i,
				g.vertexAddress, g.vertexStride);
	}
	return {};
}

/**
 * @brief 烘焙输入的**前提**校验，返回 nullptr 表示可烘。
 *
 * 判据不是"参数好不好看"，而是"这次烘焙的产物有没有意义"：格点阵退化（某维 <2 就没有第二个
 * 格点，采样与三线性插值都无定义）、射线数越界（0 条 = 全零 SH 却仍写盘出"看起来有数"的产物）、
 * 颜色表与 TLAS 实例数不等（命中槽位查到的颜色会串到别的实例）——三类都在 GPU 上跑不出错，
 * 只会静默产出坏数据，所以在下发前拦掉。
 *
 * 🔴 **颜色表长度 = TLAS 实例数这条不变量还被实时侧依赖**：`restir_init.comp.slang` 拿
 * `CommittedInstanceIndex()` 直接查 `g_colors`，其"不越界是构造性保证的、不需要 push 里带上界"
 * 的论证第二环就是本函数（第一环 = `CommittedInstanceIndex()` 的定义域，第三环 = 装配层用
 * `RtAssembly::tlasWorldMatrices().size()` 同时喂两处）。改这条守卫要同步改那边的注释。
 *
 * @param input 待烘输入（参数、实例数、颜色表、缓冲与布局句柄）
 * @return 人类可读的问题描述；无问题返回空
 */
export std::optional<std::string> bakeInputIssue(const RtgiBakeInput& input) {
	const auto& p = input.params;
	if (p.resX < 2u || p.resY < 2u || p.resZ < 2u)
		return fmt::format("res {}x{}x{}：每维须 ≥2（含两端点格点阵）", p.resX, p.resY, p.resZ);
	if (p.raysPerProbe == 0u || p.raysPerProbe > (1u << 20))
		return fmt::format("rays_per_probe {}：须 ∈ [1, 2^20]", p.raysPerProbe);
	if (input.instanceCount == 0u || input.instanceColors.size() != input.instanceCount)
		return fmt::format("实例 {} / 颜色 {}：颜色表长度须等于 TLAS 实例数",
			input.instanceCount, input.instanceColors.size());
	if (input.instanceTransforms.size() != input.instanceCount)
		return fmt::format("实例 {} / 变换 {}：TLAS 世界矩阵表长度须等于实例数（W-C4 缓存键输入）",
			input.instanceCount, input.instanceTransforms.size());
	// M1/M1b：几何表与 MASK 表都要与颜色表同序同长（细节见 instanceTableIssue）。
	if (auto issue = instanceTableIssue(input); issue.has_value())
		return issue;
	if (!(p.aabbMax.x > p.aabbMin.x) || !(p.aabbMax.y > p.aabbMin.y)
	    || !(p.aabbMax.z > p.aabbMin.z))
		return "AABB 逐分量须 max > min";
	if (!(input.tMax > 0.0f))
		return fmt::format("tMax {:.1f}：须 > 0", input.tMax);
	// 多弹射修正轮数上界：超了硬失败并点名（不在配置层静默截断——那种"看起来收敛"的
	// 假读数比拒绝更难查）。合法域住在 rtgi_bake 主接口的 gridFieldIterationsValid。
	if (!gridFieldIterationsValid(input.fieldIterations))
		return fmt::format("fieldIterations {}：须 ∈ [0, {}]（上界 = rtgi_bake.cppm::kMaxGridFieldIterations）",
			input.fieldIterations, kMaxGridFieldIterations);
	if (input.skyHdrPath.empty())
		return "skyHdrPath 为空：miss 射线必须有天空回落（回落成 0 = 天空那一次弹射消失）";
	return {};
}

/**
 * W-C4：`RtgiBake::run` 的启动前置校验（门位 / 二次调用 / TLAS 地址 / 输入合法性）。
 * 从 `:impl` 抽到本输入分区的理由 = 失效形态与 `bakeInputIssue` 同轴（放过坏输入/错误状态），
 * 且把 `run` 的代码行/认知复杂度压回护栏下；返回空 = 可烘。
 * @param rtgiEnabled 构造期门位（`DeviceContext::rtgiEnabled()` 快照）
 * @param initialized 本对象是否已成功烘过（一次性契约）
 * @param input 烘焙输入
 * @return 有值 = 首个硬失败（含 ErrorCode）；无值 = 通过
 */
export std::optional<Error> bakePreflightError(bool rtgiEnabled, bool initialized,
	const RtgiBakeInput& input) {
	if (!rtgiEnabled)
		return Error{ErrorCode::FeatureUnavailable,
			"rtgi: 门关态调用 RtgiBake::run——设备未启用 accelerationStructure"};
	if (initialized)
		return Error{ErrorCode::VulkanError,
			"rtgi: RtgiBake::run 被调用第二次——网格烘焙是启动期一次性，每帧化是形式 2 的事"};
	if (input.tlasAddress == 0u)
		return Error{ErrorCode::VulkanError,
			"rtgi: 网格烘焙输入 tlasAddress 为 0——buildTlas 没跑或没登记 TLAS 设备地址"};
	if (const auto issue = bakeInputIssue(input); issue.has_value())
		return Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 网格烘焙输入非法（{}）", *issue)};
	return {};
}

/**
 * 实例号 → 命中发射色（决定 C：`baseColor`，线性域）+ 🔴 验证通道的覆盖
 * （`rtgi.debug_emit_rgb_cycle`，刀 5b）。
 *
 * 单独成函数有两个理由，第二个是硬的：一是"发射色怎么来的"本来就是一件事，混在 `prepare`
 * 的 buffer 装配里会让两件事一起变长；二是注入分支（`if` + 三个三元）把 `prepare` 的认知
 * 复杂度推到 26 > 15、代码行 122 > 120——**护栏点名了，按职责拆，不是找空位**。
 *
 * 注入的用途 = 把"资产没颜色"与"发射色通路坏了"这两个**读数同形**的假设分开：出厂 bistro
 * 实测系数三通道逐位相同（0/256 枚非灰），光看它分不出是哪一种。默认关 = 交付路径逐字节不变。
 * 全文 → `RtgiBakeInput::debugEmitRgbCycle` 声明处。
 */
export std::vector<RtgiProbeGridColor> resolveEmitColors(const RtgiBakeInput& input) {
	std::vector<RtgiProbeGridColor> colors(input.instanceCount);
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		if (input.debugEmitRgbCycle) {
			const float r = (i % 3u == 0u) ? 1.0f : 0.0f;
			const float g = (i % 3u == 1u) ? 1.0f : 0.0f;
			const float b = (i % 3u == 2u) ? 1.0f : 0.0f;
			colors[i] = RtgiProbeGridColor{
				.r = r, .g = g, .b = b, .pad = 0.0f,
				.diffuseR = r, .diffuseG = g, .diffuseB = b,
				.specR = 0.0f, .specG = 0.0f, .specB = 0.0f,
				.roughness = 1.0f, .transmission = 0.0f,
				.surfaceModel = 0u, .behaviorFlags = 0u,
				.metallicFactor = 0.0f, .roughnessFactor = 1.0f, .ior = 1.0f,
				.wetAmount = 0.0f, .wetThickness = 0.0f,
				.wetAbsorptionR = 0.0f, .wetAbsorptionG = 0.0f, .wetAbsorptionB = 0.0f,
				.wetIor = 0.0f, .wetRoughness = 0.0f};
			continue;
		}
		colors[i] = input.instanceColors[i];
	}
	return colors;
}

}  // namespace Knodax
