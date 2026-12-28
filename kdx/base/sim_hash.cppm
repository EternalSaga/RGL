module;
#include <entt/entt.hpp>   // registry（只读；与 scene_context / physics_scene_types 同款 GMF include）
#include <glm/glm.hpp>     // glm::dmat4 / dvec3 / vec3 的逐分量读取

/**
 * sim_hash —— 当前模拟状态的**可复现摘要**（确定性议题 T1b-2a，kdxbase 零设备纯读）。
 *
 * ## 这条缝是什么
 *
 * 输入 = 一份 entt registry + 一枚外部步号；输出 = 64 位 FNV-1a 摘要（外加 16 位小写 hex
 * 形态）。只读 registry，不写任何组件 / ctx，不碰 GPU、不碰设备、不读墙钟。供截图
 * manifest 与回放对账回答「这两帧的**模拟状态**是不是同一个」——图像是否一致是另一条账。
 *
 * ## 为什么是这些字段
 *
 * - 域名标签 `"SIM1"` + `stepIndex`：给摘要一个域分隔，且**步号本身就是模拟状态的一部分**
 *   （同一组实体位姿在不同步号不是同一状态）；
 * - `SceneLightClock::stepIndex`（缺 ctx = 0）：灯侧读取面，动画系统每帧从 FrameTime 刷新它；
 * - `SceneSpin` / `SceneAnimation`：角度与时间相位是模拟状态，不是渲染状态——两者都已改成
 *   步号的纯函数，所以同状态同相位；
 * - 同时有 `Transform` + `MeshRef` 的实体：只取 `absolute` 的 16 个 double（逐元素
 *   `bit_cast`，**不碰 local / world，不碰 padding / 整块内存**）。`objectSlot` 是渲染侧寻址
 *   的实例槽，但这里的变换本身是模拟推进的结果；
 * - 所有 `Light`：`index` / `type` / position / direction / color / intensity / `range` /
 *   `ambient` 是可见光照状态（点光作用距离与 index 0 的场景环境项同样改画面）。
 *
 * ## 为什么排序
 *
 * entt 的 view 迭代序无跨版本 / 跨进程保证，实体插入序还会随场景档变化。摘要必须
 * **跨进程、跨场景重放稳定** ⟹ 对象按 `MeshRef.objectSlot` 升序（同槽再按 entity id 稳定化），
 * 灯按 `Light::index` 升序（同 index 再按 `entt::to_integral(entity)`）。漏排序时同一份数据
 * 换个插入序就换哈希，回放对账会假红。
 *
 * ## 为什么不是 std::hash
 *
 * `std::hash` 的实现由标准库自定义、同一份数据跨编译器 / 跨版本没有契约，而且不保证
 * 逐字节可读的写字节序。这里用固定多项式 FNV-1a 64 + **显式小端逐字节**（u32/u64 各自
 * 按低位在前写出），浮点先 `bit_cast` 成整数位模式——序列化格式写死在本模块，跨机器可复算。
 *
 * ## 明确不纳入
 *
 * 相机位姿、TAA 历史、渲染图 / pass 组合、鼠标输入、GPU 时序都**不是模拟状态**：它们是
 * 表现层（跟渲染帧走，且随视角变化）。把它们塞进来会把「同一模拟状态、不同机位」误判成
 * 状态不同；图像侧另有自己的锚，另账。
 *
 * ⚠ **边界**：本摘要只覆盖**当前可见状态**（位姿 + 相位 + 灯），不含 Jolt 内部速度 /
 * 休眠位等非可见量。两个状态即使速度不同、只要位姿与相位相同，哈希就相同——回放对账必须
 * 配合 `stepIndex` / 时间线，不能拿它当完整物理序列化。
 *
 * ## 变异红线
 *
 * M1 漏掉 `stepIndex`（函数参数那枚）→ `tests/test_sim_hash.cppm` 的「改步号哈希变」红；
 * M2 不排序、按 view 插入序遍历 → 「不同插入序同哈希」红；
 * M3 漏掉 `Transform::absolute` 的**两种形态各自会红**：整块不哈希 → 首元素用例红；
 *    只哈希首元素 `absolute[0][0]` → 非首元素 `absolute[3][2]` 用例红（= 追加变异 M4）；
 * M5 删 `range` / `ambient` 哈希 → 两条新灯用例红。
 */
export module sim_hash;

import kdxstd;
import scene_context;  // Transform / MeshRef / Light / SceneSpin / SceneAnimation / SceneLightClock

