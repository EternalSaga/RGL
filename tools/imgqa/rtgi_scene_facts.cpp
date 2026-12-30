// rtgi_scene_facts.cpp —— `rtgi-hits` 的**数据消费层**（缝 = 输入形态与失效形态）。
//
// 输入 = 磁盘上的 lua 文本（kdx/data/presets/procedural_presets.lua + <config>/scene.lua +
// <config>/camera.lua）；失效形态 = 「该炸的时候没炸」（解析器把坏数据读成好数据）。
// 本层不认识射线、不认识 hits.bin、不做任何几何算术（那是 rtgi_closed_form.cpp）。
//
// 🔴 为什么存在这一层而不是手抄场景数值（AGENTS 项目哲学第 1 条）：单一来源不承重，
// **访问路径必须消费那个来源**才承重。四枚预设的几何（半轴/半径/面数）与实体摆位
// 只住在两份数据档里；本文件是闭式侧读它们的唯一通道。数值出处注释（为什么薄板住在
// 预设半轴、为什么地面 geometry 缺省 = 继承盒那枚）在数据档头部，本处不重述。
//
// 解析器 = `imgqa_lua_data`（lua_cpp 的 `lua_config`/`embed`，full Lua）⟹ 数据档里出现
// 函数 / userdata / nil 等非数据类型仍由那一层抛；本层继续逐键做严格类型检查。
// 🔴 **同名键计数必须留在文本层**：lua 语义把 `direct_gt = false, direct_gt = true` 折叠成
// 最后一条，解析后的表根本数不出「两枚」——`gi-ab` 的「哪一臂没有唯一答案」守卫因此走
// `engine_lua_edit.h::countTableKeyHits`（文本口径），不能数 `LuaValue::names`。
#include "rtgi_hits.h"

#include "engine_lua_edit.h"  // countTableKeyHits（同名键的文本层计数）
#include "engine_profile_camera.h"  // deliveryEffectiveSceneProfileName（playground profile / scene_profile 同一生效口径）
#include "imgqa.h"
#include "imgqa_lua_data.h"

#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// 引擎的配置组合链（2026-11-21）：entities 已从全局 scene.lua 下沉到
// `configs/scenes/<name>.lua`（docs/场景档_plan.md）。仪器不能再自己读 scene.lua 的
// `entities` 键，否则出厂档在仪器眼里变成「没有非空 entities 列表」——2026-11-21
// `just tools-check` 实测红在这里。这里直接吃 `loadSceneConfig` 的组合结果（含场景档），
// 与引擎同一条访问路径；`scene.lua` 的轻量解析仍保留给环境/门参数。
import scene_config;
import runtime_config;  // RuntimeConfig 默认网格盒（与引擎同一真相源；tool 不抄默认数）
import rtgi_grid_bounds;  // 网格 AABB 自动推导（与引擎共用同一份 resolve/transform）
import asset_profile;  // sidecar `asset.aabb` 装载（build/kdx/models 副本与引擎同源）

