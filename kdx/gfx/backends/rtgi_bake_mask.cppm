module;
// 本分区无 GMF 头：输入输出全是 std 值类型（直方图/平面/记录），一个 Vulkan 类型都不碰。
export module rtgi_bake:mask;

/**
 * rtgi_bake 的 **MASK alpha 自检分区**（M1b 第二刀，2026-11-01）。
 *
 * 这条缝按**失效形态**切：`:impl` 坏在"GPU 上怎么烘"（分配/barrier/提交），`:dump` 坏在
 * "产物怎么变成判据载体"（IO/文件名/汇总口径），本分区坏在**判据本身**（采样规则与 shader
 * 不一致、分母算错、把"没判"当"通过"）。它纯 CPU、单测直接打（`tests/test_rtgi_bake.cppm`），
 * 不需要设备也不需要窗口。
 */
import rtgi_probe_grid_types_generated;  // RtgiProbeGridUV（逐射线 UV 记录）
import kdxstd;

namespace Knodax {

/**
 * 每实例的命中纹理输入（M1b：命中处的 alpha-test + albedo 纹理采样）。与颜色/几何表同序。
 * `textureId` = baseColorTexture 纹理段 id（无纹理 = `0xFFFFFFFF`：MASK 按不透明算、
 * 命中面 albedo 按白 texel 回落 factor-only）。
 * 住本分区（而非主接口）是为了断开「主接口 re-export 分区、分区又 import 主接口」的环。
 */
export struct RtgiInstanceMask {
	uint32_t textureId = 0;       ///< baseColorTexture 纹理段 id（MASK alpha-test + 命中 albedo）
	uint32_t ormTextureId = 0xFFFFFFFFu;  ///< metallicRoughnessTexture 纹理段 id（0xFFFFFFFF = 白回落）
	float alphaCutoff = 0.5f;
	bool isMask = false;
	/**
	 * CPU 侧算出的「该图 alpha 低于 cutoff 的像素比例」（M1b 对拍用；-1 = 没算/无纹理）。
	 * 🔴 它不进烘焙（GPU 不需要），只随记账落盘——给人工归因当粗参考。**不是判据**：
	 * 实测自然离散有 −20…+10 个百分点（命中密度在 UV 上不均匀），宽到能容下它的带容不下错误。
	 */
	float alphaBelow = -1.0f;
};

/**
 * MASK 纹理的 **CPU 侧 alpha 平面**（1B/texel，行主序；与 GPU 侧纹理同一份解码结果）。
 * 存在的理由只有一个：自检要有第二份数据。拿 GPU 的采样结果去比 GPU 的判定是恒真。
 */
export struct RtgiMaskAlphaMap {
	uint32_t textureId = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<uint8_t> alpha;
};

/**
 * MASK alpha 自检的读数（判据 = `violations == 0` 且 `skipped == 0`）。
 */
export struct MaskAlphaCheck {
	uint64_t acceptedRays = 0;   ///< 命中 MASK 实例并被接受的射线数（分母）
	uint64_t violations = 0;     ///< 其中按 CPU 副本**应当**被拒绝的次数
	uint64_t skipped = 0;        ///< 缺 alpha 平面（没算直方图）而跳过判定的射线数
	uint32_t firstInstance = 0;  ///< 首条违例的实例（violations > 0 时可归因）
	float firstU = 0.0f;
	float firstV = 0.0f;
	float firstAlpha = 0.0f;
};

namespace {

/**
 * 按 shader **同一规则**在 CPU 副本上取一个 texel 的 alpha：`frac` 环绕 + 最近邻 + 钳制
 * （GPU 侧是 `Load`，无 sampler、无过滤）。任一处口径不同都会在自检上炸出来——这正是它
 * 想要的灵敏度，所以这段不允许"顺手优化"成双线性。
 * @param map alpha 平面 @param u/v 命中处 UV @return alpha ∈ [0,1]
 */
float sampleMaskAlpha(const RtgiMaskAlphaMap& map, float u, float v) {
	const float wx = u - std::floor(u);
	const float wy = v - std::floor(v);
	const auto w = static_cast<int>(map.width);
	const auto h = static_cast<int>(map.height);
	const int px = std::clamp(static_cast<int>(wx * static_cast<float>(map.width)), 0, w - 1);
	const int py = std::clamp(static_cast<int>(wy * static_cast<float>(map.height)), 0, h - 1);
	const size_t idx = static_cast<size_t>(py) * map.width + static_cast<size_t>(px);
	return static_cast<float>(map.alpha[idx]) / 255.0f;
}

/** 该实例是否参与自检（MASK 材质且有纹理 id——无纹理的 MASK 在 shader 侧也不进 alpha-test）。 */
bool maskCheckable(const RtgiInstanceMask& m) {
	return m.isMask && m.textureId != 0xFFFFFFFFu;
}

}  // namespace

/**
 * **MASK alpha 自检**：把每条"被 GPU 接受"的命中射线，按它自己记下的 UV 在 CPU 侧的 alpha
 * 平面上重新采一次，断言 `alpha >= cutoff`（与 shader 同一判定式、同一 wrap/最近邻规则）。
 *
 * 为什么这条比"统计对拍"硬：实测过「逐材质实测拒绝率 vs 全图透明像素比例」，自然离散有
 * **−20 … +10 个百分点**（叶卡在簇里被遮挡的程度差很多，命中密度在 UV 上并不均匀）——那个
 * 模型不成立，宽到能容下它的带也容不下任何真错误。本函数不假设分布：**接受的表面必须不透明**。
 *
 * 实绩（判据存在的理由）：首次落地就在 bistro 上抓到 336/6950 条违例，根因是纹理下标没标
 * `NonUniformResourceIndex`（逐 lane 的值当成了波内一致），约 9% 的射线读到隔壁材质的纹理。
 *
 * 抓得住：纹理索引错位 / cutoff 读错字段 / 采样规则不一致（wrap↔clamp、像素中心偏移）/
 * 读错通道（.r 冒充 .a）/ alpha-test 根本没生效 / 非一致索引。
 * 抓不住：UV 轴翻转与旋转（记录里存的就是判定用的那个 UV，自洽）。
 * @param uv 逐射线 UV 记录（`instPlusOne` = 实例 + 1；0 = miss）
 * @param masks 逐实例 MASK 判定输入（同序）
 * @param maps 参与自检的 alpha 平面（按 textureId 查）
 * @return 计数与首条违例
 */
export MaskAlphaCheck maskAlphaSelfCheck(const std::vector<RtgiProbeGridUV>& uv,
	const std::vector<RtgiInstanceMask>& masks, const std::vector<RtgiMaskAlphaMap>& maps) {
	MaskAlphaCheck out;
	std::unordered_map<uint32_t, const RtgiMaskAlphaMap*> byId;
	for (const auto& m : maps)
		byId[m.textureId] = &m;
	for (const auto& rec : uv) {
		if (rec.instPlusOne == 0u)
			continue;  // miss
		const uint32_t inst = rec.instPlusOne - 1u;
		if (inst >= masks.size() || !maskCheckable(masks[inst]))
			continue;
		const RtgiInstanceMask& m = masks[inst];
		++out.acceptedRays;
		const auto it = byId.find(m.textureId);
		const bool hasPlane = it != byId.end()
			&& it->second->alpha.size() >= static_cast<size_t>(it->second->width) * it->second->height;
		if (!hasPlane) {
			++out.skipped;  // 没有第二份数据 ⟹ 如实记"没判"，不许当成通过
			continue;
		}
		const float a = sampleMaskAlpha(*it->second, rec.u, rec.v);
		if (a >= m.alphaCutoff)
			continue;
		if (out.violations == 0u) {
			out.firstInstance = inst;
			out.firstU = rec.u;
			out.firstV = rec.v;
			out.firstAlpha = a;
		}
		++out.violations;
	}
	return out;
}

}  // namespace Knodax
