// selftest_velocity.cpp —— D 批（债-35 ②）`attachment-stats` 纯度量层的自检段。
// 缝按仪器切（同 selftest_rawdiff.cpp 的先例）：算子只吃合成 cv::Mat，不读盘、不启引擎。
// 8 条断言：常量场中位闭式 / 掩膜只算命中格 / 有效位剔除 / 真中位 5.5 + p10/p90 分位 /
// 格式守卫抛 / `medianSorted` 三条直接锚（奇、偶、空集）。
// 后三条测的是 `image.cpp::medianSorted`（`imgqa.h` 声明），落在本 TU 的原因：本仪器的
// `medX/medY/medMag` 是它的消费者，口径与消费者并排读；`selftest.h` 的 TU 分工表按**仪器族**
// 切，不按被测函数的定义文件切（先例 = 本 TU 早已覆盖 `attachment_stats` 那枚 `percentile100`
// 的口径，而它同样住在度量层）。
#include "selftest.h"
#include "attachment_stats.h"

#include <opencv2/core.hpp>

#include <cmath>
#include <stdexcept>
#include <vector>

namespace RGL::imgqa {

void testAttachmentStats(Checker& c)
{
    // ① 阳性锚：常量场 (3,-4) 全掩膜 ⟹ 三个中位恰为 3 / -4 / 5（|v|=5 欧氏）。
    {
        cv::Mat vel(2, 2, CV_32FC4, cv::Scalar(3.f, -4.f, 1.f, 1.f));
        cv::Mat mask(2, 2, CV_8UC1, cv::Scalar(255));
        const auto s = computeAttachmentStats(vel, mask);
        c.chk("attachment-stats 常量场 maskPx", s.maskPx == 4u);
        c.chk("attachment-stats 常量场 medX/medY/medMag",
            std::fabs(s.medX - 3.0) < 1e-6 && std::fabs(s.medY + 4.0) < 1e-6
                && std::fabs(s.medMag - 5.0) < 1e-6);
    }
    // ② 掩膜只算命中格：4 格里只 1 格掩膜开 ⟹ maskPx = validPx = 1。
    {
        cv::Mat vel(2, 2, CV_32FC4, cv::Scalar(3.f, -4.f, 1.f, 1.f));
        cv::Mat mask = cv::Mat::zeros(2, 2, CV_8UC1);
        mask.at<uint8_t>(1, 1) = 255u;
        const auto s = computeAttachmentStats(vel, mask);
        c.chk("attachment-stats 掩膜分区", s.maskPx == 1u && s.validPx == 1u);
    }
    // ③ 有效位剔除 + 全无效出 NaN（不写 0：0 会被读成「速度为 0」）。
    {
        cv::Mat vel(1, 2, CV_32FC4, cv::Scalar(3.f, -4.f, 0.f, 1.f));  // .b = 0 无效
        cv::Mat mask(1, 2, CV_8UC1, cv::Scalar(255));
        const auto s = computeAttachmentStats(vel, mask);
        c.chk("attachment-stats 无效位剔除 + 空集 NaN",
            s.maskPx == 2u && s.validPx == 0u && std::isnan(s.medMag));
    }
    // ④ 真中位 5.5 / p10=1 / p90=9：|v| = 1..10（n=10，偶数）。
    //    🔴 medMag = (5+6)/2 = **5.5**（真中位，`medianSorted`）。改前给 5.0 = 下中位
    //    （`floor((n-1)·0.5)` = 第 5 小）——这条断言现在同时钉住「偶数取平均」和「不退回 rank」。
    //    p10/p90 **仍是分位**（下标 floor((n-1)p)）：n=10 → floor(0.9)=0 → 1、floor(8.1)=8 → 9。
    {
        cv::Mat vel(1, 10, CV_32FC4);
        cv::Mat mask(1, 10, CV_8UC1, cv::Scalar(255));
        for (int x = 0; x < 10; ++x) {
            vel.at<float>(0, x * 4u + 0u) = static_cast<float>(x + 1);
            vel.at<float>(0, x * 4u + 1u) = 0.f;
            vel.at<float>(0, x * 4u + 2u) = 1.f;
            vel.at<float>(0, x * 4u + 3u) = 1.f;
        }
        const auto s = computeAttachmentStats(vel, mask);
        c.chk("attachment-stats 真中位 5.5 / p10=1 / p90=9（medMag 写成下中位 = 5.0 即红）",
            std::fabs(s.p10Mag - 1.0) < 1e-6 && std::fabs(s.medMag - 5.5) < 1e-6
                && std::fabs(s.p90Mag - 9.0) < 1e-6);
    }
    // ⑤ 反向守卫：格式不符必须抛（把 CV_8UC4 的颜色图当速度图读，不能静默出数）。
    {
        bool threw = false;
        try {
            cv::Mat bad(2, 2, CV_8UC4, cv::Scalar(1, 2, 3, 4));
            cv::Mat mask(2, 2, CV_8UC1, cv::Scalar(255));
            (void)computeAttachmentStats(bad, mask);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        c.chk("attachment-stats 格式守卫抛", threw);
    }
    // ⑥⑦⑧ `medianSorted` 直接锚（`imgqa.h` 声明 / `image.cpp` 定义 = 本仪器 med* 的底座）。
    //     三条各挡一种漂法：偶数不取平均（取上中位或下中位都算）→ ⑦ 红；空集给 0 哨兵 → ⑧ 红
    //     （0 是合法中位数，「没数」必须与它可区分）；⑥ 是阳性锚，防止整式被"简化"成恒返回末元素。
    //     可红性实跑（本轮变异，读数见交付报告）：把整式删成 `return sorted[n/2]` → ⑦ + ④ 两条红；
    //     把空集分支改成 `return 0.0` → 只有 ⑧ 红（③ 走的是 `computeAttachmentStats` 自己的
    //     validPx==0 早返回，不经 `medianSorted`，因此不受该变异影响——这条边界是刻意留的）。
    c.chk("medianSorted 奇数取中间（{1,2,3} → 2）",
        medianSorted(std::vector<double>{1.0, 2.0, 3.0}) == 2.0);
    c.chk("medianSorted 偶数取两中间的平均（{1,2,3,4} → 2.5，写成下/上中位各给 2/3）",
        medianSorted(std::vector<double>{1.0, 2.0, 3.0, 4.0}) == 2.5);
    c.chk("medianSorted 空集 → NaN（不是 0：0 是合法中位数，占不了「没数」那个位置）",
        std::isnan(medianSorted({})));
}

}  // namespace RGL::imgqa
