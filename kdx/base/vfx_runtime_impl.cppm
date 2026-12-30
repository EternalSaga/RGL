module;

/**
 * vfx_runtime 的实现分区（`module vfx_runtime:impl;`）。
 *
 * 职责 = 实例/槽位/表这半：粒子池区间分配器、emitter 持久槽与世代、描述符缓存、每帧推进
 * （rate 余数 + burst 跨越 → 生成指令）、三张 GPU 表的填充与上传视图。纯数学（积分、跨越
 * 计数、仿射合成、LUT 烘焙、枚举映射、种子）在 :timeline。
 *
 * 为什么 pimpl：接口只暴露值类型与四个 API，槽表/容器细节全在这里；接口单元因此不被
 * GPU 契约之外的东西撑大。
 */

module vfx_runtime:impl;
import kdxglm;

import vfx_runtime;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import :timeline;
import :events;      // 事件跨越/闪光位置（纯函数分区，:impl 只负责追加到 pendingEvents）
import kdxstd;
import kdxlogger;
import vfx_descriptor;
import vfx_particles_types_generated;
import vfx_pool_contract;

namespace Knodax {

// 实现细节住具名命名空间而不是匿名 namespace：`VfxRuntime::Impl` 是导出类的成员
// （不是 TU 局部实体），它的成员函数签名不许暴露 TU 局部类型（-WTU-local-entity-exposure）。
namespace vfxRuntimeDetail {

/** 无效 emitter 槽（发射器表满时实例的该 emitter 不发射）。 */
constexpr uint32_t kInvalidEmitterSlot = 0xFFFFFFFFu;

/** LUT 每 emitter 的键数（三通道 × 采样数；与 VfxLutKey 表的固定划分一致）。 */
constexpr uint32_t kLutKeysPerEmitter = kVfxLutChannels * kVfxLutSamples;

/** 软粒子衰减距离（米）的 CPU 基准值。GPU 契约 schema 已有 `softDistance` 字段
 *  （`vfx_particles_schema.lua`），但 sidecar 键与 CPU 可调路径尚未接：本文件仍写这个
 *  具名常量到 `VfxEmitterGpu.softDistance` 的唯一写入点，真正可调时改成从描述符取值。 */
constexpr float kSoftDistanceMeters = 0.5f;

/** 粒子池区间（半开 [begin, end)）。 */
struct SlotInterval {
	uint32_t begin = 0;
	uint32_t end = 0;
};

/** 一条 emitter 的实例内状态。 */
struct EmitterRuntime {
	uint32_t tableSlot = kInvalidEmitterSlot;  ///< emitter 表持久槽
	uint32_t lutBase = 0;                       ///< LUT 区起点 = tableSlot × 48
	double pending = 0.0;                       ///< rate 积分的小数余数（跨帧累加，不丢不多）
};

/** 一个播放中的效果实例。 */
struct Instance {
	uint64_t handle = 0;
	const VfxDescriptor* descriptor = nullptr;
	VfxAnchors anchors;
	double rawTime = 0.0;   ///< 未回卷展示时间（loop 的 burst epoch 数学用）
	uint32_t frameIndex = 0;  ///< 实例内帧号（种子的确定性输入）
	SlotInterval slots;      ///< 粒子池预留区间
	uint32_t slotCursor = 0;  ///< 区间内环形游标（跨 emitter 依次分配）
	uint32_t frameEmitted = 0;  ///< 本帧已分配粒子数（实例预算）
	std::vector<EmitterRuntime> emitters;
	bool finished = false;   ///< 已到 oneshot 末尾（下一帧开头回收）
	uint32_t warnMask = 0;   ///< warn-once 位
};

/** warn-once 位（掩码位，不是枚举：与 warnMask 的按位运算同域）。 */
constexpr uint32_t kWarnSpawnDropped = 1u << 0;
constexpr uint32_t kWarnCommandDropped = 1u << 1;
constexpr uint32_t kWarnEmitterDropped = 1u << 2;

}  // namespace vfxRuntimeDetail

using vfxRuntimeDetail::EmitterRuntime;
using vfxRuntimeDetail::Instance;
using vfxRuntimeDetail::SlotInterval;
using vfxRuntimeDetail::kInvalidEmitterSlot;
using vfxRuntimeDetail::kLutKeysPerEmitter;
using vfxRuntimeDetail::kSoftDistanceMeters;
using vfxRuntimeDetail::kWarnCommandDropped;
using vfxRuntimeDetail::kWarnEmitterDropped;
using vfxRuntimeDetail::kWarnSpawnDropped;

/** 全部状态（定义在实现分区，接口只见 pimpl 指针）。 */
struct VfxRuntime::Impl {
	std::string descriptorDir;
	std::map<std::string, VfxDescriptor, std::less<>> descriptors;  ///< id → 已校验描述符
	std::vector<Instance> instances;                                ///< 播放序
	uint64_t nextHandle = 1;

