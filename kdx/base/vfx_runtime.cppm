module;
#include <glm/glm.hpp>             // dvec3/dvec2/dquat 出现在接口里（import 不传递）
#include <glm/gtc/quaternion.hpp>  // glm::dquat

/**
 * vfx_runtime —— VFX 效果实例的 **CPU 时间轴最简版**（kdxscene，零设备、可单测）。
 *
 * ## 分工（GPU 优先原则 → docs/粒子特效_plan.md §4.2b）
 *
 * CPU 只做「时间轴求值 + 每 emitter 本帧生成数 + 发射器变换」，产出小批量
 * `VfxSpawnCommand` / `VfxEmitterGpu` / `VfxLutTable` 与 draw 批表；**不维护逐粒子数组、
 * 不算粒子位置**。GPU 的 spawn/simulate/task/mesh 消费这些表（契约 →
 * `vfx_particles.slang`）。
 *
 * ## 时间口径（确定性）
 *
 * 一切推进只用调用方传入的 `dt`（`FrameTime::dtSeconds`）与显式参数，**从不读墙钟**：
 * 同一串输入 → 同一串输出（单测按此对账）。展示时间是连续秒，不把帧数当自变量；
 * `loop` 模式按 `duration` 回卷，`oneshot` 端点夹取（复用 `vfxSampleTime` 的规则，
 * 见 `vfx_descriptor.cppm`）。
 *
 * ## 空间口径（🔴 与 FrameDrawList 对齐）
 *
 * 锚点（`VfxAnchor::position`）是**绝对层世界坐标**（与 `RenderOrigin` 同一层；P3 从 ECS
 * 实体取）。粒子池住**渲染原点相对空间**（与 scene data 同口径），所以本模块在填
 * `VfxSpawnCommand.c3` 时减去 `VfxFrameUpdate::renderOrigin`。发射器基向量（c0..c2）是
 * 方向量，不受原点影响。
 *
 * ## 槽位模型
 *
 * 每个实例在粒子池里占一段**连续固定区间**（预算 = `descriptor.maxParticles`），段内环形
 * 游标跨 emitter 依次分配；实例结束即回收区间。emitter 参数表按**持久槽号**索引（粒子的
 * `emitterIndex` 跨帧稳定），槽位复用与结束时都递增 `generation`，旧粒子由 shader 的世代
 * 规则丢弃。LUT 区按 emitter 槽固定划分（每槽 `kVfxLutChannels × kVfxLutSamples` 个键）。
 *
 * ## 事件发射（P3-a）
 *
 * 时间轴跨越 marker 时产生 `VfxMarkerEvent`（release/hit/end）与 `VfxLightFlashEvent`
 * （`light_flash`，世界坐标已按锚点空间换算到绝对层），由 `drainEvents()` 取走即清空。
 * 跨越口径与 burst 同一条 `countBurstCrossings`（`(prev,cur]`，`at==0` 在首窗口触发；
 * loop 每周期各一次）。`skip` 对 oneshot 补发未跨越事件后立即回收；`stop`（取消）不补发。
 *
 * 展示时钟是 **runtime 级**（GPU 模拟共用一份 `dtSeconds`）：`setPaused` / `setTimeScale`
 * 产生有效展示 dt = `paused ? 0 : dt × scale`，暂停时零发射、零事件。
 *
 * ## 本轮不做
 *
 * play_script / 编辑器 / 事件点光的接线（P3-b/c/d）。
 */

export module vfx_runtime;

import kdxstd;
import vfx_descriptor;               // VfxDescriptor / 采样器 / 枚举
import vfx_particles_types_generated;  // VfxSpawnCommand / VfxEmitterGpu / VfxLutKey / 常量
import vfx_pool_contract;            // kVfxMaxSpawnCommands / kVfxMaxEmitters / LUT 容量

