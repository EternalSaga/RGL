// rtgi_grid_arms.cpp —— `rtgi-grid` 的**两条额外臂**（RTGI 批 2 刀 5，§1.11.3 判据成对的后两条）。
//
// 🔴 这条缝按**生命周期阶段**切，不是按行数找空位：`rtgi_grid.cpp` 的基线臂只跑**一次**引擎，
// 它的判据全部吃那一次的产物；本文件的两条臂是为了"判据不是空转"而**再跑**的两次会话——
//  ① 敏感性臂：改一个输入（ground 预设的 baseColor.r），断言输出**朝预测方向、按预测幅度**动。
//     它抓的是"两侧一起错"（颜色根本没进着色器 / 两侧读同一份错数据）——基线判据在结构上
//     看不见这一类：两侧同时错时它们仍然逐位相符。
//  ② 门关臂：关门起跑，断言**零产物 + 零日志行**。"门关零 Vulkan 调用"这条红线的机器形态。
// 两者失效形态都是"引擎会话与差分"（跑没跑、改没改成、还原没还原），与基线的"算子/读盘"
// 不同；且基线判据一行都不依赖它们（它们抛了，正半读数已经在 stdout 上——债-166 同族教训）。
//
// ## ① 的预测为什么是**精确**的（不是统计的）
//
// 两次烘焙吃**同一批射线**（golden 序列、CPU 生成、与场景无关）且几何未变 ⟹ 逐射线命中事实
// 逐位相同（本臂先字节对字节验一遍，不成立就抛——那意味着预测的根基没了）。于是对探针 p：
//
//   Δc_l(p) = (4π/R)·Σ_i [L'_i − L_i]·Y_l(d_i) = (4π/R)·Δρ·Σ_{i ∈ S_p} Y_l(d_i)
//
// 其中 S_p = 该探针命中 ground 的那批射线（直接读 hits.bin）。右边**不含任何随机量**——
// 它就是 GPU 该算出的差。容差因此只剩"两次 float32 累加各带一次舍入"= 2×紧容差。
// 顺带白拿两条性质：g/b 通道必须**逐位不动**（Δρ 只动 r；float3 的三通道累加互不干扰，
// 动了就是通道映射串了），以及"预测幅度必须显著大于容差"（否则本臂在测一件测不到的事）。
//
// 🔴 改的是 **build 副本**的数据档（引擎按 CWD 相对 data/presets/procedural_presets.lua 装载，那份
// 才是它的真相源；改源树 = 越界）。进入前逐字节快照，离开时逐字节还原（析构里做 ⟹ 异常路径
// 也还原）。⚠ 进程被信号杀死时还原不会发生——重跑本命令即可（下一次快照拿到的就是还原后的
// 源树同步值，只要中间没跑过 just build；跑过 build 则 copy_if_different 会先覆盖副本）。

#include "rtgi_grid.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <numbers>
#include <fstream>
#include <sstream>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;

/// 数据档的逐字节快照 + 析构还原（异常路径也还原）。
class PresetBackup {
public:
    explicit PresetBackup(std::string path) : file(std::move(path))
    {
        std::ifstream in(file, std::ios::binary);
        if (!in)
            throw std::runtime_error("rtgi-grid: 读不到数据档副本 " + file
                + "（引擎装载的就是它；敏感性臂没有它就没有'改了什么'的证据）");
        original.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    PresetBackup(const PresetBackup&) = delete;
    PresetBackup& operator=(const PresetBackup&) = delete;
    ~PresetBackup()
    {
        if (restored)
            return;
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(original.data(), static_cast<std::streamsize>(original.size()));
    }
    [[nodiscard]] const std::string& text() const { return original; }
    void write(const std::string& text)
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    void restoreNow()
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(original.data(), static_cast<std::streamsize>(original.size()));
        restored = true;
    }

private:
    std::string file;
    std::string original;
    bool restored = false;
};

