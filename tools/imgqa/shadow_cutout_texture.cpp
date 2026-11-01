// shadow_cutout_texture.cpp —— `shadow-cutout` 的**贴图侧**守卫：解 GLB 里 MASK 材质引用的
// 内嵌 baseColor PNG，核对「A 通道覆盖率 == manifest 的 alphaCoverage」。
//
// 为什么这条守卫必须在**判据运行前抛**（rc=3）而不是做成 Verdict：`alphaCoverage` 是主判据
// 的期望值 f。生成器改靶时若只改了贴图行数/棋盘奇偶而忘了同步 manifest，判据会拿一个**错的
// 期望值**去判一个**错的画面**，两边一起漂 —— 这是本项目最贵的失效形态（第二真相）。所以
// 本文件不信任 manifest 里的 f，而是从**引擎实际加载的那个 .glb**里把 PNG 解出来重算。
//
// 引擎口径提醒：本仓加载器把 `baseColorTexture.index` 当 **images[] 下标**（不是标准
// glTF 的 textures[] 间接层），理由见 `rgl/gltf_loader_impl.cppm:262-281`。这里按同一口径读。
//
// ## 变异红线（哪个变异让我红）
//   · 把 PNG 换成全不透明（A=255）→ 覆盖率 1.0 ≠ 0.5 → 抛（且正片种子里这等价于
//     "MASK 永远不会 discard"）。
//   · manifest 的 alphaCoverage 改成 0.4 → 抛（生成器与 measure 块分叉）。
//   · 读 RGB 而不是 A → 棋盘 RGB 也是 0.5，锚点仍绿；故 selftest 用「RGB 全白、仅 A 棋盘」
//     的合成图钉住通道（见 shadow_cutout_metric.h 的变异红线）。
//   · 把 index 当 textures[] 下标去查 → 越界/取到错图 → 尺寸或覆盖率不符 → 抛。
#include "shadow_cutout.h"

#include <nlohmann/json.hpp>

#include <opencv2/imgcodecs.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

std::vector<unsigned char> readFileBytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到文件: " + p.string());
    return std::vector<unsigned char>{std::istreambuf_iterator<char>{in},
        std::istreambuf_iterator<char>{}};
}

struct GlbParts {
    json doc;
    std::vector<unsigned char> bin;
};

GlbParts readGlb(const fs::path& path)
{
    const std::vector<unsigned char> bytes = readFileBytes(path);
    if (bytes.size() < 20 || std::memcmp(bytes.data(), "glTF", 4) != 0)
        throw std::runtime_error("不是 GLB（magic 不符）: " + path.string());
    std::uint32_t version = 0, total = 0;
    std::memcpy(&version, bytes.data() + 4, 4);
    std::memcpy(&total, bytes.data() + 8, 4);
    if (version != 2 || total != bytes.size())
        throw std::runtime_error("GLB 版本/长度不符（version=" + std::to_string(version)
            + ", total=" + std::to_string(total) + ", file=" + std::to_string(bytes.size())
            + "）: " + path.string());
    GlbParts out;
    bool haveJson = false;
    size_t off = 12;
    while (off + 8 <= bytes.size()) {
        std::uint32_t len = 0, type = 0;
        std::memcpy(&len, bytes.data() + off, 4);
        std::memcpy(&type, bytes.data() + off + 4, 4);
        off += 8;
        if (off + len > bytes.size())
            throw std::runtime_error("GLB chunk 越界: " + path.string());
        if (type == 0x4E4F534Au) {  // "JSON"
            out.doc = json::parse(std::string(reinterpret_cast<const char*>(bytes.data() + off),
                len));
            haveJson = true;
        } else if (type == 0x004E4942u) {  // "BIN\0"
            out.bin.assign(bytes.begin() + static_cast<std::ptrdiff_t>(off),
                bytes.begin() + static_cast<std::ptrdiff_t>(off + len));
        }
        off += len;
    }
    if (!haveJson)
        throw std::runtime_error("GLB 里没有 JSON chunk: " + path.string());
    return out;
}

/// MASK 材质引用的 baseColor image 下标 + 它的 alphaCutoff。找不到/不唯一 = 抛。
std::pair<int, double> maskTextureIndex(const json& doc)
{
    const auto& mats = doc.at("materials");
    int maskImage = -1;
    double cutoff = 0.5;
    for (const auto& mat : mats) {
        if (!mat.is_object() || mat.value("alphaMode", "OPAQUE") != "MASK")
            continue;
        if (maskImage >= 0)
            throw std::runtime_error("GLB 里有多于一个 MASK 材质——本靶是单变量对照，"
                  "判据不知道哪个落区对应哪张卡，拒绝猜");
        const auto& pbr = mat.at("pbrMetallicRoughness");
        maskImage = pbr.at("baseColorTexture").at("index").get<int>();
        cutoff = mat.value("alphaCutoff", 0.5);
    }
    if (maskImage < 0)
        throw std::runtime_error("GLB 里没有 alphaMode=MASK 的材质——靶漂了（生成器/资产"
              "不同步），本判据要测的性质不存在，拒绝跑");
    return {maskImage, cutoff};
}