namespace Knodax {

/**
 * 一个锚点：实体摆放原点 + 朝向。
 *
 * `position` = **绝对层**世界坐标（米，引擎 Y-up）；`yawDeg` = 绕 +Y 的朝向（度，
 * 与 `scene.lua` 的 rotation 同约定：0 时局部 +Z = 世界 +Z，正角把 +Z 转向 +X）。
 */
export struct VfxAnchor {
	glm::dvec3 position{0.0};  ///< 绝对层世界坐标（脚底/地表基准，米）
	double yawDeg = 0.0;       ///< 朝向（度，绕 +Y）
};

/** 一次播放需要的两个锚点（caster/target 发射器与 between 空间都由它们派生）。 */
export struct VfxAnchors {
	VfxAnchor caster;  ///< 施法者
	VfxAnchor target;  ///< 目标
};

/** 每帧推进的上下文（由帧系统给；本模块只用这两个字段，不读别的）。 */
export struct VfxFrameUpdate {
	double dtSeconds = 0.0;         ///< 本帧展示时间差（已由调用方做上限/夹取；负值按 0）
	glm::dvec3 renderOrigin{0.0};   ///< 本帧渲染原点（绝对层；粒子命令写相对它）
};

/** 一批 draw 的 CPU 侧区间描述（`vfx_draw` 按它拆直派）。 */
export struct VfxDrawBatch {
	uint32_t taskBase = 0;       ///< 本批第 0 个 task 组覆盖的粒子池起点
	uint32_t particleCount = 0;  ///< 本批覆盖粒子数上界（= 实例预留区间长度）
	uint32_t emitterCount = 0;   ///< 本批可引用 emitter 表长度（越界守卫用）
};

/**
 * 本帧给 GPU 侧的上传视图（span 指向运行时内部存储，有效期到下次 `update`）。
 *
 * 空 span / count=0 是合法态（无活动实例）：节点体据此零 dispatch、零 draw。
 */
export struct VfxFrameOutput {
	std::span<const VfxSpawnCommand> spawnCommands;  ///< 本帧生成指令（≤ kVfxMaxSpawnCommands）
	std::span<const VfxEmitterGpu> emitters;          ///< emitter 参数表 [0, emitterCount)
	std::span<const VfxLutKey> lut;                   ///< LUT 前缀 [0, lutValidCount)
	std::span<const VfxDrawBatch> drawBatches;        ///< 活动实例区间（每实例一批）
	uint32_t emitterCount = 0;   ///< emitter 表长度（= emitters.size()；含空洞）
	uint32_t lutValidCount = 0;   ///< LUT 有效键数（= lut.size()；高水位）
	uint32_t particleBase = 0;    ///< 本帧 simulate 区间起点（活动实例区间最小值）
	uint32_t particleCount = 0;   ///< 本帧 simulate 区间长度（覆盖全部活动实例区间）
	float dtSeconds = 0.0f;       ///< 本帧展示时间差（simulate push 用）
	uint32_t spawnDropped = 0;    ///< 本帧因实例预算丢弃的粒子数（诊断）
	uint32_t commandDropped = 0;  ///< 本帧因命令表容量丢弃的粒子数（诊断）
	uint32_t emitterDropped = 0;  ///< 本帧因 emitter 表满而没能起的发射器数（诊断）
};

/** 时间轴 marker 跨越记录（release/hit/end；loop 每周期各一次）。 */
export struct VfxMarkerEvent {
	uint64_t handle = 0;      ///< 来源实例句柄
	std::string id;           ///< 效果 id
	std::string marker;       ///< marker 名（"release" / "hit" / "end"）
	double atSeconds = 0.0;   ///< marker 在效果时间轴上的秒数
	glm::dvec3 position{0.0}; ///< 绝对层世界坐标（release = caster 锚点；hit/end = target 锚点）
};

/** `light_flash` 事件记录（世界位置已按锚点空间换算到绝对层）。 */
export struct VfxLightFlashEvent {
	uint64_t handle = 0;      ///< 来源实例句柄
	std::string id;           ///< 效果 id
	std::string marker;       ///< 同名 marker
	glm::dvec3 position{0.0}; ///< 绝对层世界坐标（锚点 + yaw 旋转 offset；between 为插值点）
	glm::dvec3 color{0.0};    ///< 线性 RGB
	double intensity = 0.0;   ///< 强度
	double range = 0.0;       ///< 作用半径（米）
	double duration = 0.0;    ///< 持续（秒）
};

/** `drainEvents()` 的返回值（取走即清空）。 */
export struct VfxEvents {
	std::vector<VfxMarkerEvent> markers;          ///< marker 跨越（按发射顺序）
	std::vector<VfxLightFlashEvent> lightFlashes; ///< 点光闪光（按事件名有序）
};

/**
 * 效果实例的时间轴运行时。
 *
 * 生命周期：装配层创建一份（门 `vfx.enabled` 开时），`VfxSimBody`/`VfxDrawBody` 只持引用；
 * 描述符按 id 懒加载并缓存（同一 id 只读一次文件）。线程模型 = 渲染线程单线程
 * （`play`/`stop`/`update` 同线程，无锁）。
 */
export class VfxRuntime {
public:
	/**
	 * @param descriptorDir 效果描述符目录（配置目录下 `data/vfx`；文件名为 `<id>.kdx.lua`）
	 */
	explicit VfxRuntime(std::string descriptorDir);
	/** 析构（pimpl 定义在实现分区）。 */
	~VfxRuntime();
	VfxRuntime(const VfxRuntime&) = delete;
	/** 拷贝赋值删除：运行时内含槽表与缓存的描述符所有权。 */
	VfxRuntime& operator=(const VfxRuntime&) = delete;
	VfxRuntime(VfxRuntime&&) = delete;
	/** 移动赋值删除：帧槽 lambda 与节点体持有它的地址。 */
	VfxRuntime& operator=(VfxRuntime&&) = delete;

