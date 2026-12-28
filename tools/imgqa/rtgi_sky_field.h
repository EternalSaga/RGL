#ifndef KDX_IMGQA_RTGI_SKY_FIELD_H
#define KDX_IMGQA_RTGI_SKY_FIELD_H
// rtgi_sky_field.h —— 债-172 的**闭式侧天空**：把 env HDR 解成一张可按方向取值的辐亮度场。
//
// ## 为什么它必须是工具自己的实现（不是"复用引擎的"）
//
// `imgqa rtgi-grid` 要判的对象 = **烘焙把天空压成 1280 面均匀多面体表**这件事本身。若闭式侧
// 也读那张表，判据就退化成"同一份数据与自己对拍"——把「抄 0」换成「抄表」，一个数都不会红。
// 所以本文件**不 import env_sh**（那条边界同 `analytic.cpp`：闭式解不得 import 引擎），
// 只有**解码**与引擎同源（owner 2026-10-29 裁决：解码同源、只分箱/取值独立——解码是
// `image_codec::decodeHdr` 的既有契约，不是被测对象；被测对象是表示与查询）。
//
// ## 口径（与引擎 `projectRadianceSH9` 同一套等距柱状约定，改一端必须同步）
//
//   v = (y + 0.5)/H      lat = (0.5 − v)·π
//   u = (x + 0.5)/W      lon = u·2π − π
//   dir = (cos(lat)·sin(lon), sin(lat), −cos(lat)·cos(lon))
//   ⟹ 反解：v = 0.5 − asin(dir.y)/π ；u = (atan2(dir.x, −dir.z) + π)/(2π)
//
// 取值 = **双线性**（u 向环绕、v 向钳位）。上界不钳（60000 那个钳制属于 `packHalf2x16` 的
// 存储约束，不在本路径上；钳了会少掉本图 5.157% 的天空能量，正是债-172 记过的那条）。

#include <array>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 等距柱状天空辐亮度场（工具侧第二实现；只被 `rtgi-grid` 的天空判据消费）。
struct RtgiSkyField {
    int width = 0;
    int height = 0;
    std::vector<float> rgb;  ///< width·height·3，线性域（decodeHdr 产物）

    /// 解码一份 .hdr（失败 = 抛，带路径；"读不到"在这台仪器上永远是失败）。
    static RtgiSkyField load(const std::string& path);

    /// 方向 → 线性辐亮度（双线性；单位方向由调用方保证）。越界/非有限 = 返回 0 并计数？
    /// 这里选择**抛**：闭式侧拿到坏方向说明上游数据坏了，静默返 0 会把 bug 读成"天空是黑的"。
    void sample(const double dir[3], double outRgb[3]) const;

    /// **未遮挡**天空的 SH9（radiance 投影 `∫L·Y_l dω`，工具自己的等距柱状积分）。
    /// 债-172 的减法契约第一项：`天空 = 未遮挡 − 被遮挡`，这一项是确定性的、无采样噪声。
    std::array<std::array<double, 3>, 9> projectSH9() const;
};

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_RTGI_SKY_FIELD_H