	// 粒子池区间分配器（最小地址优先；释放即合并）。
	std::vector<SlotInterval> freeIntervals;
	// emitter 持久槽与世代（槽号跨帧稳定：粒子的 emitterIndex 指向它）。
	std::vector<uint32_t> freeEmitterSlots;
	std::array<uint32_t, kVfxMaxEmitters> emitterGeneration{};
	std::array<VfxEmitterGpu, kVfxMaxEmitters> emitterTable{};
	std::array<VfxLutKey, kVfxLutMaxKeys> lutTable{};

	// 每帧容器（update 重填）。
	std::vector<VfxSpawnCommand> spawnCommands;
	std::vector<VfxDrawBatch> drawBatches;
	VfxFrameOutput output;
	double lastDt = 0.0;
	glm::dvec3 lastRenderOrigin{0.0};

	// 展示时钟（runtime 级）与待取事件（drainEvents 取走即清空）。
	bool pausedClock = false;
	double clockScale = 1.0;
	VfxEvents pendingEvents;

	Impl(std::string dir) : descriptorDir(std::move(dir)) {
		freeIntervals.push_back(SlotInterval{0, kVfxMaxParticles});
		freeEmitterSlots.reserve(kVfxMaxEmitters);
		for (uint32_t i = 0; i < kVfxMaxEmitters; ++i)
			freeEmitterSlots.push_back(i);  // 升序；取号从头部 = 最小号优先（确定性）
		spawnCommands.reserve(kVfxMaxSpawnCommands);
		drawBatches.reserve(16);
	}

	// ── 槽位 ────────────────────────────────────────────────────────────────
	/** @return 足够大的最小空闲区间起点；不够 = nullopt（调用方记账，不越界）。 */
	std::optional<SlotInterval> allocateSlots(uint32_t count) {
		for (auto it = freeIntervals.begin(); it != freeIntervals.end(); ++it) {
			if (it->end - it->begin < count)
				continue;
			const SlotInterval got{it->begin, it->begin + count};
			it->begin += count;
			if (it->begin == it->end)
				freeIntervals.erase(it);
			return got;
		}
		return std::nullopt;
	}

	/** 归并一段区间（保持升序并与相邻段合并，分配器状态不随历史碎片化）。 */
	void releaseSlots(SlotInterval freed) {
		auto it = freeIntervals.begin();
		while (it != freeIntervals.end() && it->begin < freed.begin)
			++it;
		it = freeIntervals.insert(it, freed);
		// 与后继合并
		if (it + 1 != freeIntervals.end() && it->end == (it + 1)->begin) {
			it->end = (it + 1)->end;
			freeIntervals.erase(it + 1);
		}
		// 与前驱合并
		if (it != freeIntervals.begin() && (it - 1)->end == it->begin) {
			(it - 1)->end = it->end;
			freeIntervals.erase(it);
		}
	}

	/** @return 最小空闲 emitter 槽；满 = kInvalidEmitterSlot。分配即换世代。 */
	uint32_t acquireEmitterSlot() {
		if (freeEmitterSlots.empty())
			return kInvalidEmitterSlot;
		const uint32_t slot = freeEmitterSlots.front();  // 升序列表头 = 最小号（确定性）
		freeEmitterSlots.erase(freeEmitterSlots.begin());
		++emitterGeneration[slot];
		return slot;
	}

	/** 归还 emitter 槽：先换世代（旧粒子立刻失配），再把其它字段清零。 */
	void releaseEmitterSlot(uint32_t slot) {
		if (slot == kInvalidEmitterSlot)
			return;
		++emitterGeneration[slot];
		VfxEmitterGpu fresh{};
		fresh.generation = emitterGeneration[slot];
		emitterTable[slot] = fresh;
		freeEmitterSlots.push_back(slot);
		std::sort(freeEmitterSlots.begin(), freeEmitterSlots.end());
	}

