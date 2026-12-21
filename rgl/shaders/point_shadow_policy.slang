// point_shadow_policy.slang —— 点光阴影策略的**共享决策函数**（I2 Phase 1b）。
//
// 为什么单独成模块（判据 = 职责边界，不是行数）：
//   · 本文件只回答「给定像素/灯，策略选哪个后端、几 SSP」这一件事——纯函数，不采样任何
//     阴影图、不追射线、不认识 pass。两个后端原语（RT 多 SSP / EVSSM）与前向/DI 两条
//     消费者（point_shadow.frag / rtgi_di_final.comp）在后续 Phase 都 import 它，保证
//     「近/远分层」这条规则只写一遍（两处各写一份 = 前向与 DI 的阴影选择必然漂）。
//   · 失效形态与后端实现不同轴：这里的错 = 选错后端/读越界（画面「阴影还在但来源不对」），
//     后端的错 = 采样错（半影/矩/光线数）。两者修复位置互不重叠。
//
// 数据契约 = scene.slang 的 `PointShadowPolicyBlock`（binding 73，scene data 尾区）；
// 生产端 = frame_draw_list::pointShadowPolicyBlockOf（配置 → 线上编码，唯一编码点）。
//
// 🔴 旧档 `point_shadows = "off"/"rt"` 构造性不读本块：CPU 写全零 + policyActive=0，
// 后端决策入口（pointShadowBackendForLight）先看 policyActive 早退返回显式 off；
// pointShadowSspForLight 只在后端选到 RT 时才有意义（消费方在后续 Phase 才接线）。
//
// 常量对账：下面的 `static const uint` 锚点与 scene_forward_schema.lua 的 constants 段
// 同名同值（反射对账面 3，tools/checks/rules_reflection.py）——schema 是契约常量的唯一
// 声明点，本文件的锚点只是 shader 侧可读名，别在别处再抄第三份。
import scene;

// ── 编码锚点（与 scene_forward_schema.lua constants 逐名对账）──
static const uint kPointShadowBackendOff = 0u;   // 不跑该层的点光阴影
static const uint kPointShadowBackendRtSsp = 1u; // RT 多 SSP 后端
static const uint kPointShadowBackendEvssm = 2u; // EVSSM 点光后端
static const uint kPointShadowLayerMetricViewDepth = 0u; // 分层度量 = 接收面线性视深（米）
static const uint kPointShadowPolicyModeLegacy = 0u; // off/rt 旧档（不使用策略）
static const uint kPointShadowPolicyModeRtSsp = 1u;  // 全 RT 多 SSP
static const uint kPointShadowPolicyModeEvssm = 2u;  // 全 EVSSM
static const uint kPointShadowPolicyModeHybrid = 3u; // 按 near/far 策略混合
static const uint kPointShadowOverrideCapacity = 8u; // overrides 数组长度

/** 非负 float → uint（NaN/负数一律 0；直接 `uint(x)` 对它们是未定义/截断陷阱）。 */
uint pointShadowPolicyUint(float value)
{
    return uint(max(value, 0.0));
}

/** 后端码 → 已知后端；未知码显式回落 off（不静默挑一个后端）。 */
uint pointShadowBackendOrOff(uint code)
{
    return (code == kPointShadowBackendRtSsp || code == kPointShadowBackendEvssm)
        ? code : kPointShadowBackendOff;
}

/** 策略块是否生效（= flags.x；只有 rt_ssp/evssm/hybrid 三档为 1，旧 off/rt 恒 0）。 */
bool pointShadowPolicyActive()
{
    return readPointShadowPolicy().flags.x > 0.5;
}

/** 策略档位码（0 legacy / 1 rt_ssp / 2 evssm / 3 hybrid；读 evssm.z）。 */
uint pointShadowPolicyMode()
{
    return pointShadowPolicyUint(readPointShadowPolicy().evssm.z);
}

/** 有效覆盖条数（flags.y，按数组长度再夹一次防越界读）。 */
uint pointShadowOverrideCount(PointShadowPolicyBlock p)
{
    return min(pointShadowPolicyUint(p.flags.y), kPointShadowOverrideCapacity);
}