/// 把 `role = "wall"` 那枚**预设**条目的 baseColor **第一个**分量抬 +delta（不硬编码任何
/// 颜色值，旧值从文本里读）。定位失败 = 抛（"看起来改了、实际跑在旧值上"正是本臂要防的形态）；
/// 新值越界 (0,1] = 抛（数据档的严格面同其文件头）。
///
/// 🔴 靶为什么是墙而不是地面：数据档自己有一条**可用性判据**（tests/test_procedural_presets.cppm
/// 的"地面线性亮度 ≤ 其余每枚的 1/2"），实机第一跑把地面的 r 抬 +0.25 ⟹ 引擎装载期直接拒绝
/// 启动（exit=255，日志点名"地面没有明显暗于其余每枚"）。抬那条下限 = 改被测方的契约，
/// 所以换一枚**没有那条不变量**的预设：墙变亮只会让"地面最暗"更成立，且两枚墙实体共用同一枚
/// 预设 ⟹ 一次编辑同时改两枚实例，信号更大（Δc₀ ≈ Δρ·Y₀·Ω_墙 ≈ 0.09 = 差分容差的 30 倍）。
std::string editWallRed(const std::string& text, double delta)
{
    const size_t role = text.find("role = \"wall\"");
    if (role == std::string::npos)
        throw std::runtime_error("rtgi-grid: 数据档里没有 role = \"wall\"（敏感性臂的靶没了？）");
    const size_t bc = text.find("baseColor = {", role);
    if (bc == std::string::npos)
        throw std::runtime_error("rtgi-grid: ground 条目里没有 baseColor（敏感性臂无法定位）");
    const size_t numStart = text.find_first_of("0123456789.", bc);
    const size_t numEnd = text.find_first_of(", }", numStart);
    if (numStart == std::string::npos || numEnd == std::string::npos)
        throw std::runtime_error("rtgi-grid: baseColor 第一个分量解析失败");
    const double oldV = std::stod(text.substr(numStart, numEnd - numStart));
    const double newV = oldV + delta;
    if (!(newV > 0.0) || newV > 1.0)
        throw std::runtime_error("rtgi-grid: 敏感性扰动把 baseColor 推出了 (0,1]（严格面）");
    std::ostringstream rep;
    rep.setf(std::ios::fixed);
    rep.precision(3);
    rep << newV;
    return text.substr(0, numStart) + rep.str() + text.substr(numEnd);
}

/// 按 slot 取实例（`RtgiSceneFacts::instances` 声明"按 slot 升序"，但**下标 == slot** 是它的
/// 推论而不是它的定义；用查找而不是下标，场景里少一枚实例时会点名"没有这枚 slot"而不是拿错）。
const RtgiInstance& instanceBySlot(const RtgiSceneFacts& facts, uint32_t slot)
{
    for (const auto& inst : facts.instances)
        if (inst.slot == slot)
            return inst;
    throw std::runtime_error("rtgi-grid: 场景事实里没有 slot " + std::to_string(slot));
}

/// 敏感性预测的逐探针累加器：Σ_{i ∈ S_p} Y_l(d_i)，S_p = 该探针命中**任一被改色实例**的那批
/// 射线。命中事实直接读 hits.bin 的 k+1 编码（🔴 与 GPU 同一份，不是闭式侧重算的命中——
/// 那会把"追交错"混进本臂，红了分不清是谁）。落盘布局 = 探针主序 × 每探针 4R 条。
void accumulateShiftedRays(const GridSensitivityInput& in, uint32_t probe,
    const std::vector<double>& slotDelta, double sum[9])
{
    for (int l = 0; l < 9; ++l)
        sum[l] = 0.0;
    const size_t base = static_cast<size_t>(probe) * in.raysHigh;
    for (uint32_t i = 0; i < in.raysHigh; ++i) {
        const size_t g = base + i;
        const uint32_t slot = in.hitInst->at(g);
        if (slot == 0u || slot - 1u >= slotDelta.size() || slotDelta[slot - 1u] == 0.0)
            continue;
        const double d[3] = {(*in.rays)[g].dx, (*in.rays)[g].dy, (*in.rays)[g].dz};
        for (uint32_t l = 0; l < 9; ++l)
            sum[l] += rtgiSh9Basis(static_cast<int>(l), d);
    }
}

