// 交付配置的目录拷贝（从 engine_profile.cpp 拆出：2026-11-24 场景档子目录 + 自递归守卫后
// 505 代码行 > 500 行护栏）。语义仍属「配置语义」层：只拷文件，不认识任何键。

#include "engine_profile_copy.h"

#include <filesystem>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

namespace fs = std::filesystem;

/// @return true = base 的路径分量是 p 的前缀（base 是 p 本身或它的祖先）。
bool isPathPrefix(const fs::path& base, const fs::path& p)
{
    auto bi = base.begin();
    auto pi = p.begin();
    for (; bi != base.end(); ++bi, ++pi)
        if (pi == p.end() || *bi != *pi)
            return false;
    return true;
}

/**
 * 拷贝交付配置的一个子目录（场景档 `scenes/`），带自递归守卫。
 * 自递归形态：selftest 的临时基底把输出 profile 本身作为子目录传进来（`/tmp/x/profile` 既是
 * outDir 又是 deliveryConfigDir 的一项）⟹ 直接 fs::copy 会得到 `profile -> outDir/profile/profile`。
 */
void copyConfigSubdir(const fs::path& src, const fs::path& outDir, const fs::path& outCanon)
{
    std::error_code canonEc;
    const fs::path srcCanon = fs::weakly_canonical(src, canonEc);
    if (!canonEc && (srcCanon == outCanon || isPathPrefix(srcCanon, outCanon)))
        return;  // 源 = 输出目录（或它的祖先）⟹ 拷进去会自递归
    const auto dst = outDir / src.filename();
    std::error_code ec;
    fs::remove_all(dst, ec);  // profile 目录可能复用：先清掉再整拷，避免 fs::copy 嵌套
    fs::copy(src, dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec)
        throw std::runtime_error("拷贝交付配置子目录失败: " + src.string() + " -> " + dst.string());
}

}  // namespace

void copyDeliveryConfig(const std::string& outDir, const ProfileOpts& o)
{
    std::error_code ec;
    int copied = 0;
    const fs::path outCanon = fs::weakly_canonical(outDir);
    for (fs::directory_iterator it(o.deliveryConfigDir, ec), e; it != e; it.increment(ec)) {
        if (it->is_directory(ec)) {
            copyConfigSubdir(it->path(), outDir, outCanon);
            continue;
        }
        if (!it->is_regular_file(ec))
            continue;
        const std::string ext = it->path().extension().string();
        if (ext != ".lua" && ext != ".json")
            continue;
        fs::copy_file(it->path(), fs::path(outDir) / it->path().filename(),
            fs::copy_options::overwrite_existing);
        ++copied;
    }
    if (copied == 0)
        throw std::runtime_error("交付配置目录里没有 .lua/.json: " + o.deliveryConfigDir);
}

}  // namespace Knodax::imgqa