	// ── 描述符 ──────────────────────────────────────────────────────────────
	/** 懒加载并缓存；失败 = 点名 id 与路径的错误串（不静默回落）。 */
	std::expected<const VfxDescriptor*, std::string> descriptorFor(std::string_view id) {
		if (auto it = descriptors.find(id); it != descriptors.end())
			return &it->second;
		const std::string path = descriptorDir + "/" + std::string(id) + ".kdx.lua";
		auto loaded = loadVfxDescriptorFile(path);
		if (!loaded)
			return std::unexpected("vfx: effect '" + std::string(id)
				+ "' descriptor load failed: " + loaded.error());
		auto [it, inserted] = descriptors.emplace(std::string(id), std::move(*loaded));
		(void)inserted;
		return &it->second;
	}

	// ── 事件发射 ────────────────────────────────────────────────────────────
	/** 在窗口 `(prev,cur]` 内发射 marker 跨越与 light_flash 事件（纯函数在 :events）。 */
	void advanceEvents(const Instance& inst, double prev, double cur) {
		vfxEvents::emitCrossings(*inst.descriptor, inst.handle, inst.anchors, prev, cur,
			pendingEvents);
	}

	// ── 实例生命周期 ─────────────────────────────────────────────────────────
	/** 起实例：领区间 + 领 emitter 槽 + 烘 LUT。失败在调用方转成 expected。 */
	std::expected<uint64_t, std::string> startInstance(const VfxDescriptor& descriptor,
		const VfxAnchors& anchors) {
		auto slots = allocateSlots(static_cast<uint32_t>(descriptor.maxParticles));
		if (!slots)
			return std::unexpected("vfx: effect '" + descriptor.id + "' 粒子池耗尽（预算 "
				+ std::to_string(descriptor.maxParticles) + "，池 " + std::to_string(kVfxMaxParticles)
				+ "）");
		Instance inst;
		inst.handle = nextHandle++;
		inst.descriptor = &descriptor;
		inst.anchors = anchors;
		inst.slots = *slots;
		inst.emitters.resize(descriptor.emitters.size());
		uint32_t dropped = 0;
		for (size_t e = 0; e < descriptor.emitters.size(); ++e) {
			EmitterRuntime& er = inst.emitters[e];
			er.tableSlot = acquireEmitterSlot();
			if (er.tableSlot == kInvalidEmitterSlot) {
				++dropped;
				continue;
			}
			er.lutBase = er.tableSlot * kLutKeysPerEmitter;
			VfxEmitterGpu& entry = emitterTable[er.tableSlot];
			entry = VfxEmitterGpu{};
			entry.generation = emitterGeneration[er.tableSlot];
			entry.sizeLutOffset = er.lutBase;
			entry.sizeLutCount = kVfxLutSamples;
			entry.colorLutOffset = er.lutBase + kVfxLutSamples;
			entry.colorLutCount = kVfxLutSamples;
			entry.spinLutOffset = er.lutBase + 2u * kVfxLutSamples;
			entry.spinLutCount = descriptor.emitters[e].overLife.spin
				? kVfxLutSamples : 0u;
			vfxTimeline::bakeScalarCurve(descriptor.emitters[e].overLife.size,
				lutTable.data() + er.lutBase);
			vfxTimeline::bakeColorCurve(descriptor.emitters[e].overLife.color,
				lutTable.data() + er.lutBase + kVfxLutSamples);
			if (descriptor.emitters[e].overLife.spin)
				vfxTimeline::bakeScalarCurve(*descriptor.emitters[e].overLife.spin,
					lutTable.data() + er.lutBase + 2u * kVfxLutSamples);
		}
		if (dropped > 0) {
			inst.warnMask |= kWarnEmitterDropped;
			if (auto* lg = KDXLogger::getInstance())
				lg->warn("vfx: '{}' 有 {} 个发射器因 emitter 表满而未起（{} / {}）",
					descriptor.id, dropped, descriptor.emitters.size(), kVfxMaxEmitters);
		}
		instances.push_back(std::move(inst));
		return instances.back().handle;
	}

	/** 回收实例的粒子区间与 emitter 槽（世代递增 ⟹ 旧粒子下一帧被 shader 丢弃）。 */
	void releaseInstance(const Instance& inst) {
		releaseSlots(inst.slots);
		for (const EmitterRuntime& er : inst.emitters)
			releaseEmitterSlot(er.tableSlot);
	}