/// 每实例的 r 通道亮度增量（= 引擎实际吃进去的 Δρ，按 slot 索引；未变的实例记 0）。
/// 🔴 从**重读的 facts** 相减得到，不从文本里的 delta 反推——后者是第二个来源。
std::vector<double> redDeltasBySlot(const RtgiSceneFacts& base, const RtgiSceneFacts& edited)
{
    std::vector<double> out(base.instances.size(), 0.0);
    for (const auto& b : base.instances) {
        const auto& e = instanceBySlot(edited, b.slot);
        out[b.slot] = e.cr - b.cr;
    }
    return out;
}

/// 场景里带某个判据角色的实例数（数据档文件头：role 是**判据角色**，按角色找判据对象）。
uint32_t countByRole(const RtgiSceneFacts& facts, const char* role)
{
    uint32_t n = 0;
    for (const auto& inst : facts.instances)
        if (inst.role == role)
            ++n;
    return n;
}

}  // namespace

/// 第二次烘焙的成果 + 预测所需的全部输入（从 runGridSensitivityArm 拆出的**会话段**：它回答
/// "改色 → 重烘 → 还原 → 两次可比吗"，而调用方回答"逐格预测与实测差多少"）。拆的判据 =
/// 生命周期阶段（引擎会话 vs 数值对拍），不是行数：会话段坏了查"跑没跑/还原没还原"，
/// 对拍段坏了查"公式与索引"。
struct RerunResult {
    std::vector<uint8_t> cellsNew;  ///< 改色后的 cells（高档）
    std::vector<double> dRho;       ///< 每实例 r 通道增量（按 slot；未变的记 0）
    double delta = 0.0;             ///< 非零的那个增量（本臂只改一个分量）
    uint32_t shifted = 0;           ///< 吃到该预设的实例数（预设去重 ⟹ 一枚预设可喂多枚实例）
};

/// 改 build 副本 → 重烘 → 读两件 → 重读 facts 取 Δρ → 逐字节还原 → 校验两次可比。
RerunResult rerunWithShiftedPreset(const GridSensitivityInput& in)
{
    PresetBackup backup(in.presetPath);
    // ① 改 build 副本 → 重烘（同一份 profile，只差数据档里那一个数）。
    backup.write(editWallRed(backup.text(), 0.25));
    deleteGridArtifacts(in.runDir, in.raysHigh / kGridRayMultiplier, in.raysHigh);
    const std::string logSens = runGridEngine(in.profile, in.runDir);
    (void)logSens;  // 本臂不解析汇总行：它判的是两次 cells 的**差**，日志里没有它需要的数
    // 债-172：与基线臂同口径 = **只含命中面**的 cells（颜色只影响命中面；total 还含天空，
    // 拿它去对"颜色改动的精确预测"会把天空项算成偏差——两侧读错一个文件就是 6900/6912 红）。
    const auto cellsNew = readGridBin(in.runDir + "/" + gridSurfaceCellsName(in.raysHigh));
    const auto hits2Bytes = readGridBin(in.runDir + "/" + kGridHitsName);
    // ② Δρ 从**重读的 facts** 取（引擎吃的就是那份文件；用文本里的 delta 反推 = 第二个来源）。
    //    🔴 必须在还原之前读——还原之后它就不是"引擎刚吃过的那份"了。
    const RtgiSceneFacts edited = loadRtgiSceneFacts(in.configDir, in.presetPath);
    backup.restoreNow();  // 显式还原（析构兜底），让"改数据档"的作用域在源码上就结束

    // ③ 预测的根基：两次烘焙的逐射线命中事实必须逐位相同（几何没动 ⟹ 这是**可判**的，
    //    不是假设）。不同 = 抛：预测公式整个失效，出坏读数比不读更糟。
    std::vector<uint32_t> hits2(hits2Bytes.size() / 4);
    for (size_t i = 0; i < hits2.size(); ++i)
        hits2[i] = gridU32at(hits2Bytes, i * 4);
    if (hits2 != *in.hitInst)
        throw std::runtime_error(
            "rtgi-grid: 敏感性臂的两次烘焙 hits 不逐位相同（" + std::to_string(hits2.size())
                + " vs " + std::to_string(in.hitInst->size())
                + " 条）——射线/几何应当未变，先查确定性");
    if (cellsNew.size() != in.cellsBase->size())
        throw std::runtime_error("rtgi-grid: 敏感性臂的新 cells 长度与基线不符");

    RerunResult r;
    r.dRho = redDeltasBySlot(*in.facts, edited);
    for (const double d : r.dRho)
        if (d != 0.0) {
            ++r.shifted;
            r.delta = d;
        }
    if (r.shifted == 0u || !(r.delta > 0.0))
        throw std::runtime_error(
            "rtgi-grid: 重读数据档得到 0 枚实例的 r 通道变了（或变成负）——编辑没生效、"
            "或预设去重没把改动传到实例（本臂的整个预测都建立在「引擎确实换了颜色」上）");
    // g/b 必须没动（编辑只碰第一个分量）；动了就是编辑写错了位置，后面的逐位判据会假红。
    for (const auto& b : in.facts->instances) {
        const auto& e = instanceBySlot(edited, b.slot);
        if (e.cg != b.cg || e.cb != b.cb)
            throw std::runtime_error("rtgi-grid: 敏感性扰动改到了 g/b 通道（编辑定位错条目？）");
    }
    r.cellsNew = std::move(cellsNew);
    return r;
}

