// rtgi_scene_facts.cpp —— `rtgi-hits` 的**数据消费层**（缝 = 输入形态与失效形态）。
//
// 输入 = 磁盘上的 lua 文本（rgl/data/procedural_presets.lua + <config>/scene.lua +
// <config>/camera.lua）；失效形态 = 「该炸的时候没炸」（解析器把坏数据读成好数据）。
// 本层不认识射线、不认识 hits.bin、不做任何几何算术（那是 rtgi_closed_form.cpp）。
//
// 🔴 为什么存在这一层而不是手抄场景数值（AGENTS 项目哲学第 1 条）：单一来源不承重，
// **访问路径必须消费那个来源**才承重。四枚预设的几何（半轴/半径/面数）与实体摆位
// 只住在两份数据档里；本文件是闭式侧读它们的唯一通道。数值出处注释（为什么薄板住在
// 预设半轴、为什么地面 geometry 缺省 = 继承盒那枚）在数据档头部，本处不重述。
//
// 解析器是 **lua 表字面量的子集**（数字/字符串/布尔/嵌套表/`--` 行注释），不是 lua：
// 三份被消费的文件都只用到这个子集，且子集外的东西（函数调用、`[==[`、多行注释）
// 出现即**抛**——「顺手支持一下」的代价是把读不懂的东西静默读成缺省值。
#include "rtgi_hits.h"

#include "imgqa.h"

#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

// ── lua 表字面量子集解析器 ────────────────────────────────────────────────────

struct LuaValue {
    enum class Kind { Bool, Number, String, Table } kind = Kind::Table;
    bool boolean = false;
    double number = 0.0;
    std::string str;
    // 命名字段（**保序**：entities 的声明序 = objectSlot 的领取序，乱序 = 排错实例）。
    // ⚠ 两条平行向量而不是 vector<pair<string, LuaValue>>：std::pair **不支持**不完整类型
    // （LuaValue 此刻正在定义），libstdc++ 的 type_traits 当场炸（实测）；std::vector 自
    // C++17 起条件支持，items 同构可用。
    std::vector<std::string> names;
    std::vector<LuaValue> vals;
    /// 位置项（`{ 1, 2, 3 }` 数组部分；与命名字段分开存，`{ a=1, {2} }` 两种都可能有）。
    std::vector<LuaValue> items;

    const LuaValue* find(const std::string& name) const
    {
        for (size_t i = 0; i < names.size(); ++i)
            if (names[i] == name)
                return &vals[i];
        return nullptr;
    }
};

[[noreturn]] void luaFail(const std::string& file, const std::string& msg)
{
    throw std::runtime_error(file + ": lua 解析失败 —— " + msg);
}

struct LuaParser {
    const std::string& file;
    const std::string& src;
    size_t pos = 0;

