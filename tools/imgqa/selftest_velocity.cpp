// selftest_velocity.cpp —— D 批（债-35 ②）`attachment-stats` 纯度量层的自检段。
// 缝按仪器切（同 selftest_rawdiff.cpp 的先例）：算子只吃合成 cv::Mat，不读盘、不启引擎。
// 5 条断言：常量场中位闭式 / 掩膜只算命中格 / 有效位剔除 / 分位下标 floor((n-1)p) / 格式守卫抛。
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
    // ④ 分位下标 floor((n-1)p)：|v| = 1..10 ⟹ p10=1 / p50=5 / p90=9。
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
        c.chk("attachment-stats 分位下标 floor((n-1)p)",
            std::fabs(s.p10Mag - 1.0) < 1e-6 && std::fabs(s.medMag - 5.0) < 1e-6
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
}

}  // namespace RGL::imgqa