/// 逐格对拍的读数（从 runGridSensitivityArm 拆出：会话段管「跑没跑 / 还原没还原」，这段管
/// 「预测与实测差多少」，两者坏法不同；拆前单函数认知复杂度 30 > 工具侧阈值 15）。
/// 一格（探针 × 系数）的「预测变化量 vs 实测变化量」成对读数。
struct SensitivityPair {
    uint32_t probe = 0;
    uint32_t coef = 0;
    double pred = 0.0;  ///< 预测 Δc_l = Δρ·(4π/N)·Σ_{命中被改色实例} Y_l
    double meas = 0.0;  ///< 实测 Δc_l = 新 cells − 基 cells（同一批 hits）
};

struct SensitivityRun {
    uint64_t cells = 0, red = 0, significant = 0, channelDrift = 0;
    double maxRatio = 0.0, maxPredicted = 0.0;
    std::string firstRed;
    /// 🔴 「预测变化量 vs 实测变化量」成对样本（主 agent 验收口径：预测必须是**算出来的数**，
    /// 不是"变了就算对"）。取**预测幅度最大**的前 6 格——它们最能证伪预测式；只报最大比值
    /// 会把"预测与实测各错一半但相消"读成绿。
    std::vector<SensitivityPair> pairs;
};

/// 记一条成对样本，按预测幅度保留最大 6 条（格数只有几千，线性挑最小者，不做堆）。
void recordPair(SensitivityRun& run, uint32_t probe, uint32_t l, double pred, double meas)
{
    if (run.pairs.size() < 6) {
        run.pairs.push_back(SensitivityPair {probe, l, pred, meas});
        return;
    }
    size_t worst = 0;
    for (size_t i = 1; i < run.pairs.size(); ++i)
        if (std::abs(run.pairs[i].pred) < std::abs(run.pairs[worst].pred))
            worst = i;
    if (std::abs(pred) > std::abs(run.pairs[worst].pred))
        run.pairs[worst] = SensitivityPair {probe, l, pred, meas};
}

