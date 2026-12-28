module;
#include <glm/glm.hpp>              // 值类型（vec/quat）在接口里出现，import 不传递，消费者自备同名头
#include <glm/gtc/quaternion.hpp>   // glm::dquat

/**
 * vfx_descriptor —— VFX 运行时描述（导出产物 `export/<id>.kdx.lua`）的**纯值类型**、
 * **严格解析/校验**与**曲线/轨迹采样纯数学**（kdxbase，零设备、零文件 IO 副作用）。
 *
 * ## 输入 / 输出
 *
 * 输入 = 导出产物形态的 Lua 源（含 `duration` / `markers` / 每个 emitter 的 `track`）；
 * 作者那份不含 track 的 `<id>.kdx.lua` 不进本装载器（只交给 NAS 的 export/validate 工具）。
 * 输出 = `VfxDescriptor`（已校验、已落地缺省值、marker 名字已展开成秒）。
 * 文件读取只发生在 `loadVfxDescriptorFile` 这一个入口，解析本体是纯函数（吃 LuaTable）。
 *
 * ## 校验口径（失败即报错，不静默回落）
 *
 * 未知键 / 非法枚举 / 缺必填键 / 非有限值 / 越界 / 曲线时间不严格升序 / 交叉字段不完整 /
 * budget 小于 burst 之和 / emitter id 重复 / marker 与 events 不一致——全部拒绝，错误消息
 * 点名 chunk、路径与键值。逐条规则见 docs/粒子特效_plan.md §3.3/§9 与各分区文件头。
 *
 * ## 采样口径（CPU 与未来 GPU LUT 同一份规则）
 *
 * 时间一律秒（double）；段内线性；一次性模式端点夹取，`mode="loop"` 按 duration 回卷；
 * `overLife` 恒夹在 `[0,1]`。旋转 = 单位四元数**最短弧** slerp（q 与 -q 等价），
 * `yaw_deg` 走**最短路径**角度差（跨 ±180° 不绕远路）。
 *
 * ## 分层
 *
 * 只住 kdxbase：不 import kdxscene/kdxframe/kdxgfx/game，不碰 VkDevice。
 * 判据 = tests/test_vfx_descriptor.cppm。
 */
export module vfx_descriptor;

import kdxstd;
import lua_config;