	/**
	 * 起一个效果实例。描述符按 id 懒加载并缓存；首次加载失败（文件缺失/校验错）返回错误，
	 * 不静默回落。
	 * @param id      效果 id（= 文件名基名，如 "fireball"）
	 * @param anchors 本帧锚点（绝对层；之后由调用方每帧按实体更新）
	 * @return 实例句柄（> 0）；错误 = 点名 id 与路径的字符串
	 */
	[[nodiscard]] std::expected<uint64_t, std::string> play(std::string_view id,
		const VfxAnchors& anchors);

	/**
	 * 更新实例锚点（P3 从 ECS 每帧取实体原点+yaw；本轮测试直接用）。
	 * @param handle 实例句柄
	 * @param anchors 新锚点
	 * @return true = 找到并更新；false = 句柄已结束
	 */
	bool setAnchors(uint64_t handle, const VfxAnchors& anchors);

	/**
	 * 停止一个实例并立刻回收它的槽区间/emitter 槽（generation 递增，旧粒子下一帧被丢弃）。
	 * @param handle 实例句柄
	 * @return true = 找到并停止；false = 句柄不存在
	 */
	bool stop(uint64_t handle);

	/**
	 * 跳过：oneshot 推进到 `duration`，补发尚未跨越的 marker/light_flash 事件（含 `hit`）
	 * 后立即回收实例；loop 等价停止且不发任何事件。
	 * @param handle 实例句柄
	 * @return true = 找到并处理；false = 句柄不存在或已结束
	 */
	bool skip(uint64_t handle);

	/** 停掉全部实例（清空槽与表与未取事件；句柄游标不重置 ⟹ 旧句柄永不复活）。 */
	void clear();

	/** 暂停/恢复展示时钟（runtime 级；暂停时有效 dt = 0，零发射零事件）。 */
	void setPaused(bool paused);

	/** @return 当前是否暂停。 */
	bool paused() const;

	/**
	 * 设置展示时钟倍速（runtime 级；0 = 冻结，1 = 实时）。非法（非有限或 < 0）拒绝、不夹取。
	 * @param scale 倍速
	 * @return 成功；失败 = 点名非法值的错误串
	 */
	[[nodiscard]] std::expected<void, std::string> setTimeScale(double scale);

	/** @return 当前倍速。 */
	double timeScale() const;

	/**
	 * 取走自上次 drain 以来的 marker/light_flash 事件（取走即清空）。
	 * @return 事件批量（markers + lightFlashes）
	 */
	VfxEvents drainEvents();

	/**
	 * 推进一帧：展示时间推进、rate 积分（小数余数累加）、burst 跨越、emitter 变换合成、
	 * 槽位分配与三张 GPU 表的填充。只吃传入 dt，不读墙钟。
	 * @param update 本帧上下文（dt + 渲染原点）
	 */
	void update(const VfxFrameUpdate& update);

	/** @return 本帧上传视图（有效期到下次 update；update 前为空）。 */
	const VfxFrameOutput& output() const;

	/** @return 当前活动实例数（诊断/单测）。 */
	uint32_t activeInstanceCount() const;

	/**
	 * 实例是否仍在播（句柄不存在或已结束 = false）。
	 * @param handle 实例句柄
	 * @return 活动与否
	 */
	bool isPlaying(uint64_t handle) const;

	/**
	 * 已缓存的描述符（单测与调试用；未加载 = nullptr）。
	 * @param id 效果 id
	 * @return 描述符指针（运行时持有，生命周期随本对象）
	 */
	const VfxDescriptor* findDescriptor(std::string_view id) const;

	/**
	 * 按实例句柄取描述符（play_script 查询 duration/marker 用；不存在或已结束 = nullptr）。
	 * @param handle 实例句柄
	 * @return 描述符指针（运行时持有，生命周期随本对象）
	 */
	const VfxDescriptor* instanceDescriptor(uint64_t handle) const;

private:
	struct Impl;                 ///< 全部状态（实现分区定义）
	std::unique_ptr<Impl> impl;   ///< pimpl：接口不暴露槽表/容器细节
};

}  // namespace Knodax