	// ── 每帧推进 ────────────────────────────────────────────────────────────
	/**
	 * 一条 emitter 本帧要生成的粒子数 → 拆成生成指令（受实例预算与命令表容量约束）。
	 * @param inst       实例
	 * @param emitter    实例内 emitter 下标
	 * @param er         emitter 运行时状态
	 * @param want       本帧期望粒子数（rate 积分整数部分 + burst）
	 * @param sampleTime 本帧发射器变换的采样时刻（未回卷；同帧多批共用 ⟹ ≤1 帧相位差）
	 */
	void emitParticles(Instance& inst, uint32_t emitter, EmitterRuntime& er, uint32_t want,
		double sampleTime) {
		if (want == 0 || er.tableSlot == kInvalidEmitterSlot)
			return;
		const uint32_t budget = inst.slots.end - inst.slots.begin;
		uint32_t room = inst.frameEmitted < budget ? budget - inst.frameEmitted : 0u;
		uint32_t n = std::min(want, room);
		if (n < want) {
			output.spawnDropped += want - n;
			inst.warnMask |= kWarnSpawnDropped;
		}
		uint32_t sequence = 0;
		while (n > 0) {
			if (spawnCommands.size() >= kVfxMaxSpawnCommands) {
				output.commandDropped += n;
				inst.warnMask |= kWarnCommandDropped;
				break;
			}
			if (inst.slotCursor >= budget)
				inst.slotCursor = 0;
			const uint32_t chunk = std::min(n, budget - inst.slotCursor);
			const bool loop = inst.descriptor->mode == VfxMode::Loop;
			const double st = vfxSampleTime(VfxTimeDomain::EffectTime, sampleTime,
				inst.descriptor->duration, loop);
			const vfxTimeline::EmitterAffine affine = vfxTimeline::composeEmitterAffine(
				inst.descriptor->emitters[emitter], st, inst.descriptor->duration, loop,
				inst.anchors, lastRenderOrigin);
			VfxSpawnCommand cmd{};
			cmd.dstSlotBase = inst.slots.begin + inst.slotCursor;
			cmd.count = chunk;
			cmd.emitterIndex = er.tableSlot;
			cmd.seed = vfxTimeline::seedHash(inst.handle, inst.frameIndex, emitter, sequence++);
			cmd.c0 = glm::vec4{glm::vec3{affine.c0}, 0.0f};
			cmd.c1 = glm::vec4{glm::vec3{affine.c1}, 0.0f};
			cmd.c2 = glm::vec4{glm::vec3{affine.c2}, 0.0f};
			cmd.c3 = glm::vec4{glm::vec3{affine.c3}, 1.0f};
			spawnCommands.push_back(cmd);
			inst.slotCursor = (inst.slotCursor + chunk) % budget;
			inst.frameEmitted += chunk;
			n -= chunk;
		}
	}

	/** 一帧的 rate/burst 求值：先积分（余数累加），再跨 marker。 */
	void advanceEmitters(Instance& inst, double prev, double cur) {
		const VfxDescriptor& descriptor = *inst.descriptor;
		const bool loop = descriptor.mode == VfxMode::Loop;
		const double end = loop ? cur : std::min(cur, descriptor.duration);
		for (uint32_t e = 0; e < descriptor.emitters.size(); ++e) {
			const VfxEmitter& src = descriptor.emitters[e];
			EmitterRuntime& er = inst.emitters[e];
			double expected = 0.0;
			if (src.emitRate)
				expected = vfxTimeline::integrateRateWindow(*src.emitRate, prev, end,
					descriptor.duration, loop);
			for (const VfxBurst& burst : src.bursts) {
				const uint64_t crossed = vfxTimeline::countBurstCrossings(burst.at, prev, end,
					descriptor.duration, loop);
				expected += static_cast<double>(crossed) * static_cast<double>(burst.count);
			}
			er.pending += expected;
			const double whole = std::floor(er.pending + 1e-9);  // 浮点噪声不吞整颗
			er.pending = std::max(0.0, er.pending - whole);
			const uint32_t count = whole >= static_cast<double>(0xFFFFFFFFu)
				? 0xFFFFFFFFu : static_cast<uint32_t>(whole);
			emitParticles(inst, e, er, count, cur);
		}
	}