namespace Knodax {
namespace {

constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

/** FNV-1a 的单字节步：异或再乘固定素数，逐字节吃，故不依赖宿主端序。 */
inline void hashByte(uint64_t& h, uint8_t byte) {
	h = (h ^ static_cast<uint64_t>(byte)) * kFnvPrime;
}

/** 显式小端：低字节先入哈希，u32 / u64 的字节序写死，不靠机器字节序。 */
inline void hashU32(uint64_t& h, uint32_t v) {
	for (unsigned i = 0u; i < 4u; ++i)
		hashByte(h, static_cast<uint8_t>((v >> (8u * i)) & 0xffu));
}

/** 与 hashU32 同式，八字节低位先入。 */
inline void hashU64(uint64_t& h, uint64_t v) {
	for (unsigned i = 0u; i < 8u; ++i)
		hashByte(h, static_cast<uint8_t>((v >> (8u * i)) & 0xffu));
}

/** 浮点一律哈希**位模式**（+0/−0/NaN/次正规都区分），不做数值归一化。 */
inline void hashFloat(uint64_t& h, float v) {
	hashU32(h, std::bit_cast<uint32_t>(v));
}

/** double 位模式（16 个 absolute 元素逐元素走这里，不哈希整块内存）。 */
inline void hashDouble(uint64_t& h, double v) {
	hashU64(h, std::bit_cast<uint64_t>(v));
}

/** vec3 三分量按 x/y/z 显式入哈希。 */
inline void hashVec3(uint64_t& h, const glm::vec3& v) {
	for (unsigned i = 0u; i < 3u; ++i)
		hashFloat(h, v[i]);
}

/** dvec3 三分量按 x/y/z 显式入哈希（灯 position 在绝对层）。 */
inline void hashDVec3(uint64_t& h, const glm::dvec3& v) {
	for (unsigned i = 0u; i < 3u; ++i)
		hashDouble(h, v[i]);
}

/** 先收齐再排序：view 迭代序不可当契约（见文件头「为什么排序」）。 */
struct ObjectEntry {
	uint32_t slot;
	entt::entity entity;
	const Transform* transform;
};

/** 同理，灯的排序键 = (index, entity id)。 */
struct LightEntry {
	uint32_t index;
	entt::entity entity;
	const Light* light;
};

/** entity → 稳定整数 id（同键排序的最后一道稳定化）。 */
inline uint32_t entityId(entt::entity e) {
	return entt::to_integral(e);
}

}  // namespace

/** 摘要的载体（`bits` = FNV-1a 64 最终态）。 */
export struct SimHashDetail {
	uint64_t bits;
};

/** 计算当前模拟状态摘要；只读 rg，缺 ctx 的项按「不存在」跳过（`SceneLightClock` 缺 = 0）。 */
export SimHashDetail simStateHashDetail(entt::registry& rg, uint64_t stepIndex) {
	uint64_t h = kFnvOffsetBasis;
	for (const char c : std::string_view{"SIM1"})
		hashByte(h, static_cast<uint8_t>(c));
	hashU64(h, stepIndex);  // M1：删这一行 → 步号变化用例红

	// 缺失 = 0 也要**写入**0（与「装了一枚步号 0 的钟」逐位同哈希），不能整段跳过：
	// 否则「没有灯钟」和「灯钟为 0」这两种同状态会被判成不同。
	const auto* clock = rg.ctx().find<SceneLightClock>();
	hashU64(h, clock ? clock->stepIndex : 0ull);
	if (const auto* spin = rg.ctx().find<SceneSpin>()) {
		hashU64(h, spin->stepIndex);
		hashFloat(h, spin->angle);
	}
	if (const auto* anim = rg.ctx().find<SceneAnimation>()) {
		hashU64(h, anim->stepIndex);
		hashFloat(h, anim->time);
	}

	std::vector<ObjectEntry> objects;
	auto objectView = rg.view<const Transform, const MeshRef>();
	objectView.each([&](entt::entity e, const Transform& tf, const MeshRef& ref) {
		objects.push_back({ref.objectSlot, e, &tf});
	});
	std::sort(objects.begin(), objects.end(), [](const ObjectEntry& a, const ObjectEntry& b) {
		if (a.slot != b.slot)
			return a.slot < b.slot;
		return entityId(a.entity) < entityId(b.entity);
	});
	for (const auto& entry : objects) {
		hashU32(h, entry.slot);
		for (unsigned c = 0u; c < 4u; ++c) {
			for (unsigned r = 0u; r < 4u; ++r)
				hashDouble(h, entry.transform->absolute[c][r]);  // M3/M4：整块删 / 只留 [0][0] 各自红
		}
	}

	std::vector<LightEntry> lights;
	auto lightView = rg.view<const Light>();
	lightView.each([&](entt::entity e, const Light& light) {
		lights.push_back({light.index, e, &light});
	});
	std::sort(lights.begin(), lights.end(), [](const LightEntry& a, const LightEntry& b) {
		if (a.index != b.index)
			return a.index < b.index;
		return entityId(a.entity) < entityId(b.entity);  // M2：删排序 → 顺序无关用例红
	});
	for (const auto& entry : lights) {
		const Light& light = *entry.light;
		hashU32(h, light.index);
		hashU32(h, light.type);
		hashDVec3(h, light.position);
		hashVec3(h, light.direction);
		hashVec3(h, light.color);
		hashFloat(h, light.intensity);
		hashFloat(h, light.range);       // M5：删这两行 → range / ambient 用例红
		hashVec3(h, light.ambient);
	}
	return {h};
}

/** 摘要的整数形态（供需要位比较的消费方）。 */
export uint64_t simStateHashU64(entt::registry& rg, uint64_t stepIndex) {
	return simStateHashDetail(rg, stepIndex).bits;
}

/** 摘要的 manifest 形态：16 位小写 hex（高位在前）。 */
export std::string simStateHash(entt::registry& rg, uint64_t stepIndex) {
	const uint64_t bits = simStateHashU64(rg, stepIndex);
	constexpr char kDigits[] = "0123456789abcdef";
	std::string out(16u, '0');
	for (unsigned i = 0u; i < 16u; ++i)
		out[15u - i] = kDigits[(bits >> (4u * i)) & 0xfull];
	return out;
}

}  // namespace Knodax