    void skipWs()
    {
        for (;;) {
            while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos])))
                ++pos;
            if (pos + 1 < src.size() && src[pos] == '-' && src[pos + 1] == '-') {
                if (pos + 3 < src.size() && src[pos + 2] == '[' && src[pos + 3] == '[')
                    luaFail(file, "不支持长注释 --[==[（被消费的三份文件都没有它，出现 = 先读再扩）");
                while (pos < src.size() && src[pos] != '\n')
                    ++pos;
                continue;
            }
            return;
        }
    }

    bool eat(char c)
    {
        skipWs();
        if (pos < src.size() && src[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    void expect(char c)
    {
        if (!eat(c))
            luaFail(file, "期望 '" + std::string(1, c) + "'，位置 " + std::to_string(pos));
    }

    std::string ident()
    {
        skipWs();
        const size_t start = pos;
        while (pos < src.size() && (std::isalnum(static_cast<unsigned char>(src[pos]))
                                       || src[pos] == '_'))
            ++pos;
        if (pos == start)
            luaFail(file, "期望标识符，位置 " + std::to_string(start));
        return src.substr(start, pos - start);
    }

    LuaValue number()
    {
        skipWs();
        const size_t start = pos;
        if (pos < src.size() && (src[pos] == '-' || src[pos] == '+'))
            ++pos;
        while (pos < src.size() && (std::isdigit(static_cast<unsigned char>(src[pos]))
                                       || src[pos] == '.' || src[pos] == 'e' || src[pos] == 'E'
                                       || ((src[pos] == '-' || src[pos] == '+')
                                              && (src[pos - 1] == 'e' || src[pos - 1] == 'E'))))
            ++pos;
        LuaValue v;
        v.kind = LuaValue::Kind::Number;
        try {
            v.number = std::stod(src.substr(start, pos - start));
        } catch (const std::exception&) {
            luaFail(file, "数字解析失败：'" + src.substr(start, pos - start) + "'");
        }
        return v;
    }

    LuaValue stringLit()
    {
        const char quote = src[pos];
        LuaValue v;
        v.kind = LuaValue::Kind::String;
        ++pos;
        while (pos < src.size() && src[pos] != quote) {
            if (src[pos] == '\\') {
                ++pos;
                if (pos >= src.size())
                    break;
            }
            v.str.push_back(src[pos]);
            ++pos;
        }
        expect(quote);
        return v;
    }

    /// 表的一项：命名字段（`name = value`）或位置项（value，含裸布尔）。
    void item(LuaValue& v)
    {
        std::string key;
        LuaValue val = LuaValue {};
        bool ready = false;
        if (pos < src.size() && (std::isalpha(static_cast<unsigned char>(src[pos]))
                                   || src[pos] == '_')) {
            key = ident();
            skipWs();
            if (pos < src.size() && src[pos] == '=') {
                ++pos;
            } else if (key == "true" || key == "false") {
                // 裸布尔 = 位置项（`{ true, false }`；被消费的三份文件没有它，但它是
                // 子集内的合法 lua，读对它零成本，读错它才是坑）
                val.kind = LuaValue::Kind::Bool;
                val.boolean = key == "true";
                ready = true;
                key.clear();
            } else {
                luaFail(file, "标识符 '" + key + "' 后既不是 '=' 也不是布尔字面量"
                                 "（方法调用/索引语法不在子集里）");
            }
        }
        if (!ready)
            val = value();
        if (key.empty())
            v.items.push_back(std::move(val));
        else {
            v.names.push_back(std::move(key));
            v.vals.push_back(std::move(val));
        }
    }

    LuaValue table()
    {
        LuaValue v;
        v.kind = LuaValue::Kind::Table;
        expect('{');
        for (;;) {
            skipWs();
            if (eat('}'))
                return v;
            // 位置项 or 命名字段？（`name =` 之外的都是位置项；`[数字] =` 索引形态与函数
            // 调用被消费的三份文件都没有，出现即抛——见文件头）
            item(v);
            if (eat(','))
                continue;
            skipWs();
            if (eat('}'))
                return v;
            luaFail(file, "表项后期望 ',' 或 '}'，位置 " + std::to_string(pos));
        }
    }

    LuaValue value()
    {
        skipWs();
        if (pos >= src.size())
            luaFail(file, "值缺失（文件截断？）");
        if (src[pos] == '{')
            return table();
        if (src[pos] == '"' || src[pos] == '\'')
            return stringLit();
        if (src.compare(pos, 4, "true") == 0) {
            pos += 4;
            LuaValue v;
            v.kind = LuaValue::Kind::Bool;
            v.boolean = true;
            return v;
        }
        if (src.compare(pos, 5, "false") == 0) {
            pos += 5;
            LuaValue v;
            v.kind = LuaValue::Kind::Bool;
            v.boolean = false;
            return v;
        }
        if (std::isdigit(static_cast<unsigned char>(src[pos])) || src[pos] == '-'
            || src[pos] == '.')
            return number();
        luaFail(file, "不认识的 token，位置 " + std::to_string(pos) + "（子集 = 数字/字符串/布尔/表）");
    }

    LuaValue topLevel()
    {
        skipWs();
        if (src.compare(pos, 6, "return") == 0)
            pos += 6;
        LuaValue v = value();
        skipWs();
        eat(';');
        skipWs();
        if (pos != src.size())
            luaFail(file, "return 值之后还有内容（多返回值不在子集里）");
        return v;
    }
};

std::string readFileOrThrow(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到数据档: " + path);
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

LuaValue parseLuaFile(const std::string& path)
{
    const std::string text = readFileOrThrow(path);
    LuaParser p {path, text};
    return p.topLevel();
}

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
    const LuaValue root = parseLuaFile(path);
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

}  // namespace

/// entities → 实例表。**slot = proc entity 的声明序**（引擎侧契约：registerSceneEntities
/// 按 scene.entities 顺序遍历、每枚合成模型一个图元领一个 objectSlot，
/// rgl/main_scene.cppm + model_importer_impl.cppm:381；仪器侧另有「TLAS 实例数 == 本表
/// 条数」的守卫兜住这条前提被未来改动破坏）。含不可建模 entity ⟹ 弱模式（slot 不赋值）。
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
        const std::string type = needStr(e, "type", file);
        const LoadedPreset* preset = nullptr;
        for (const auto& p : presets)
            if (p.type == type)
                preset = &p;
        if (preset == nullptr) {
            allProc = false;
            if (firstUnmodeled.empty())
                firstUnmodeled = "type = \"" + type + "\"（非 proc 预设：glb/cube 的几何"
                    "闭式侧没有模型）";
            continue;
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
        fillPose(inst, e, file);
        facts.instances.push_back(std::move(inst));
    }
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

/// `rtgi.grid` 子表 → RtgiGridParams。三种形态三种行为（决定 F 的字面兑现）：
///  · 缺 `rtgi` / 缺 `grid` / **`grid = {}` 空表** = present false，**不炸**。空表是交付配置
///    （configs/runtime.lua）的写法，意思是"全部用 RuntimeConfig 成员默认值"——默认值的唯一
///    真相源在引擎侧，闭式侧**不许抄一份**（抄了就是第二个来源，引擎改默认值它静默漂）。
///    所以本仪器（rtgi-grid）遇到 present false 自己抛"配置里没写"，而不是替它补默认值。
///  · 子表在场但键缺/键坏 = 抛（写了半截 = 手误，与"没写"是两件事）。
void loadGridParams(const std::string& configDir, RtgiSceneFacts& facts)
{
    const char* file = "runtime.lua";
    const LuaValue root = parseLuaFile(configDir + "/runtime.lua");
    const auto* rtgi = root.find("rtgi");
    if (rtgi == nullptr || rtgi->kind != LuaValue::Kind::Table)
        return;
    const auto* grid = rtgi->find("grid");
    if (grid == nullptr || grid->kind != LuaValue::Kind::Table)
        return;
    if (grid->names.empty() && grid->items.empty())
        return;  // 空表 = "用引擎默认"，见上
    RtgiGridParams& g = facts.grid;
    g.present = true;
    readVec3Required(*grid, "aabb_min", g.aabbMin, file);
    readVec3Required(*grid, "aabb_max", g.aabbMax, file);
    double res[3] = {0, 0, 0};
    readVec3Required(*grid, "res", res, file);
    for (int i = 0; i < 3; ++i) {
        if (res[i] != std::floor(res[i]) || res[i] < 2.0 || res[i] > 4096.0)
            throw std::runtime_error(std::string(file)
                + ": rtgi.grid.res 每维必须是 [2,4096] 的整数（含两端点格点阵）");
        g.res[i] = static_cast<uint32_t>(res[i]);
    }
    const double rays = needNum(*grid, "rays_per_probe", file);
    if (rays != std::floor(rays) || rays < 1.0 || rays > 1048576.0)
        throw std::runtime_error(std::string(file)
            + ": rtgi.grid.rays_per_probe 必须是 [1,2^20] 的整数");
    g.raysPerProbe = static_cast<uint32_t>(rays);
    for (int i = 0; i < 3; ++i)
        if (!(g.aabbMax[i] > g.aabbMin[i]))
            throw std::runtime_error(std::string(file)
                + ": rtgi.grid.aabb_max 必须逐分量 > aabb_min");
}

RtgiSceneFacts loadRtgiSceneFacts(const std::string& configDir,
    const std::string& presetPathOverride)
{
    RtgiSceneFacts facts;
    const std::string presetPath = presetPathOverride.empty()
        ? projectRoot() + "/rgl/data/procedural_presets.lua"
        : presetPathOverride;
    const std::vector<LoadedPreset> presets = loadPresets(presetPath);
    const LuaValue sceneRoot = parseLuaFile(configDir + "/scene.lua");
    loadEntities(sceneRoot, presets, facts);
    // 债-172：environment.hdr（缺段 = 无环境 ⟹ 天空判据点名"无天空可判"）
    if (const auto* envT = sceneRoot.find("environment"); envT != nullptr)
        if (const auto* hdr = envT->find("hdr");
            hdr != nullptr && hdr->kind == LuaValue::Kind::String)
            facts.envHdr = hdr->str;
    facts.tMax = needNum(parseLuaFile(configDir + "/camera.lua"), "far", "camera.lua");
    if (facts.tMax <= 0.0)
        throw std::runtime_error("camera.lua: far 必须 > 0");
    loadGridParams(configDir, facts);
    return facts;
}

}  // namespace RGL::imgqa