void requireSameTextureOnAllCards(const json& doc, int maskImage)
{
    int textured = 0;
    for (const auto& mat : doc.at("materials")) {
        if (!mat.is_object() || !mat.contains("pbrMetallicRoughness"))
            continue;
        const auto& pbr = mat.at("pbrMetallicRoughness");
        if (!pbr.contains("baseColorTexture"))
            continue;
        ++textured;
        const int idx = pbr.at("baseColorTexture").at("index").get<int>();
        if (idx != maskImage)
            throw std::runtime_error("带 baseColorTexture 的材质没共用同一张图（index "
                + std::to_string(idx) + " vs MASK 的 " + std::to_string(maskImage)
                + "）——两张卡片必须只差 alphaMode，否则落区之比不再只反映 alpha-test");
    }
    if (textured != 2)
        throw std::runtime_error("带 baseColorTexture 的材质数 = " + std::to_string(textured)
            + "（期望 2：MASK + OPAQUE 两张卡片）——靶的形状漂了");
}

cv::Mat embeddedRgba(const GlbParts& glb, int imageIndex)
{
    const auto& images = glb.doc.at("images");
    if (imageIndex < 0 || imageIndex >= static_cast<int>(images.size()))
        throw std::runtime_error("baseColorTexture.index " + std::to_string(imageIndex)
            + " 出 images[]（引擎按 images 下标取，越界 = 静默回落）");
    const auto& img = images[imageIndex];
    if (!img.contains("bufferView") || img.value("mimeType", "") != "image/png")
        throw std::runtime_error("baseColor 图不是内嵌 PNG（引擎只认 bufferView）");
    const auto& view = glb.doc.at("bufferViews").at(img.at("bufferView").get<int>());
    const size_t off = view.value("byteOffset", 0);
    const size_t len = view.at("byteLength").get<size_t>();
    if (off + len > glb.bin.size())
        throw std::runtime_error("baseColor PNG 的 bufferView 越出 BIN chunk");
    const std::vector<unsigned char> png(glb.bin.begin() + static_cast<std::ptrdiff_t>(off),
        glb.bin.begin() + static_cast<std::ptrdiff_t>(off + len));
    const cv::Mat raw(1, static_cast<int>(png.size()), CV_8UC1,
        const_cast<unsigned char*>(png.data()));
    const cv::Mat rgba = cv::imdecode(raw, cv::IMREAD_UNCHANGED);
    if (rgba.empty() || rgba.type() != CV_8UC4)
        throw std::runtime_error("baseColor PNG 解码失败/不是 8bit RGBA（alpha 是 MASK 的载荷，"
              "RGB 源会在引擎侧被补成 A=255）");
    return rgba;
}

}  // namespace

double requireCutoutTextureAgreement(const CutoutTarget& t)
{
    const fs::path glbPath = fs::path(projectRoot()) / "build/rgl/models"
        / (std::string(kCutoutGlbStem) + ".glb");
    const GlbParts glb = readGlb(glbPath);
    const auto [imageIndex, cutoff] = maskTextureIndex(glb.doc);
    requireSameTextureOnAllCards(glb.doc, imageIndex);
    const cv::Mat rgba = embeddedRgba(glb, imageIndex);
    if (rgba.cols != t.textureWidth || rgba.rows != t.textureHeight)
        throw std::runtime_error("baseColor 贴图尺寸 " + std::to_string(rgba.cols) + "x"
            + std::to_string(rgba.rows) + " != manifest " + std::to_string(t.textureWidth)
            + "x" + std::to_string(t.textureHeight) + "（生成器漂了）");
    for (int y = 0; y < rgba.rows; ++y) {
        const auto* row = rgba.ptr<cv::Vec4b>(y);
        for (int x = 0; x < rgba.cols; ++x)
            if (row[x][3] != 0 && row[x][3] != 255)
                throw std::runtime_error("baseColor 的 A 通道不是严格二值（" + std::to_string(row[x][3])
                    + "）——MASK 的判据载荷必须是 0/255，否则覆盖率随 cutoff 漂");
    }
    const double cov = cutoutAlphaCoverage(rgba, cutoff);
    if (std::abs(cov - t.alphaCoverage) > 1e-12)
        throw std::runtime_error("GLB 内嵌贴图的 alpha 覆盖率 " + std::to_string(cov)
            + " != manifest measure.alphaCoverage " + std::to_string(t.alphaCoverage)
            + "——生成器的贴图与 measure 块分叉，主判据的期望值 f 无解释，拒绝跑");
    return cov;
}

}  // namespace RGL::imgqa