namespace Knodax {

/** 锚点空间：发射器/事件挂在施法者、目标，还是两者之间的归一化进度上。 */
export enum class VfxSpace { Caster, Target, Between };

/** 发射器形状（首版只有广告牌与程序化网格）。 */
export enum class VfxShape { Billboard, Mesh };

/** 程序化材质预设白名单（首版）。 */
export enum class VfxMaterial { Spark, FireCore, Ember, Smoke, FrostMist, IceCrystal };

/** 混合模式（解析产物里存的是**已应用材质缺省**的值）。 */
export enum class VfxBlend { Add, Alpha };

/** 播放模式：一次性（端点夹取）或循环（按 duration 回卷）。 */
export enum class VfxMode { OneShot, Loop };

/** 事件种类（首版只有点光闪光）。 */
export enum class VfxEventKind { LightFlash };

/** 曲线的时间域：效果时间 `[0,duration]` 或归一化寿命 `[0,1]`。 */
export enum class VfxTimeDomain { EffectTime, OverLife };

/** 发射器轨迹的形态（由 `space` 决定：between 档与 caster/target 档字段不同）。 */
export enum class VfxTrackKind { Transform, Between };

/** 空间的可读名（错误消息与调试输出用）。 */
export std::string_view vfxSpaceName(VfxSpace space);
/** 形状的可读名。 */
export std::string_view vfxShapeName(VfxShape shape);
/** 材质的可读名。 */
export std::string_view vfxMaterialName(VfxMaterial material);
/** 混合模式的可读名。 */
export std::string_view vfxBlendName(VfxBlend blend);
/** 播放模式的可读名。 */
export std::string_view vfxModeName(VfxMode mode);
/** 事件种类的可读名。 */
export std::string_view vfxEventKindName(VfxEventKind kind);
/** 轨迹形态的可读名。 */
export std::string_view vfxTrackKindName(VfxTrackKind kind);

/**
 * 材质的 blend 缺省值（`.kdx.lua` 省略 `blend` 时落地；显式值可覆盖）。
 * spark/fire_core/ember → add；smoke/frost_mist/ice_crystal → alpha。
 * @param material 材质预设
 * @return 缺省混合模式
 */
export VfxBlend vfxDefaultBlend(VfxMaterial material);

/**
 * 材质的 soft 缺省值（省略 `soft` 时落地）。
 * smoke/frost_mist → true；其余 → false。
 * @param material 材质预设
 * @return 缺省软粒子标志
 */
export bool vfxDefaultSoft(VfxMaterial material);

/** 标量曲线关键帧：`t` 严格升序。 */
export struct VfxScalarKey {
	double t = 0.0;  ///< 时间（秒或归一化寿命，由所在曲线的时间域决定）
	double v = 0.0;  ///< 值
};

/** 标量曲线（至少 1 个 key；1 个 key = 常量）。 */
export struct VfxScalarCurve {
	std::vector<VfxScalarKey> keys;  ///< 严格升序的关键帧
};

/** vec4（颜色 RGBA）曲线关键帧。 */
export struct VfxVec4Key {
	double t = 0.0;            ///< 时间
	glm::dvec4 v{0.0};         ///< 值（颜色 = 线性 RGBA）
};

/** vec4 曲线（至少 1 个 key）。 */
export struct VfxVec4Curve {
	std::vector<VfxVec4Key> keys;  ///< 严格升序的关键帧
};

/** caster/target 轨迹关键帧：位置/缩放线性，旋转最短弧 slerp。 */
export struct VfxTransformKey {
	double t = 0.0;                        ///< 时间（秒）
	glm::dvec3 pos{0.0};                   ///< 发射器本地位置（米）
	glm::dquat rot{1.0, 0.0, 0.0, 0.0};     ///< 单位四元数（glTF xyzw 输入已归一化）
	glm::dvec3 scale{1.0};                 ///< 本地缩放
};

/** between 轨迹关键帧：u/offset/scale 线性，yaw 最短路径。 */
export struct VfxBetweenKey {
	double t = 0.0;         ///< 时间（秒）
	double u = 0.0;         ///< 归一化前向进度（0 = 施法者，1 = 目标）
	glm::dvec2 offset{0.0}; ///< 横向/向上偏移（米）
	glm::dvec3 scale{1.0};  ///< 本地缩放
	double yawDeg = 0.0;    ///< 朝向（度；插值走最短路径）
};

/** 一条发射器轨迹：`kind` 决定哪一组 key 有效（另一组必须为空）。 */
export struct VfxTrack {
	VfxTrackKind kind = VfxTrackKind::Transform;  ///< 形态（由 space 派生）
	std::vector<VfxTransformKey> transform;        ///< caster/target 档的 key
	std::vector<VfxBetweenKey> between;            ///< between 档的 key
};

/** 发射锥参数。 */
export struct VfxSpread {
	double angle = 0.0;                 ///< 半锥角（度，`[0,180]`；180 = 全向）
	double radius = 0.0;                ///< 生成球半径（米，≥0）
	glm::dvec3 direction{0.0, 0.0, 1.0};  ///< 发射器本地方向（非零）
};

/** 归一化寿命上的外观曲线。 */
export struct VfxOverLife {
	VfxScalarCurve size;                 ///< 尺寸（米/网格缩放，值 ≥0）
	VfxVec4Curve color;                  ///< 颜色（RGB≥0，A∈[0,1]）
	std::optional<VfxScalarCurve> spin;   ///< 可选自旋（度/秒）
};

/** 一枚 burst：`at` 已从 marker 名展开成秒。 */
export struct VfxBurst {
	double at = 0.0;  ///< 触发时刻（秒，落在 `[0,duration]`）
	int count = 0;    ///< 粒子数（正整数）
};

/** 一个发射器的完整声明（缺省值已落地）。 */
export struct VfxEmitter {
	std::string id;                        ///< 唯一 id（对应 Blender `E_<id>`）
	VfxSpace space = VfxSpace::Caster;      ///< 挂点空间
	VfxShape shape = VfxShape::Billboard;   ///< 形状
	std::optional<std::string> mesh;        ///< `shape="mesh"` 时的程序化网格名（首版 `proc:shard`）
	VfxMaterial material = VfxMaterial::Spark;  ///< 程序化材质预设
	VfxBlend blend = VfxBlend::Add;         ///< 混合（已应用缺省）
	bool soft = false;                     ///< 软粒子（已应用缺省）
	std::optional<VfxScalarCurve> emitRate; ///< `emit.rate`（个/秒；无 emit 段 = 空）
	std::vector<VfxBurst> bursts;           ///< burst 列表（按时间非降序）
	VfxScalarCurve lifetime;                ///< 寿命（秒，值 ≥0）
	VfxScalarCurve speed;                   ///< 初速（m/s，值 ≥0）
	VfxSpread spread;                      ///< 发射锥
	glm::dvec3 gravity{0.0};                ///< 世界加速度（m/s²）
	double drag = 0.0;                      ///< 速度衰减系数（≥0）
	VfxOverLife overLife;                  ///< 寿命外观
	VfxTrack track;                        ///< 发射器轨迹（非空）
};

/** 一个 marker 事件（首版只有 light_flash）。 */
export struct VfxEvent {
	std::string name;                              ///< marker 名
	double at = 0.0;                                ///< 事件时刻（秒；= 同名 marker 时间，parseEvents 填入）
	VfxEventKind kind = VfxEventKind::LightFlash;   ///< 事件种类
	VfxSpace space = VfxSpace::Caster;              ///< 挂点空间
	glm::dvec3 offset{0.0};                         ///< 锚点本地偏移（米）
	glm::dvec3 color{0.0};                          ///< 线性 RGB（≥0）
	double intensity = 0.0;                         ///< 强度（≥0）
	double range = 0.0;                             ///< 作用半径（米，>0）
	double duration = 0.0;                          ///< 持续（秒，>0）
};

/** 时间轴 marker（秒；`end` 缺省时 = duration）。 */
export struct VfxMarkers {
	double release = 0.0;  ///< 出手/释放
	double hit = 0.0;      ///< 命中结算
	double end = 0.0;      ///< 结束（导出产物可省略，省略按 duration 落地）
};

/** 一份完整的 VFX 运行时描述（导出产物解析结果）。 */
export struct VfxDescriptor {
	int format = 1;                            ///< 必须为 1
	std::string id;                            ///< 效果 id（非空）
	VfxMode mode = VfxMode::OneShot;            ///< 播放模式
	int maxParticles = 2048;                    ///< 存活粒子上限（`budget.maxParticles`）
	double duration = 0.0;                      ///< 效果时长（秒，>0）
	VfxMarkers markers;                        ///< release/hit/end
	std::map<std::string, VfxEvent> events;     ///< marker 名 → 事件（有序）
	std::vector<VfxEmitter> emitters;           ///< 发射器（非空）
};

/**
 * 解析已执行好的根表（纯函数；文件 IO 不在这里）。
 * @param root 已由 `parseLuaConfig` 求值的根表
 * @param chunkName 错误消息里的 chunk 名（通常 = 文件路径或效果 id）
 * @return VfxDescriptor；失败 = 点名路径/键/原因的错误串
 */
export std::expected<VfxDescriptor, std::string> parseVfxDescriptorTable(const LuaTable& root,
	std::string_view chunkName);

/**
 * 解析导出产物形态的 Lua 源（内部先 `parseLuaConfig`，再走表校验）。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @return VfxDescriptor；语法错或校验失败 = 可读错误串
 */
export std::expected<VfxDescriptor, std::string> parseVfxDescriptor(std::string_view source,
	std::string_view chunkName);

/**
 * 读并解析一份导出产物文件（唯一的文件 IO 入口）。
 * 额外检查 `id` 与文件名基名一致（`<id>.kdx.lua`），不一致点名两边。
 * @param path 文件路径
 * @return VfxDescriptor；读失败/解析失败/id 不符 = 可读错误串（带路径）
 */
export std::expected<VfxDescriptor, std::string> loadVfxDescriptorFile(std::string_view path);

/**
 * 时间采样：把任意时间映射到曲线定义域。
 * - `EffectTime`：一次性 = 夹到 `[0,duration]`（保留端点）；`loop=true` = 回卷到 `[0,duration)`。
 * - `OverLife`：恒夹到 `[0,1]`（与 loop 无关）。
 * duration <= 0 时 EffectTime 一律给 0（与 `animation.cppm` 的同一条兜底）。
 * @param domain 时间域
 * @param t 原始时间
 * @param duration 效果时长（秒）
 * @param loop 是否循环
 * @return 采样时刻
 */
export double vfxSampleTime(VfxTimeDomain domain, double t, double duration, bool loop);

/**
 * 标量曲线求值：端点夹取，段内线性。`t` 由调用方按定义域先处理（见 `vfxSampleTime`）。
 * 空曲线（手构数据）防御性返回 0。
 * @param curve 曲线
 * @param t 采样时刻
 * @return 插值结果
 */
export double evalVfxScalar(const VfxScalarCurve& curve, double t);

/**
 * vec4 曲线求值：逐分量线性，端点夹取。空曲线防御性返回全 0。
 * @param curve 曲线
 * @param t 采样时刻
 * @return 插值结果
 */
export glm::dvec4 evalVfxVec4(const VfxVec4Curve& curve, double t);

/**
 * 单位四元数最短弧 slerp：两侧先归一化（零四元数 → 单位），点积为负时翻转一端
 * （q 与 -q 表示同一旋转，翻符号不改变结果旋转）。
 * @param a 起点旋转
 * @param b 终点旋转
 * @param alpha 插值参数（0 = a，1 = b；域外由公式自然外推，调用方保证 [0,1]）
 * @return 归一化插值四元数
 */
export glm::dquat vfxSlerp(glm::dquat a, glm::dquat b, double alpha);

/**
 * 角度（度）最短路径插值：把差值折到 `(-180,180]` 再线性。170° → -170° 的中点是 ±180°。
 * @param a 起点角（度）
 * @param b 终点角（度）
 * @param alpha 插值参数
 * @return 插值角（度，未再归一化）
 */
export double vfxLerpYawDeg(double a, double b, double alpha);

/** caster/target 轨迹的采样产物。 */
export struct VfxTransformSample {
	glm::dvec3 pos{0.0};                ///< 位置
	glm::dquat rot{1.0, 0.0, 0.0, 0.0};  ///< 旋转（单位）
	glm::dvec3 scale{1.0};              ///< 缩放
};

/** between 轨迹的采样产物。 */
export struct VfxBetweenSample {
	double u = 0.0;         ///< 归一化进度
	glm::dvec2 offset{0.0}; ///< 横向/向上偏移
	glm::dvec3 scale{1.0};  ///< 缩放
	double yawDeg = 0.0;    ///< 朝向（最短路径插值）
};

/**
 * caster/target 轨迹采样：时间先按 `vfxSampleTime(EffectTime, …)` 处理，再逐分量插值；
 * loop 回卷后若落在首 key 之前（track 不覆盖 0 点）夹到首 key。
 * 空轨迹/形态不符（手构数据）返回单位变换。
 * @param track 轨迹
 * @param t 原始时间（秒）
 * @param duration 效果时长
 * @param loop 是否循环
 * @return 位置/旋转/缩放
 */
export VfxTransformSample sampleVfxTransformTrack(const VfxTrack& track, double t, double duration,
	bool loop);

/**
 * between 轨迹采样：u/offset/scale 线性，yaw_deg 最短路径；时间处理同上。
 * 空轨迹/形态不符（手构数据）返回单位值。
 * @param track 轨迹
 * @param t 原始时间（秒）
 * @param duration 效果时长
 * @param loop 是否循环
 * @return u/偏移/缩放/朝向
 */
export VfxBetweenSample sampleVfxBetweenTrack(const VfxTrack& track, double t, double duration,
	bool loop);

}  // namespace Knodax