namespace Knodax::imgqa {
namespace {

namespace fs = std::filesystem;


// ── 取值器（缺键/错型 = 抛，不回落缺省；「静默回落」正是数据档严格面点名的藏笔误形态）──

const LuaValue& need(const LuaValue& table, const std::string& key, const char* file)
{
    if (const auto* v = table.find(key))
        return *v;
    throw std::runtime_error(std::string(file) + ": 缺必填键 " + key);
}

double needNum(const LuaValue& table, const std::string& key, const char* file)
{
    const auto& v = need(table, key, file);
    if (v.kind != LuaValue::Kind::Number)
        throw std::runtime_error(std::string(file) + ": 键 " + key + " 不是数字");
    return v.number;
}

std::string needStr(const LuaValue& table, const std::string& key, const char* file)
{
    const auto& v = need(table, key, file);
    if (v.kind != LuaValue::Kind::String)
        throw std::runtime_error(std::string(file) + ": 键 " + key + " 不是字符串");
    return v.str;
}

/// `{ a, b, c }` 三元组（position/rotation 的形态；rotation 允许缺省 = 全 0）。
void readVec3(const LuaValue& table, const std::string& key, double out[3], const char* file)
{
    const auto* v = table.find(key);
    if (v == nullptr) {
        out[0] = out[1] = out[2] = 0.0;
        return;
    }
    if (v->kind != LuaValue::Kind::Table || v->items.size() != 3)
        throw std::runtime_error(std::string(file) + ": 键 " + key + " 不是三元素表");
    for (size_t i = 0; i < 3; ++i) {
        if (v->items[i].kind != LuaValue::Kind::Number)
            throw std::runtime_error(std::string(file) + ": " + key + "[" + std::to_string(i)
                + "] 不是数字");
        out[i] = v->items[i].number;
    }
}

// ── 预设装载（含数据档头注释写死的地面继承规则）─────────────────────────────

struct LoadedPreset {
    std::string type;
    RtgiShape shape;
    std::string role;
    // 刀 5（决定 C 的颜色来源）：appearance.baseColor 的**线性域** rgb（glTF baseColorFactor
    // 契约，loader 原样透传；引擎侧 MaterialAsset::baseColor 同域）。值域按数据档严格面：
    // 三分量 ∈ (0,1] 且 alpha 恰 1——读错/越界 = 抛（「静默回落」正是本层点名的藏笔误形态）。
    double cr = 0.0, cg = 0.0, cb = 0.0;
};

/// box：geometry 缺省 = 地面继承（halfExtent 稍后从第一枚声明了 geometry 的 box 取）。
void shapeBox(LoadedPreset& p, const LuaValue* geom, const char* file)
{
    p.shape.sphere = false;
    if (geom == nullptr)
        return;
    const double h = needNum(*geom, "halfExtent", file);
    if (h <= 0.0)
        throw std::runtime_error(std::string(file) + ": halfExtent 必须 > 0");
    p.shape.hx = p.shape.hy = p.shape.hz = h;
}

/// box3 = 墙的竖直薄板（三个半轴各异的形态必须住在预设里，理由见数据档注释）。
void shapeBox3(LoadedPreset& p, const LuaValue* geom, const char* file)
{
    p.shape.sphere = false;
    if (geom == nullptr)
        throw std::runtime_error(std::string(file) + ": box3 必须自带 geometry");
    p.shape.hx = needNum(*geom, "halfWidth", file);
    p.shape.hy = needNum(*geom, "halfHeight", file);
    p.shape.hz = needNum(*geom, "halfThickness", file);
    if (p.shape.hx <= 0.0 || p.shape.hy <= 0.0 || p.shape.hz <= 0.0)
        throw std::runtime_error(std::string(file) + ": 墙的三个半轴必须 > 0");
}

void shapeSphere(LoadedPreset& p, const LuaValue* geom, const char* file)
{
    p.shape.sphere = true;
    if (geom == nullptr)
        throw std::runtime_error(std::string(file) + ": uv_sphere 必须自带 geometry");
    p.shape.radius = needNum(*geom, "radius", file);
    const double stacks = needNum(*geom, "stacks", file);
    const double slices = needNum(*geom, "slices", file);
    if (p.shape.radius <= 0.0 || stacks < 3.0 || slices < 3.0
        || stacks != std::floor(stacks) || slices != std::floor(slices))
        throw std::runtime_error(std::string(file)
            + ": 球 radius 必须 > 0、stacks/slices 必须是 ≥ 3 的整数");
    p.shape.stacks = static_cast<uint32_t>(stacks);
    p.shape.slices = static_cast<uint32_t>(slices);
}

/// shape 键 → 形状类型（值域 = 数据档严格面；未知 = 抛）。
void applyShape(LoadedPreset& p, const LuaValue& entry, const char* file)
{
    const std::string shape = needStr(entry, "shape", file);
    const LuaValue* geom = entry.find("geometry");
    if (shape == "box")
        return shapeBox(p, geom, file);
    if (shape == "box3")
        return shapeBox3(p, geom, file);
    if (shape == "uv_sphere")
        return shapeSphere(p, geom, file);
    throw std::runtime_error(std::string(file) + ": 未知 shape '" + shape + "'");
}

/// appearance.baseColor = { r, g, b, a } → 线性域 rgb（刀 5 决定 C 的辐照度来源；与引擎
/// MaterialAsset::baseColor 同域——两侧都从 procedural_presets.lua 取，一个数值不手抄）。
/// 严格面逐条 = 数据档头：三分量 ∈ (0,1] 且 alpha 恰 1，越界 = 抛，不回落。抽成函数是
/// 认知复杂度红线（parsePresetEntry 已贴阈值，先例 applyAaKey）。
void loadPresetBaseColor(const LuaValue& entry, LoadedPreset& p, const char* file)
{
    const auto& app = need(entry, "appearance", file);
    if (app.kind != LuaValue::Kind::Table)
        throw std::runtime_error(std::string(file) + ": appearance 不是表");
    const auto& bc = need(app, "baseColor", file);
    if (bc.kind != LuaValue::Kind::Table || bc.items.size() != 4)
        throw std::runtime_error(std::string(file) + ": baseColor 必须是四元素表");
    double* into[3] = {&p.cr, &p.cg, &p.cb};
    for (size_t i = 0; i < 4; ++i) {
        if (bc.items[i].kind != LuaValue::Kind::Number)
            throw std::runtime_error(std::string(file) + ": baseColor 分量不是数字");
        const double v = bc.items[i].number;
        if (!(v > 0.0) || !(v <= 1.0))
            throw std::runtime_error(std::string(file) + ": baseColor 分量必须 ∈ (0,1]");
        if (i == 3 && v != 1.0)
            throw std::runtime_error(std::string(file) + ": baseColor alpha 必须恰为 1");
        if (i < 3)
            *into[i] = v;
    }
}

LoadedPreset parsePresetEntry(const LuaValue& e, const char* file)
{
    LoadedPreset p;
    p.type = needStr(e, "type", file);
    if (const auto* role = e.find("role")) {
        if (role->kind != LuaValue::Kind::String)
            throw std::runtime_error(std::string(file) + ": role 不是字符串");
        p.role = role->str;
    }
    applyShape(p, e, file);
    loadPresetBaseColor(e, p, file);
    return p;
}

/// 地面继承规则（数据档头注释逐字）：shape = "box" 且 geometry 缺省 = 取**第一枚声明了
/// geometry 的 box 条目**的已加载值；找不到 = 错误（不是回落某个默认数）。
void inheritGroundGeometry(std::vector<LoadedPreset>& out, const char* file)
{
    for (auto& p : out) {
        if (p.shape.sphere || p.shape.hx > 0.0)
            continue;
        bool inherited = false;
        for (const auto& q : out)
            if (!q.shape.sphere && q.shape.hx > 0.0) {
                p.shape.hx = p.shape.hy = p.shape.hz = q.shape.hx;
                inherited = true;
                break;
            }
        if (!inherited)
            throw std::runtime_error(std::string(file) + ": 条目 " + p.type
                + " 缺 geometry 且没有可继承的 box 条目");
    }
}

std::vector<LoadedPreset> loadPresets(const std::string& path)
{
    const char* file = "procedural_presets.lua";
    const LuaValue root = parseLuaFile(path, LuaDataRole::ConfigRender);
    const auto& presets = need(root, "presets", file);
    if (presets.kind != LuaValue::Kind::Table || presets.items.empty())
        throw std::runtime_error(std::string(file) + ": presets 必须是非空表");
    std::vector<LoadedPreset> out;
    for (const auto& e : presets.items)
        out.push_back(parsePresetEntry(e, file));
    inheritGroundGeometry(out, file);
    return out;
}

// ── 场景装载 ─────────────────────────────────────────────────────────────────

void fillPose(RtgiInstance& inst, const LuaValue& e, const char* file)
{
    double pos[3] = {0, 0, 0};
    double rot[3] = {0, 0, 0};
    readVec3(e, "position", pos, file);
    readVec3(e, "rotation", rot, file);
    inst.px = pos[0];
    inst.py = pos[1];
    inst.pz = pos[2];
    inst.rx = rot[0];
    inst.ry = rot[1];
    inst.rz = rot[2];
    if (const auto* s = e.find("scale")) {
        if (s->kind != LuaValue::Kind::Number)
            throw std::runtime_error(std::string(file) + ": scale 不是数字");
        inst.scale = s->number;
    }
    if (inst.scale <= 0.0)
        throw std::runtime_error(std::string(file) + ": scale 必须 > 0");
}

void fillPose(RtgiInstance& inst, const SceneEntityDesc& e)
{
    inst.px = e.position.x;
    inst.py = e.position.y;
    inst.pz = e.position.z;
    inst.rx = e.rotation.x;
    inst.ry = e.rotation.y;
    inst.rz = e.rotation.z;
    inst.scale = e.scale;
    if (inst.scale <= 0.0)
        throw std::runtime_error("scene.lua: entities[].scale 必须 > 0");
}

/// 单条 entity 的公共部分：type → 预设（role/shape/命中辐照度）+ slot 分配。两种输入
/// （原始 Lua 表 / 引擎组合后的 SceneEntityDesc）只有 pose 的取值路径不同，共用这一段，
/// 避免两份 slot 序与预设匹配逻辑漂。
template <typename Fill>
void appendInstance(RtgiSceneFacts& facts, const std::vector<LoadedPreset>& presets,
    const std::string& type, uint32_t& slot, bool& allProc, std::string& firstUnmodeled,
    Fill fill)
{
    const LoadedPreset* preset = nullptr;
    for (const auto& p : presets)
        if (p.type == type) {
            preset = &p;
            break;
        }
    if (preset == nullptr) {
        allProc = false;
        if (firstUnmodeled.empty())
            firstUnmodeled = "type = \"" + type + "\"（非 proc 预设：glb 的几何"
                "闭式侧没有模型）";
        return;
    }
    RtgiInstance inst;
    inst.type = type;
    inst.role = preset->role;
    inst.shape = preset->shape;
    // 刀 5 决定 C：命中辐照度 = 预设 baseColor（线性域，随形状一起从数据档带过来）。
    inst.cr = preset->cr;
    inst.cg = preset->cg;
    inst.cb = preset->cb;
    inst.slot = slot++;
    fill(inst);
    facts.instances.push_back(std::move(inst));
}

}  // namespace

/// 原始 `scene.lua` 的 entities 段（无 scene_profile 的配置 / 仪器的坏数据用例）。
/// 这条路的严格性比引擎配置解析更强（非数字 scale / 非三元 position 当场抛），坏数据
/// 用例依赖它，不能换成 `loadSceneConfig`。
void loadEntities(const LuaValue& scene, const std::vector<LoadedPreset>& presets,
    RtgiSceneFacts& facts)
{
    const char* file = "scene.lua";
    const LuaValue* entities = scene.find("entities");
    if (entities == nullptr || entities->kind != LuaValue::Kind::Table
        || entities->items.empty()) {
        facts.weakReason = "scene.lua 没有非空 entities 列表（旧字段合成形态不可建模）";
        return;
    }
    bool allProc = true;
    std::string firstUnmodeled;
    uint32_t slot = 0;
    for (const auto& e : entities->items) {
        appendInstance(facts, presets, needStr(e, "type", file), slot, allProc,
            firstUnmodeled, [&](RtgiInstance& inst) { fillPose(inst, e, file); });
    }
    facts.fullyModeled = allProc;
    if (!allProc)
        facts.weakReason = "场景含不可建模 entity：" + firstUnmodeled;
}

/// 引擎组合后的 entities（`scene_profile` 选择场景档时）。2026-11-21 场景档迁移后，
/// 全局 `scene.lua` 不再写 entities；直读原始表会让出厂 bistro 变成「没有非空 entities
/// 列表」（just tools-check 实测红）。这里吃 `loadSceneConfig` 的组合结果，与引擎同一条
/// 访问路径（profile → SceneConfig::entities）。
void loadEntitiesComposed(const std::vector<SceneEntityDesc>& entities,
    const std::vector<LoadedPreset>& presets, RtgiSceneFacts& facts)
{
    if (entities.empty()) {
        facts.weakReason = "scene config 没有非空 entities 列表（旧字段合成形态不可建模）";
        return;
    }
    bool allProc = true;
    std::string firstUnmodeled;
    uint32_t slot = 0;
    for (const auto& e : entities)
        appendInstance(facts, presets, e.type, slot, allProc, firstUnmodeled,
            [&](RtgiInstance& inst) { fillPose(inst, e); });
    facts.fullyModeled = allProc;
    if (!allProc)
        facts.weakReason = "场景含不可建模 entity：" + firstUnmodeled;
}

// ── 网格参数装载（刀 5，决定 F）──────────────────────────────────────────────

/// `{ a, b, c }` 三元组 → double[3]（必填；缺键/错型 = 抛）。
void readVec3Required(const LuaValue& table, const std::string& key, double out[3],
    const char* file)
{
    const auto& v = need(table, key, file);
    if (v.kind != LuaValue::Kind::Table || v.items.size() != 3)
        throw std::runtime_error(std::string(file) + ": 键 " + key + " 不是三元素表");
    for (size_t i = 0; i < 3; ++i) {
        if (v.items[i].kind != LuaValue::Kind::Number)
            throw std::runtime_error(std::string(file) + ": " + key + "[" + std::to_string(i)
                + "] 不是数字");
        out[i] = v.items[i].number;
    }
}

/// 布尔键：键在场必须真是布尔（错型 = 抛）；缺键 = 保持默认（false）。
/// 「拼错键」因此表现为「本该 true 的门读成 false」——`gi-gt` 的语义自检把它抓成红。
void readOptionalBool(const LuaValue& table, const std::string& key, const char* file,
    bool& out)
{
    const LuaValue* v = table.find(key);
    if (v == nullptr)
        return;
    if (v->kind != LuaValue::Kind::Bool)
        throw std::runtime_error(std::string(file) + ": 键 " + key + " 不是布尔");
    out = v->boolean;
}

bool fileExists(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return static_cast<bool>(in);
}

/// 配置的**门位语义**：runtime.lua 的 rtgi.reference + headless、scene.lua 的
/// ao.strength、diagnostics.lua 的 rpc（RT 恒前置，`rtgi.enabled` 键已删）。`gi-gt` 用它
/// 替代「按字符格式钉 lua 文本」——
/// 后者对同一语义的不同排版（单行 grid / 多行 ao）会误红，而拼错键仍表现为缺省值。
void loadConfigGates(const std::string& configDir, const LuaValue& runtimeRoot,
    const LuaValue& sceneRoot, RtgiSceneFacts& facts)
{
    const char* file = "runtime.lua";
    readOptionalBool(runtimeRoot, "headless", file, facts.headless);
    if (const LuaValue* rtgi = runtimeRoot.find("rtgi");
        rtgi != nullptr && rtgi->kind == LuaValue::Kind::Table) {
        readOptionalBool(*rtgi, "reference", file, facts.rtgiReference);
        readOptionalBool(*rtgi, "surface_probes", file, facts.rtgiSurfaceProbes);
        readOptionalBool(*rtgi, "direct_gt", file, facts.rtgiDirectGt);
        // 同名键**计数**（`find` 只回第一条；重复时 lua 的「后写覆盖前写」不报错）。
        // 2AFC 的 GT 臂靠工具往这张表里插一行 `direct_gt = true,`，冻结配置若已写了这枚键，
        // 插完就是两枚同名键 ⟹「哪一臂」没有唯一答案（理由 → rtgi_hits.h 字段注释）。
        // 🔴 必须数**文本**：真 lua 解析会把同名键折叠成最后一条，解析后的表永远只有 1 枚
        // （2026-11-12 从子集解析器换成 lua_cpp 时实测；删掉这条文本计数会让 gi-ab 的守卫恒绿）。
        std::ifstream runtimeIn(configDir + "/runtime.lua", std::ios::binary);
        if (!runtimeIn)
            throw std::runtime_error("runtime.lua: 读不到（direct_gt 同名键计数需要原文）");
        const std::string runtimeText{std::istreambuf_iterator<char>{runtimeIn},
            std::istreambuf_iterator<char>{}};
        facts.rtgiDirectGtKeys = static_cast<uint32_t>(
            countTableKeyHits(runtimeText, "rtgi", "direct_gt", file));
    }
    if (const LuaValue* ao = sceneRoot.find("ao");
        ao != nullptr && ao->kind == LuaValue::Kind::Table) {
        if (const LuaValue* strength = ao->find("strength")) {
            if (strength->kind != LuaValue::Kind::Number)
                throw std::runtime_error("scene.lua: ao.strength 不是数字");
            facts.aoStrengthPresent = true;
            facts.aoStrength = strength->number;
        }
    }
    const std::string diagPath = configDir + "/diagnostics.lua";
    if (fileExists(diagPath))
        readOptionalBool(parseLuaFile(diagPath, LuaDataRole::ConfigEngine), "rpc", "diagnostics.lua", facts.rpc);
}

/// 网格 res / rays_per_probe 读取与值域校验（`rtgi.grid` 必填两键）。
void loadGridShape(const LuaValue& grid, RtgiGridParams& g, const char* file)
{
    double res[3] = {0, 0, 0};
    readVec3Required(grid, "res", res, file);
    for (int i = 0; i < 3; ++i) {
        if (res[i] != std::floor(res[i]) || res[i] < 2.0 || res[i] > 4096.0)
            throw std::runtime_error(std::string(file)
                + ": rtgi.grid.res 每维必须是 [2,4096] 的整数（含两端点格点阵）");
        g.res[i] = static_cast<uint32_t>(res[i]);
    }
    const double rays = needNum(grid, "rays_per_probe", file);
    if (rays != std::floor(rays) || rays < 1.0 || rays > 1048576.0)
        throw std::runtime_error(std::string(file)
            + ": rtgi.grid.rays_per_probe 必须是 [1,2^20] 的整数");
    g.raysPerProbe = static_cast<uint32_t>(rays);
}

/// 读取场景模型实体的 sidecar `asset.aabb`（build/kdx/models 与引擎实际装载副本同源）。
std::vector<RtgiGridAssetBounds> loadGridAssetBounds(
    const std::vector<SceneEntityDesc>& entities)
{
    std::vector<RtgiGridAssetBounds> assetBounds;
    std::set<std::string> seen;
    for (const auto& e : entities) {
        if (e.type != "model" || !seen.insert(e.file).second)
            continue;
        const fs::path modelPath = fs::path(e.file).is_absolute()
            ? fs::path(e.file) : fs::path(buildKdxDir()) / e.file;
        const fs::path sidecar = sidecarPathFor(modelPath.string());
        std::error_code ec;
        if (!fs::exists(sidecar, ec) || ec)
            continue;
        auto profile = loadAssetProfile(sidecar.string());
        if (!profile)
            throw std::runtime_error("rtgi-grid: sidecar " + sidecar.string()
                + " 解析失败: " + profile.error().message);
        if (!*profile || !(*profile)->asset.aabb)
            continue;
        assetBounds.push_back(RtgiGridAssetBounds{
            .file = e.file, .aabb = *(*profile)->asset.aabb,
            .unitScale = (*profile)->asset.unitScale});
    }
    return assetBounds;
}

/// 有效网格 AABB：显式成对键 > 资产推导（+padding）> RuntimeConfig 默认（与引擎同一规则）。
void loadGridAabb(const LuaValue& grid, const std::vector<SceneEntityDesc>& entities,
    RtgiSceneFacts& facts, const char* file)
{
    RtgiGridParams& g = facts.grid;
    const bool hasMin = grid.find("aabb_min") != nullptr;
    const bool hasMax = grid.find("aabb_max") != nullptr;
    double explicitMin[3] = {0, 0, 0};
    double explicitMax[3] = {0, 0, 0};
    if (hasMin)
        readVec3Required(grid, "aabb_min", explicitMin, file);
    if (hasMax)
        readVec3Required(grid, "aabb_max", explicitMax, file);
    const RuntimeConfig defaults;
    const std::array<double, 3> minIn{
        hasMin ? explicitMin[0] : defaults.rtgiGridAabbMin[0],
        hasMin ? explicitMin[1] : defaults.rtgiGridAabbMin[1],
        hasMin ? explicitMin[2] : defaults.rtgiGridAabbMin[2]};
    const std::array<double, 3> maxIn{
        hasMax ? explicitMax[0] : defaults.rtgiGridAabbMax[0],
        hasMax ? explicitMax[1] : defaults.rtgiGridAabbMax[1],
        hasMax ? explicitMax[2] : defaults.rtgiGridAabbMax[2]};
    const std::array<uint32_t, 3> configuredRes{g.res[0], g.res[1], g.res[2]};
    auto resolved = resolveRtgiGridBounds(hasMin, hasMax, minIn, maxIn, entities,
        loadGridAssetBounds(entities), configuredRes);
    if (!resolved)
        throw std::runtime_error("rtgi-grid: " + resolved.error());
    g.aabbExplicit = resolved->source == RtgiGridBoundsSource::Explicit;
    for (int i = 0; i < 3; ++i) {
        g.aabbMin[i] = resolved->aabb.min[i];
        g.aabbMax[i] = resolved->aabb.max[i];
        g.res[i] = resolved->res[i];
        if (!(g.aabbMax[i] > g.aabbMin[i]))
            throw std::runtime_error(std::string(file)
                + ": rtgi.grid.aabb_max 必须逐分量 > aabb_min");
    }
}

/// `rtgi.grid` 子表 → RtgiGridParams（有效 AABB 口径）。
/// 缺 `rtgi`/`grid`/空表 = present false；成对显式 AABB 原样使用；缺失则从资产 sidecar 推导。
void loadGridParams(const std::string& configDir,
    const std::vector<SceneEntityDesc>& entities, RtgiSceneFacts& facts)
{
    const char* file = "runtime.lua";
    const LuaValue root = parseLuaFile(configDir + "/runtime.lua", LuaDataRole::ConfigEngine);
    const auto* rtgi = root.find("rtgi");
    if (rtgi == nullptr || rtgi->kind != LuaValue::Kind::Table)
        return;
    const auto* grid = rtgi->find("grid");
    if (grid == nullptr || grid->kind != LuaValue::Kind::Table)
        return;
    if (grid->names.empty() && grid->items.empty())
        return;  // 空表 = "用引擎默认"，见上
    facts.grid.present = true;
    loadGridShape(*grid, facts.grid, file);
    loadGridAabb(*grid, entities, facts, file);
}

/// 按生效场景档装 entities：声明 shader_playground 的交付配置读 playground.lua 当前 profile
/// 的 scene_profile；未声明的 qa 目录回落 scene.lua（与引擎启动投影同一条规则）。有生效档 =
/// 走引擎组合链；没有 = 保留原来的严格 Lua 解析（坏数据用例依赖它的严格面）。
void loadEntitiesFromConfig(const std::string& configDir, const LuaValue& sceneRoot,
    const std::vector<LoadedPreset>& presets, RtgiSceneFacts& facts,
    std::vector<SceneEntityDesc>& entitiesOut)
{
    const std::string effectiveProfile = deliveryEffectiveSceneProfileName(configDir);
    if (effectiveProfile.empty() && sceneRoot.find("scene_profile") == nullptr) {
        loadEntities(sceneRoot, presets, facts);
        return;
    }
    auto composed = effectiveProfile.empty()
        ? loadSceneConfig(configDir + "/scene.lua")
        : loadSceneConfigProfile(configDir + "/scene.lua", effectiveProfile);
    if (!composed)
        throw std::runtime_error("scene.lua: " + composed.error().message);
    loadEntitiesComposed(composed->entities, presets, facts);
    entitiesOut = composed->entities;
}

RtgiSceneFacts loadRtgiSceneFacts(const std::string& configDir,
    const std::string& presetPathOverride)
{
    RtgiSceneFacts facts;
    const std::string presetPath = presetPathOverride.empty()
        ? projectRoot() + "/kdx/data/presets/procedural_presets.lua"
        : presetPathOverride;
    const std::vector<LoadedPreset> presets = loadPresets(presetPath);
    const LuaValue sceneRoot = parseLuaFile(configDir + "/scene.lua", LuaDataRole::ConfigEngine);
    std::vector<SceneEntityDesc> entities;
    loadEntitiesFromConfig(configDir, sceneRoot, presets, facts, entities);
    // 债-172：environment.hdr（缺段 = 无环境 ⟹ 天空判据点名"无天空可判"）
    if (const auto* envT = sceneRoot.find("environment"); envT != nullptr)
        if (const auto* hdr = envT->find("hdr");
            hdr != nullptr && hdr->kind == LuaValue::Kind::String)
            facts.envHdr = hdr->str;
    facts.tMax = needNum(parseLuaFile(configDir + "/camera.lua", LuaDataRole::ConfigEngine), "far", "camera.lua");
    if (facts.tMax <= 0.0)
        throw std::runtime_error("camera.lua: far 必须 > 0");
    // `fovDegrees` 可选（缺省 = 走引擎默认），但**在场就必须是数字**：`gi-ab` 拿它与写死的
    // `kGiAbFovDegrees` 对账，而「键写成字符串」被读成 0 之后对账必然红——报错点却像
    // 「机位 fov 变了」。错型当场抛，指对人。
    if (const LuaValue* fov = parseLuaFile(configDir + "/camera.lua", LuaDataRole::ConfigEngine).find("fovDegrees");
        fov != nullptr) {
        if (fov->kind != LuaValue::Kind::Number)
            throw std::runtime_error("camera.lua: fovDegrees 不是数字");
        facts.cameraFovPresent = true;
        facts.cameraFovDegrees = fov->number;
    }
    loadGridParams(configDir, entities, facts);
    loadConfigGates(configDir, parseLuaFile(configDir + "/runtime.lua", LuaDataRole::ConfigEngine), sceneRoot, facts);
    return facts;
}

}  // namespace Knodax::imgqa
