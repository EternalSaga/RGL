#include "attachment_stats.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace RGL::imgqa {

double percentile100(const std::vector<float>& sorted, double p)
{
    if (sorted.empty())
        return std::numeric_limits<double>::quiet_NaN();
    const double idx = std::floor(static_cast<double>(sorted.size() - 1u) * p);
    return static_cast<double>(sorted[static_cast<size_t>(idx)]);
}

AttachmentStats computeAttachmentStats(const cv::Mat& vel, const cv::Mat& mask)
{
    if (vel.type() != CV_32FC4 || mask.type() != CV_8UC1 || vel.size() != mask.size())
        throw std::invalid_argument(
            "attachment_stats: vel must CV_32FC4, mask must CV_8UC1, same size (got "
            + std::to_string(vel.type()) + "/" + std::to_string(mask.type()) + ")");
    AttachmentStats out;
    std::vector<float> xs, ys, mags;
    xs.reserve(4096);
    ys.reserve(4096);
    mags.reserve(4096);
    for (int r = 0; r < vel.rows; ++r) {
        const auto* vrow = vel.ptr<const float>(r);
        const auto* mrow = mask.ptr<const uint8_t>(r);
        for (int c = 0; c < vel.cols; ++c) {
            if (mrow[c] == 0u)
                continue;
            ++out.maskPx;
            const float vx = vrow[c * 4u + 0u];
            const float vy = vrow[c * 4u + 1u];
            const float valid = vrow[c * 4u + 2u];
            if (valid < 0.5f || !std::isfinite(vx) || !std::isfinite(vy))
                continue;
            xs.push_back(vx);
            ys.push_back(vy);
            mags.push_back(std::sqrt(vx * vx + vy * vy));
        }
    }
    out.validPx = xs.size();
    if (out.validPx == 0u) {
        out.medX = out.medY = out.medMag = out.p10Mag = out.p90Mag
            = std::numeric_limits<double>::quiet_NaN();
        return out;
    }
    std::sort(xs.begin(), xs.end());
    std::sort(ys.begin(), ys.end());
    std::sort(mags.begin(), mags.end());
    out.medX = percentile100(xs, 0.5);
    out.medY = percentile100(ys, 0.5);
    out.medMag = percentile100(mags, 0.5);
    out.p10Mag = percentile100(mags, 0.1);
    out.p90Mag = percentile100(mags, 0.9);
    return out;
}

}  // namespace RGL::imgqa