	/** 把 emitter 槽位上界（含空洞）与 LUT 高水位刷新进 output。 */
	void refreshHighWater() {
		uint32_t emitterHigh = 0;
		uint32_t lutHigh = 0;
		uint32_t base = kVfxMaxParticles;
		uint32_t end = 0;
		for (const Instance& inst : instances) {
			base = std::min(base, inst.slots.begin);
			end = std::max(end, inst.slots.end);
			for (const EmitterRuntime& er : inst.emitters) {
				if (er.tableSlot == kInvalidEmitterSlot)
					continue;
				emitterHigh = std::max(emitterHigh, er.tableSlot + 1u);
				lutHigh = std::max(lutHigh, er.lutBase + kLutKeysPerEmitter);
			}
			drawBatches.push_back(VfxDrawBatch{
				.taskBase = inst.slots.begin,
				.particleCount = inst.slots.end - inst.slots.begin,
				.emitterCount = 0,  // 先填区间；emitterCount 统一在循环后补（表长全局一致）
			});
		}
		output.emitterCount = emitterHigh;
		output.lutValidCount = lutHigh;
		output.particleBase = instances.empty() ? 0u : base;
		output.particleCount = instances.empty() ? 0u : end - base;
		for (VfxDrawBatch& batch : drawBatches)
			batch.emitterCount = emitterHigh;
	}

	/** 逐活动实例逐 emitter 重写 VfxEmitterGpu（时间变化量按本帧展示时间采样）。 */
	void fillEmitterTable() {
		for (const Instance& inst : instances) {
			const VfxDescriptor& descriptor = *inst.descriptor;
			const bool loop = descriptor.mode == VfxMode::Loop;
			const double st = vfxSampleTime(VfxTimeDomain::EffectTime, inst.rawTime,
				descriptor.duration, loop);
			for (uint32_t e = 0; e < descriptor.emitters.size(); ++e) {
				const EmitterRuntime& er = inst.emitters[e];
				if (er.tableSlot == kInvalidEmitterSlot)
					continue;
				const VfxEmitter& src = descriptor.emitters[e];
				VfxEmitterGpu& out = emitterTable[er.tableSlot];
				out.gravity = glm::vec3{src.gravity};
				out.drag = static_cast<float>(src.drag);
				out.spreadDir = glm::vec3{src.spread.direction};
				out.spreadAngleDeg = static_cast<float>(src.spread.angle);
				out.spreadRadius = static_cast<float>(src.spread.radius);
				out.speed = static_cast<float>(evalVfxScalar(src.speed, st));
				out.lifetime = static_cast<float>(evalVfxScalar(src.lifetime, st));
				out.baseSize = 1.0f;
				out.softDistance = kSoftDistanceMeters;
				out.material = vfxTimeline::materialCode(src.material);
				out.shape = vfxTimeline::shapeCode(src.shape);
				out.generation = emitterGeneration[er.tableSlot];
				out.flags = (src.soft ? kVfxEmitterFlagSoft : 0u)
					| (src.blend == VfxBlend::Alpha ? kVfxEmitterFlagAlphaBlend : 0u);
				out.pad0 = 0u;
			}
		}
	}

	/** 每帧 diag：warn-once（KDXLogger；报过就清位，不每帧刷屏）。 */
	void reportDrops(Instance& inst) {
		if (inst.warnMask == 0)
			return;
		if (auto* lg = KDXLogger::getInstance()) {
			if (inst.warnMask & kWarnSpawnDropped)
				lg->warn("vfx: '{}' 本帧生成数超过实例预算 maxParticles，超出部分已丢弃",
					inst.descriptor->id);
			if (inst.warnMask & kWarnCommandDropped)
				lg->warn("vfx: '{}' 生成指令超过命令表容量 {}，超出部分已丢弃",
					inst.descriptor->id, kVfxMaxSpawnCommands);
		}
		inst.warnMask = 0;
	}

