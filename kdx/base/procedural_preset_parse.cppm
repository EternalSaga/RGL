/**
 * procedural_preset_parse —— 程序化预设数据档的**解析与校验**（**纯 CPU、零设备**，kdxbase）。
 *
 * ## 这条缝为什么在这儿（拆的判据 = 输入形态与失效形态，不是"哪个文件有空位"）
 *
 * 本模块只干一件事：**一个路径 → 一张校验过的预设表**。它的输入在磁盘上，所以它的失效形态是
 * "**该炸的时候没炸**"：文件缺失 / lua 语法错 / 沙箱被破（能 require）/ 键名拼错 / 少一段 /
 * 数值非法被静默兜底。这些判据全部是"装载器必须拒绝某些输入"。
 *
 * 而 `procedural_preset_data` 的输入是**一次查表请求**（谁在什么时候装载、按哪条路径装载、
 * 装载几次、失败怎么抛），失效形态是"**该装载的时候没装载 / 该出声的时候没出声**"——
 * 惰性早退过头（出厂场景被拖去要文件）、寻址漂（烘源码树绝对路径）、首装旗说谎。
 * 两种失效形态要各有一套判据，压在同一个文件里就会互相掩护：本刀第一轮就是这么长的
 * （`procedural_preset_data_impl.cppm` 实测 475 代码行 / 上限 500），而下一刀（4b-1 闭式追交器）
 * 要往"校验"那一侧加东西——**那个改动撞的正是这条缝**，所以现在就拆，不等它撞上来。
 *
 * ## 与两个邻居的分工
 *
 * - `procedural_preset_types`：**参数是什么、多坏算坏**（类型 + 阈值 + 判据，零解析依赖）。
 *   本模块吃它的判据函数，**不重述任何阈值数字**。
 * - `procedural_preset_data`：**路径寻址 + 惰性 + 进程内缓存 + 抛口径**。它调用本模块，
 *   方向只有这一条（本模块**不认识**"进程内那一份表"的存在，因此可被工具/测试单独喂路径）。
 *
 * ⚠ 判据口径：本模块**不跑**可用性判据（`checkProceduralPresetsUsable` 在调用方），
 * 那是"装载生命周期"这一侧的决定（惰性之后只有真用到 proc_* 才校验）。测试侧因此能拿到
 * "装载值但没跑可用性判据"的中间态——`tests/test_procedural_presets.cppm` 的三条颜色判据
 * 吃的就是这个形态（否则它们会被启动校验带着响，见 §1.9.6 踩坑第 2 条）。
 */
export module procedural_preset_parse;

export import procedural_preset_types;  // 类型 + 判据 + 阈值（消费者一句 import 拿全）

import kdxstd;
import vkerror;  // Error / ErrorCode（所有失败都走全项目错误契约）

namespace Knodax {

/**
 * 一个路径 → 一张**校验过**的预设表（全项目唯一一条"读这份档"的解析链）。
 *
 * 依次做：文件可打开性探测 → 沙箱执行（禁 IO / require）→ 取 `presets` 段（并 lint 根键）
 * → 逐条解析（未知键 = 错误，不是 warn）→ 几何继承（ground 吃盒的半轴）→ 结构判据
 * → 值域判据。**任何一步失败都返回点名文件与键路径的 `Error`，没有任何一条路径回落默认值。**
 *
 * ⚠ **不跑**可用性判据（颜色两两不同 / 地面明显暗 / 墙是薄板）——那是装载生命周期的决定，
 * 见接口头注释。⚠ **不打日志**——日志归调用方（"装载成功"这个指纹只在该侧真成功时才该留下）。
 * @param path 数据档路径（**空 = 失败**，本函数不知道"内置路径"是什么，也不去猜）
 * @return 校验过的表；失败 = `ConfigLoadFailed`
 */
export [[nodiscard]] std::expected<ProceduralPresetTable, Error> parseProceduralPresetFile(
	std::string_view path);

}  // namespace Knodax
