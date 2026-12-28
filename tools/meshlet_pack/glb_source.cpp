// glb 读取实现。tinygltf 面 = 引擎 kdx/gltf_loader_impl.cppm 的同一条路（bufferView +
// byteStride 定位元素流），但**不 import 引擎**——§7.8 拍板 3：引擎不链 meshoptimizer、
// 工具不链引擎，两侧只共享格式契约（format.h）不共享代码，谁也不把对方的依赖面拖进来。
// 缺 TANGENT 的输入在这里按材质合法性分流（normalTexture = 报错；否则 UV 累加生成 +
// warning，风格键读同目录 sidecar）：判据与生成算法在 tangents.cpp，本文件只负责把
// tinygltf 的材质面和 sidecar 拼成 MaterialLegality。
#include "glb_source.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string_view>

#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include <tiny_gltf.h>

#include "tangents.h"

namespace Knodax::meshpack {

namespace {

// no-op image loader（v3 签名，kdx/gltf_loader_impl.cppm 同法）：契约 = "有 bufferView
// 的 image 须有 loader"，返回 true 但不写任何像素。默认 stb loader 会把 405 张贴图
// 全解码 ⟹ 内存爆 + 变慢。
bool noopImageLoader(tinygltf::Image*, const int, std::string*, std::string*, int, int, const unsigned char*, int, void*)
{
    return true;
}

size_t componentSize(int componentType)
{
    switch (componentType) {
    case TINYGLTF_COMPONENT_TYPE_BYTE:
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE: return 1;
    case TINYGLTF_COMPONENT_TYPE_SHORT:
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT: return 2;
    case TINYGLTF_COMPONENT_TYPE_INT:
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
    case TINYGLTF_COMPONENT_TYPE_FLOAT: return 4;
    default: return 0;
    }
}

size_t typeChannels(int type)
{
    switch (type) {
    case TINYGLTF_TYPE_SCALAR: return 1;
    case TINYGLTF_TYPE_VEC2: return 2;
    case TINYGLTF_TYPE_VEC3: return 3;
    case TINYGLTF_TYPE_VEC4: return 4;
    default: return 0;
    }
}

// accessor 元素流定位（引擎 AccessorStream 同构）：base = 首元素字节地址，
// stride = 逐元素步进（bufferView.byteStride==0 → 紧密排列）。
struct AccessorStream {
    const unsigned char* base;
    size_t stride;
    size_t count;
};

AccessorStream locateStream(const tinygltf::Model& model, const char* what, int accessorIndex)
{
    if (accessorIndex < 0 || size_t(accessorIndex) >= model.accessors.size())
        throw std::runtime_error(std::string(what) + ": accessor 下标越界");
    const tinygltf::Accessor& acc = model.accessors[size_t(accessorIndex)];
    if (acc.bufferView < 0 || size_t(acc.bufferView) >= model.bufferViews.size())
        throw std::runtime_error(std::string(what) + ": bufferView 下标越界");
    const tinygltf::BufferView& bv = model.bufferViews[size_t(acc.bufferView)];
    if (bv.buffer < 0 || size_t(bv.buffer) >= model.buffers.size())
        throw std::runtime_error(std::string(what) + ": buffer 下标越界");
    const std::vector<unsigned char>& data = model.buffers[size_t(bv.buffer)].data;
    const size_t channels = typeChannels(acc.type);
    const size_t elemSize = componentSize(acc.componentType);
    if (!channels || !elemSize)
        throw std::runtime_error(std::string(what) + ": 不支持的 accessor type/componentType");
    const size_t stride = bv.byteStride > 0 ? bv.byteStride : channels * elemSize;
    const size_t offset = bv.byteOffset + acc.byteOffset;
    if (offset + (acc.count - 1) * stride + channels * elemSize > data.size())
        throw std::runtime_error(std::string(what) + ": accessor 越出 buffer 末尾");
    return {data.data() + offset, stride, size_t(acc.count)};
}

// 读一个 f32×N accessor 进目标记录（dst 步进 = kVertexStride，字段偏移 = offset）。
// copyBytes 允许小于 accessor 元素宽度（TANGENT vec4 只取 xyz）。
// 类型闸门：位置/法线/uv/切线必须是**未归一化的 float**（bistro 实测全 f32）——
// 半精度/归一化整数在这里静默换精度 = 与 §7 对拍作废，宁可红。
void readFloatsInto(const tinygltf::Model& model, const char* what, int accessorIndex, int wantType,
                    std::vector<uint8_t>& dst, size_t fieldOffset, size_t copyBytes)
{
    const tinygltf::Accessor& acc = model.accessors[size_t(accessorIndex)];
    if (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT || acc.normalized)
        throw std::runtime_error(std::string(what) + ": 需要未归一化 float accessor");
    if (acc.type != wantType)
        throw std::runtime_error(std::string(what) + ": accessor 类型不符");
    AccessorStream s = locateStream(model, what, accessorIndex);
    const size_t channels = typeChannels(acc.type);
    if (channels * sizeof(float) < copyBytes)
        throw std::runtime_error(std::string(what) + ": 通道数与目标字段不符");
    if (dst.size() / kVertexStride < s.count)
        throw std::runtime_error(std::string(what) + ": 顶点数与 POSITION 不一致");
    for (size_t v = 0; v < s.count; ++v)
        std::memcpy(dst.data() + v * kVertexStride + fieldOffset, s.base + v * s.stride, copyBytes);
}

int findAttribute(const tinygltf::Primitive& prim, const char* name)
{
    auto it = prim.attributes.find(name);
    return it == prim.attributes.end() ? -1 : it->second;
}

uint32_t readIndexScalar(const unsigned char* p, size_t es)
{
    if (es == 1) return p[0];
    if (es == 2) return uint32_t(p[0] | (p[1] << 8));
    return uint32_t(p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24));
}

// 顶点段：POSITION 必需 + NORMAL/TEXCOORD_0/TANGENT 可选（缺失 = 零填充），
// tangent.w 统一写规范值 +1（理由见 format.h 坐标系一节；手性实测见 --stats）。
void readPrimVertices(const tinygltf::Model& model, const tinygltf::Primitive& prim, SourcePrim& out)
{
    const int posAcc = findAttribute(prim, "POSITION");
    if (posAcc < 0)
        throw std::runtime_error("primitive 缺 POSITION");
    out.vertexCount = uint32_t(model.accessors[size_t(posAcc)].count);
    out.vertices.resize(size_t(out.vertexCount) * kVertexStride, 0);

    readFloatsInto(model, "POSITION", posAcc, TINYGLTF_TYPE_VEC3, out.vertices, kVertPos, 12);
    if (int a = findAttribute(prim, "NORMAL"); a >= 0)
        readFloatsInto(model, "NORMAL", a, TINYGLTF_TYPE_VEC3, out.vertices, kVertNormal, 12);
    if (int a = findAttribute(prim, "TEXCOORD_0"); a >= 0) {
        readFloatsInto(model, "TEXCOORD_0", a, TINYGLTF_TYPE_VEC2, out.vertices, kVertUv, 8);
        out.hasUv = true;
    }
    if (int a = findAttribute(prim, "TANGENT"); a >= 0) {
        out.hasTangent = true;
        // glb 里 TANGENT 可能是 vec3（bistro = vec3，bistro_pack.py 烘的 Lengyel 平滑
        // 切线）或 vec4；vec4 只取 xyz。
        const int type = model.accessors[size_t(a)].type == TINYGLTF_TYPE_VEC4 ? TINYGLTF_TYPE_VEC4 : TINYGLTF_TYPE_VEC3;
        readFloatsInto(model, "TANGENT", a, type, out.vertices, kVertTangent, 12);
    }
    // tangent.w 统一写规范值 +1（理由见 format.h 坐标系一节；手性由 shader 端逐三角重算，本值
    // 只是给"朴素读侧"一个可用值——写 0 会把 bitangent 整个清零，是个静默陷阱）。
    // 🔴 这里原本写的是 `[10]`：kVertexStride 是**字节**，转 float* 后下标 10 = 字节 40 =
    // **tangent.z**，于是真实烘焙切线的 z 被逐顶点覆写成 1.0，而 w 留在 0。后果 = 簇路径
    // TBN 的切线轴方向错 ⟹ 法线贴图扰动不同 ⟹ 全屏 15.4% 像素法线偏 5~6 个量化步长。
    // 抓到它的不是任何单测，是 ★0.5-b2 的共面双臂 equal 档（→ docs/mdi_plan.md §15）。
    // 偏移改用 format.h 的常量，static_assert 钉住"44 = tangent 之后第 12 字节"。
    for (uint32_t v = 0; v < out.vertexCount; ++v)
        reinterpret_cast<float*>(out.vertices.data() + size_t(v) * kVertexStride)
            [kVertTangentW / sizeof(float)] = 1.0f;
}

// 索引段：有索引 accessor = 按组件宽度读 u32；无索引 = 顺序展开（dump.py 同法，
// bistro 1591 个 primitive 全有索引，此路兜底）；两条都过三角数/范围校验。
void readPrimIndices(const tinygltf::Model& model, size_t meshIndex, const tinygltf::Primitive& prim, SourcePrim& out)
{
    const std::string where = "mesh " + std::to_string(meshIndex) + ": ";
    if (prim.indices >= 0) {
        const tinygltf::Accessor& acc = model.accessors[size_t(prim.indices)];
        if (acc.type != TINYGLTF_TYPE_SCALAR)
            throw std::runtime_error(where + "indices 不是 SCALAR");
        AccessorStream s = locateStream(model, "indices", prim.indices);
        const size_t es = componentSize(acc.componentType);
        out.indices.resize(s.count);
        for (size_t i = 0; i < s.count; ++i)
            out.indices[i] = readIndexScalar(s.base + i * s.stride, es);
    } else {
        out.indices.resize(out.vertexCount);
        for (uint32_t i = 0; i < out.vertexCount; ++i) out.indices[i] = i;
    }
    if (out.indices.size() % 3 != 0)
        throw std::runtime_error(where + "索引数不是 3 的倍数");
    for (uint32_t idx : out.indices)
        if (idx >= out.vertexCount)
            throw std::runtime_error(where + "索引越出顶点范围");
}

// ─── sidecar 风格表（资产合法性提示的来源，不是打包前提）─────────────────────────
// materials 段实际形态（goldensun export/*.kdx.lua，逐行看过）：
//   materials = {
//       { name = "mat_wood", style = "proc_wood" },
//       { name = "mat_stone", style = "proc_stone" },
//   },
// 最小解析 = 只认块内每个 { ... } 条目里的 name="..." 与 style="..." 配对。任何一步
// 找不到就返回空表（= 无风格信息，走普通 warning）——sidecar 格式变化绝不该中断打包。
using StyleMap = std::map<std::string, std::string>;

std::string quotedAfter(std::string_view text, std::string_view key)
{
    size_t p = text.find(key);
    if (p == std::string_view::npos) return {};
    p = text.find('"', p + key.size());
    if (p == std::string_view::npos) return {};
    const size_t end = text.find('"', p + 1);
    if (end == std::string_view::npos) return {};
    return std::string(text.substr(p + 1, end - p - 1));
}

/// 配对定界符区间：从 open 处的 `{` 找配对的 `}`，返回 {open, close}；不闭合 = 双 npos。
std::pair<size_t, size_t> matchBraces(std::string_view text, size_t open)
{
    int depth = 0;
    for (size_t i = open; i < text.size(); ++i) {
        if (text[i] == '{') ++depth;
        else if (text[i] == '}' && --depth == 0) return {open, i};
    }
    return {std::string_view::npos, std::string_view::npos};
}

/// sidecar 路径 = glb 去掉 .glb 扩展名 + `.kdx.lua`（同目录同基名）；读不到 = 空串。
std::string readSidecar(const std::string& glbPath)
{
    std::string sidecar = glbPath;
    if (sidecar.ends_with(".glb")) sidecar.resize(sidecar.size() - 4);
    sidecar += ".kdx.lua";
    std::ifstream in(sidecar);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// materials 块内的逐条目 { name, style } 配对：解析不全的条目直接跳过（不脆断）。
StyleMap parseMaterialEntries(std::string_view text, size_t blockBegin, size_t blockEnd)
{
    StyleMap styles;
    size_t i = blockBegin + 1;
    while (i < blockEnd) {
        const size_t entryOpen = text.find('{', i);
        if (entryOpen == std::string_view::npos || entryOpen >= blockEnd) break;
        const auto [open, close] = matchBraces(text, entryOpen);
        if (close == std::string_view::npos || close > blockEnd) break;
        const std::string_view entry = text.substr(open, close - open + 1);
        const std::string name = quotedAfter(entry, "name");
        const std::string style = quotedAfter(entry, "style");
        if (!name.empty() && !style.empty()) styles[name] = style;
        i = close + 1;
    }
    return styles;
}

StyleMap parseSidecarStyles(const std::string& glbPath)
{
    const std::string text = readSidecar(glbPath);
    const size_t key = text.find("materials");
    const size_t open = key == std::string::npos ? std::string::npos : text.find('{', key);
    if (open == std::string::npos) return {};
    const auto [blockOpen, blockClose] = matchBraces(text, open);
    if (blockClose == std::string::npos) return {};
    return parseMaterialEntries(text, blockOpen, blockClose);
}

// 缺 TANGENT 的三档判据（判据全文 = tangents.h 头注）：材质信息 = tinygltf 材质
// （normalTexture 在场与否）+ sidecar 风格键（程序化风格只影响 warning 措辞）。
void resolveTangents(const tinygltf::Model& model, const tinygltf::Primitive& prim,
                     const std::string& assetPath, size_t primIndex, const StyleMap& styles,
                     SourcePrim& out)
{
    if (out.hasTangent) {
        out.tangentSource = TangentSource::Baked;
        return;
    }
    MaterialLegality material;
    if (prim.material >= 0 && size_t(prim.material) < model.materials.size()) {
        const tinygltf::Material& mat = model.materials[size_t(prim.material)];
        material.name = mat.name;
        material.hasNormalTexture = mat.normalTexture.index >= 0;
        if (const auto it = styles.find(mat.name); it != styles.end()) material.style = it->second;
    }
    out.tangentSource = resolveMissingTangents(out, assetPath, primIndex, material);
}

// 缝 = 失败面：顶点段（属性 accessor 形态）与索引段（组件宽度/范围）各有各的红，
// 出错信息里一眼定位是哪段炸的（认知复杂度护栏同时逼的刀，>15 不许整住一个函数）。
void expandPrim(const tinygltf::Model& model, size_t meshIndex, const tinygltf::Primitive& prim,
                const std::string& assetPath, size_t primIndex, const StyleMap& styles, SourcePrim& out)
{
    out.material = prim.material >= 0 ? uint32_t(prim.material) : 0xFFFFFFFF;
    readPrimVertices(model, prim, out);
    readPrimIndices(model, meshIndex, prim, out);
    resolveTangents(model, prim, assetPath, primIndex, styles, out);
}

}  // namespace

std::vector<SourcePrim> loadGlbSource(const std::string& path)
{
    tinygltf::TinyGLTF loader;
    loader.SetImageLoader(noopImageLoader, nullptr);
    tinygltf::Model model;
    std::string err, warn;
    if (!loader.LoadBinaryFromFile(&model, &err, &warn, path))
        throw std::runtime_error("glb 加载失败: " + path + ": " + err);
    const StyleMap styles = parseSidecarStyles(path);

    // 枚举序 = meshes[].primitives[] 展平（= dump.py / §7 对拍口径，不是节点序）
    std::vector<SourcePrim> prims;
    for (size_t m = 0; m < model.meshes.size(); ++m) {
        const tinygltf::Mesh& mesh = model.meshes[m];
        for (const tinygltf::Primitive& prim : mesh.primitives) {
            prims.emplace_back();
            expandPrim(model, m, prim, path, prims.size() - 1, styles, prims.back());
        }
    }
    return prims;
}

}  // namespace Knodax::meshpack