	/** 推进一帧（契约见接口 update 的注释）。 */
	void update(double dt, const glm::dvec3& renderOrigin) {
		const double clamped = std::max(dt, 0.0);
		lastDt = pausedClock ? 0.0 : clamped * clockScale;
		lastRenderOrigin = renderOrigin;
		// ① 上一帧到期的实例先回收（它已经在上一帧画过最后一批粒子）。
		for (auto it = instances.begin(); it != instances.end();) {
			if (!it->finished) {
				++it;
				continue;
			}
			releaseInstance(*it);
			it = instances.erase(it);
		}
		// ② 本帧容器复位。
		spawnCommands.clear();
		drawBatches.clear();
		output.spawnDropped = 0;
		output.commandDropped = 0;
		output.emitterDropped = 0;
		// ③ 逐实例推进展示时间并发射。
		for (Instance& inst : instances) {
			inst.frameEmitted = 0;
			const double prev = inst.rawTime;
			const double cur = prev + lastDt;
			advanceEvents(inst, prev, cur);
			advanceEmitters(inst, prev, cur);
			inst.rawTime = cur;
			++inst.frameIndex;
			if (inst.descriptor->mode == VfxMode::OneShot && cur >= inst.descriptor->duration)
				inst.finished = true;
			reportDrops(inst);
		}
		// ④ 刷新 GPU 表与上传视图。
		fillEmitterTable();
		refreshHighWater();
		output.spawnCommands = spawnCommands;
		output.emitters = std::span<const VfxEmitterGpu>{emitterTable.data(), output.emitterCount};
		output.lut = std::span<const VfxLutKey>{lutTable.data(), output.lutValidCount};
		output.drawBatches = drawBatches;
		output.dtSeconds = static_cast<float>(lastDt);
	}
};

VfxRuntime::VfxRuntime(std::string descriptorDir)
	: impl(std::make_unique<Impl>(std::move(descriptorDir))) {}

VfxRuntime::~VfxRuntime() = default;

std::expected<uint64_t, std::string> VfxRuntime::play(std::string_view id,
	const VfxAnchors& anchors) {
	auto descriptor = impl->descriptorFor(id);
	if (!descriptor)
		return std::unexpected(std::move(descriptor.error()));
	return impl->startInstance(**descriptor, anchors);
}

bool VfxRuntime::setAnchors(uint64_t handle, const VfxAnchors& anchors) {
	for (Instance& inst : impl->instances) {
		if (inst.handle != handle)
			continue;
		inst.anchors = anchors;
		return true;
	}
	return false;
}

bool VfxRuntime::stop(uint64_t handle) {
	for (auto it = impl->instances.begin(); it != impl->instances.end(); ++it) {
		if (it->handle != handle)
			continue;
		impl->releaseInstance(*it);
		impl->instances.erase(it);
		return true;
	}
	return false;
}

bool VfxRuntime::skip(uint64_t handle) {
	for (auto it = impl->instances.begin(); it != impl->instances.end(); ++it) {
		if (it->handle != handle)
			continue;
		Instance& inst = *it;
		if (inst.finished)
			return false;
		if (inst.descriptor->mode == VfxMode::OneShot) {
			const double duration = inst.descriptor->duration;
			if (duration > inst.rawTime)
				impl->advanceEvents(inst, inst.rawTime, duration);
		}
		// loop 跳过 = 直接停止、不发事件（advanceEvents 只在 oneshot 分支调用）。
		impl->releaseInstance(inst);
		impl->instances.erase(it);
		return true;
	}
	return false;
}

void VfxRuntime::clear() {
	for (const Instance& inst : impl->instances)
		impl->releaseInstance(inst);
	impl->instances.clear();
	impl->pendingEvents = VfxEvents{};
}

void VfxRuntime::setPaused(bool paused) { impl->pausedClock = paused; }

bool VfxRuntime::paused() const { return impl->pausedClock; }

std::expected<void, std::string> VfxRuntime::setTimeScale(double scale) {
	if (!std::isfinite(scale) || scale < 0.0)
		return std::unexpected("vfx: time scale must be finite and >= 0, got "
			+ std::to_string(scale));
	impl->clockScale = scale;
	return {};
}

double VfxRuntime::timeScale() const { return impl->clockScale; }

VfxEvents VfxRuntime::drainEvents() {
	VfxEvents drained = std::move(impl->pendingEvents);
	impl->pendingEvents = VfxEvents{};
	return drained;
}

void VfxRuntime::update(const VfxFrameUpdate& frameUpdate) {
	impl->update(frameUpdate.dtSeconds, frameUpdate.renderOrigin);
}

const VfxFrameOutput& VfxRuntime::output() const { return impl->output; }

uint32_t VfxRuntime::activeInstanceCount() const {
	uint32_t n = 0;
	for (const Instance& inst : impl->instances)
		if (!inst.finished)
			++n;
	return n;
}

bool VfxRuntime::isPlaying(uint64_t handle) const {
	for (const Instance& inst : impl->instances)
		if (inst.handle == handle)
			return !inst.finished;
	return false;
}

const VfxDescriptor* VfxRuntime::findDescriptor(std::string_view id) const {
	const auto it = impl->descriptors.find(id);
	return it == impl->descriptors.end() ? nullptr : &it->second;
}

const VfxDescriptor* VfxRuntime::instanceDescriptor(uint64_t handle) const {
	for (const Instance& inst : impl->instances)
		if (inst.handle == handle && !inst.finished)
			return inst.descriptor;
	return nullptr;
}

}  // namespace Knodax