/**
 * 该灯该用哪个后端（= 策略决策的唯一入口）。
 *
 * 语义：
 *  · 策略未生效（旧 off/rt）→ off（旧档不读新块）；
 *  · 未知档位/分层度量 → off（显式安全回落，不猜一个后端）；
 *  · `rt_ssp` 档：全灯 `rtSsp`；`evssm` 档：全灯 `evssm`（两档的独立启用语义不受
 *    `backend_near/far` 影响，那两个字段只在 `hybrid` 档分层用；per-light 覆盖仍可逐灯
 *    覆盖近层后端/阈值，见下）；
 *  · `hybrid` 档：`receiverViewDepth <= nearDistance` 取 backend_near，否则 backend_far；
 *  · 命中 per-light 覆盖：该灯的**近层**后端与阈值换成覆盖项（backend 显式、阈值
 *    `w >= 0` 时用覆盖值，否则用全局 near_distance），远层仍用全局 backend_far
 *    （rt_ssp/evssm 档的 far 即该档自身后端）。
 *
 * @param lightIndex        点光在本帧灯表里的下标（= GpuLight 槽号）
 * @param receiverViewDepth 接收面到相机的线性视深（米，layer_metric=view_depth 的口径）
 * @return 后端码（kPointShadowBackendOff / RtSsp / Evssm）
 */
uint pointShadowBackendForLight(uint lightIndex, float receiverViewDepth)
{
    const PointShadowPolicyBlock p = readPointShadowPolicy();
    if (p.flags.x <= 0.5)
        return kPointShadowBackendOff;
    if (pointShadowPolicyUint(p.selection.z) != kPointShadowLayerMetricViewDepth)
        return kPointShadowBackendOff;  // 未知度量：显式安全回落

    const uint mode = pointShadowPolicyUint(p.evssm.z);
    uint nearBackend = kPointShadowBackendOff;
    uint farBackend = kPointShadowBackendOff;
    if (mode == kPointShadowPolicyModeRtSsp)
    {
        nearBackend = kPointShadowBackendRtSsp;
        farBackend = kPointShadowBackendRtSsp;
    }
    else if (mode == kPointShadowPolicyModeEvssm)
    {
        nearBackend = kPointShadowBackendEvssm;
        farBackend = kPointShadowBackendEvssm;
    }
    else if (mode == kPointShadowPolicyModeHybrid)
    {
        nearBackend = pointShadowBackendOrOff(pointShadowPolicyUint(p.selection.x));
        farBackend = pointShadowBackendOrOff(pointShadowPolicyUint(p.selection.y));
    }
    else
        return kPointShadowBackendOff;  // 未知档位：显式安全回落（不静默挑一个后端）
    float nearDistance = p.selection.w;

    const uint count = pointShadowOverrideCount(p);
    for (uint i = 0u; i < count; ++i)
    {
        const float4 o = p.overrides[i];
        if (pointShadowPolicyUint(o.x) != lightIndex)
            continue;
        nearBackend = pointShadowBackendOrOff(pointShadowPolicyUint(o.y));
        if (o.w >= 0.0)
            nearDistance = o.w;
        break;  // 同一灯多条覆盖时取首条（数组序 = 编辑器书写序，确定性）
    }
    return receiverViewDepth <= nearDistance ? nearBackend : farBackend;
}

/**
 * 该灯的 RT 采样数（SSP）：全局 near_ssp，命中覆盖且 `ssp > 0` 时用覆盖值。
 * 恒 >= 1（0 / NaN / 负数都夹到 1）：0 条射线不是"关闭"而是"可见度无意义"，
 * 关闭走 backend = off 那条路。
 * @param lightIndex 点光下标
 * @return SSP（>= 1）
 */
uint pointShadowSspForLight(uint lightIndex)
{
    const PointShadowPolicyBlock p = readPointShadowPolicy();
    uint ssp = max(pointShadowPolicyUint(p.rt.x), 1u);
    const uint count = pointShadowOverrideCount(p);
    for (uint i = 0u; i < count; ++i)
    {
        const float4 o = p.overrides[i];
        if (pointShadowPolicyUint(o.x) == lightIndex && o.z > 0.0)
        {
            ssp = max(pointShadowPolicyUint(o.z), 1u);
            break;
        }
    }
    return ssp;
}