/// 成对样本的读数串（按预测幅度降序打，方便一眼看"最大的那几格预测与实测贴不贴"）。
std::string pairsText(const SensitivityRun& run)
{
    std::vector<size_t> order(run.pairs.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return std::abs(run.pairs[a].pred) > std::abs(run.pairs[b].pred);
    });
    std::string t;
    for (const size_t i : order)
        t += " p" + std::to_string(run.pairs[i].probe) + " c" + std::to_string(run.pairs[i].coef)
            + " 预测" + std::to_string(run.pairs[i].pred) + " 实测"
            + std::to_string(run.pairs[i].meas) + ";";
    return t;
}

/// r 通道：预测 vs 实测（两次 float32 累加之差，容差 = 2×紧容差）。
void compareRedCell(SensitivityRun& run, const float* oldCells, const float* newCells,
    size_t f, uint32_t l, double pred, double tol, uint32_t probe)
{
    const double meas = static_cast<double>(newCells[f + l * 3])
        - static_cast<double>(oldCells[f + l * 3]);
    ++run.cells;
    // 非空性门槛 = 10×容差（注入用 40×，因为注入要**制造**越界；本臂只需区分
    // 「颜色进了着色器」与「没进」，10× 已远超差分测量本身的噪声底）。
    if (std::abs(pred) > 10.0 * tol)
        ++run.significant;
    const double dev = std::abs(meas - pred);
    run.maxPredicted = std::max(run.maxPredicted, std::abs(pred));
    run.maxRatio = std::max(run.maxRatio, tol > 0.0 ? dev / tol : 0.0);
    recordPair(run, probe, l, pred, meas);
    if (dev <= tol)
        return;
    ++run.red;
    if (run.firstRed.size() < 4000)
        run.firstRed += " p" + std::to_string(probe) + " c" + std::to_string(l) + " 预测"
            + std::to_string(pred) + " 实测" + std::to_string(meas) + " Δ" + std::to_string(dev)
            + "/" + std::to_string(tol);
}

/// g/b 通道：Δρ = 0 ⟹ 必须**逐位**不动（float3 的三通道累加互不干扰；动了就是通道映射串了
/// ——这条比"数值在容差内"强，也是"颜色进错分量"的唯一抓法）。
void compareUnchangedCells(SensitivityRun& run, const float* oldCells, const float* newCells,
    size_t f, uint32_t l, uint32_t probe)
{
    for (int ch = 1; ch < 3; ++ch) {
        ++run.cells;
        // 🔴 `continue` 不是 `return`：写成 return 会在 g 通道相等（= 正常情况）时直接结束，
        // **b 通道一次都没被看过**，而分母也从 27/探针 掉到 18/探针（实测 6912 → 4608）。
        // 这条判据的全部意义就是"b 也没动"，静默少判一个通道 = 假绿。
        if (newCells[f + l * 3 + ch] == oldCells[f + l * 3 + ch])
            continue;
        ++run.channelDrift;
        ++run.red;
        if (run.firstRed.size() < 4000)
            run.firstRed += " p" + std::to_string(probe) + " c" + std::to_string(l)
                + "（🔴 只改了 r，g/b 通道却动了）";
    }
}

SensitivityRun compareSensitivityCells(const GridSensitivityInput& in, const RerunResult& rerun)
{
    const float* oldCells = reinterpret_cast<const float*>(in.cellsBase->data());
    const float* newCells = reinterpret_cast<const float*>(rerun.cellsNew.data());
    const double tol = 2.0 * rtgiGridTightTol(in.raysHigh, in.maxRadiance);
    const double scale = 4.0 * std::numbers::pi_v<double> / static_cast<double>(in.raysHigh);
    SensitivityRun run;
    for (uint32_t p = 0; p < in.probeCount; ++p) {
        double sum[9];
        accumulateShiftedRays(in, p, rerun.dRho, sum);
        const size_t f = static_cast<size_t>(p) * kGridCellFloats;
        for (uint32_t l = 0; l < 9; ++l) {
            // 预测 = Δρ · (4π/R) · Σ_{命中被改色实例} Y_l（吃 GPU 自己的命中 ⟹ 无随机量）。
            compareRedCell(run, oldCells, newCells, f, l, rerun.delta * scale * sum[l], tol, p);
            compareUnchangedCells(run, oldCells, newCells, f, l, p);
        }
    }
    return run;
}

Verdict runGridSensitivityArm(const GridSensitivityInput& in)
{
    if (countByRole(*in.facts, "wall") == 0u)
        throw std::runtime_error("rtgi-grid: 场景里没有 role=\"wall\" 的实例（敏感性臂无靶）");
    const RerunResult rerun = rerunWithShiftedPreset(in);
    const SensitivityRun run = compareSensitivityCells(in, rerun);
    // 非空性：预测幅度必须显著大于容差，否则"全绿"是"什么都没测到"的绿（本批点名的假绿形态）。
    return verdictFor("rtgi-grid-sensitivity",
        run.red == 0 && run.significant > 0,
        "改 wall 预设 baseColor.r +" + std::to_string(rerun.delta) + "（"
            + std::to_string(rerun.shifted)
            + " 枚实例吃到该预设）⟹ 预测 vs 实测红 " + std::to_string(run.red) + "/"
            + std::to_string(run.cells) + " 格（其中 g/b 通道漂移 " + std::to_string(run.channelDrift)
            + " 格，判据 = 逐位不动）；最大 偏差/容差 " + std::to_string(run.maxRatio)
            + "，最大 |预测 Δc_l| = " + std::to_string(run.maxPredicted) + "（差分容差 "
            + std::to_string(2.0 * rtgiGridTightTol(in.raysHigh, in.maxRadiance))
            + "，>10× 容差的显著格 " + std::to_string(run.significant) + "/"
            + std::to_string(run.cells) + "）；预测 vs 实测成对样本（按预测幅度降序前 6 格）："
            + pairsText(run)
            + (run.firstRed.empty() ? "" : " 首红:" + run.firstRed) + "；数据档已逐字节还原");
}


Verdict runGridGateOffArm(const std::string& configDir, const std::string& runDir,
    uint32_t raysLow, uint32_t raysHigh)
{
    const std::string profileOff = stageGridProfile(configDir, false);
    deleteGridArtifacts(runDir, raysLow, raysHigh);
    deleteGtArtifacts(runDir);
    const std::string logOff = runGridEngine(profileOff, runDir);
    std::error_code ec;
    const bool anyArtifact = fs::exists(fs::path(runDir) / kGridProbesName, ec)
        || fs::exists(fs::path(runDir) / kGridRaysName, ec)
        || fs::exists(fs::path(runDir) / kGridHitsName, ec)
        || fs::exists(fs::path(runDir) / gridCellsName(raysLow), ec)
        || fs::exists(fs::path(runDir) / gridCellsName(raysHigh), ec);
    // GT 侧产物（刀 6-C）：门关 ⟹ TLAS 不建 ⟹ GT 两类 pass 都不该跑，产物一个都不许出现。
    bool anyGt = false;
    for (const auto& e : fs::directory_iterator(runDir,
             fs::directory_options::skip_permission_denied, ec)) {
        std::error_code tec;
        if (!ec && e.is_regular_file(tec) && e.path().filename().string().starts_with("rt_gt"))
            anyGt = true;
    }
    const GridLogSummary off = parseGridSummary(logOff, false);
    const bool anyLog = off.probes != 0;
    return verdictFor("rtgi-grid-gate-off-zero", !anyArtifact && !anyLog && !anyGt,
        "门关臂：烘焙产物在场=" + std::string(anyArtifact ? "是（🔴 门关还在产出）" : "否（对）")
            + "，GT 产物在场=" + std::string(anyGt ? "是（🔴 门关还跑了 GT）" : "否（对）")
            + "，日志烘焙行=" + std::string(anyLog ? "有（🔴）" : "无（对）")
            + "（产物起跑前已删除 ⟹ 在场就是本次跑的，不是上一次的残留）");
}

}  // namespace RGL::imgqa
