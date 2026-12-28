#ifndef KDX_IMGQA_IO_H
#define KDX_IMGQA_IO_H
// imgqa_io —— 文件读写的**唯一口径层**（不属于任何一台仪器，故单独一个 TU）。
//
// ## 为什么这是一条缝（判据 = 职责边界，不是"哪个文件有空位"）
//
// 「整份读一个文件 → 读不到就抛、文案点名文件」这件事此前在 imgqa 里有 14 份
// `readFileText` + 7 份 `readFileBytes` + 5 份写文件，各住各自仪器的 TU。它们不是"两份口径"
// （没有任何判据住在这几行里），但**副本必然漂**是实测出来的，不是推的：合并前这 26 份里已经
// 漂出两处真实差异 ——
//   ① `shadow_swim_wall_target.cpp` 那份 `readFileText` 少了 `std::ios::binary`（其余 13 份都有）；
//   ② 5 份写文件里只有 `shadow_cutout.cpp` 那份检查 `if (!out) throw`，其余 4 份写失败静默继续
//      （配置副本没落盘 ⟹ 引擎拿旧配置跑完，读数码在 stdout 上照样好看）。
// 两处都不会让任何一条判据变红。① 那处读的是 manifest、只喂 `json::parse`，而 Linux 上两种模式
// 字节相同、Windows 文本模式读只是把 `CRLF` 折成 `LF`（两种换行在 JSON 里都合法）⟹ 它今天**没有
// 可观察后果**，这正是它能躲着所有判据的原因；留着它的代价是下一个人照抄这份写法去读**字节**
// （`readFileBytes` 那一族）时，就真会静默改到参与对账的字节。② 要磁盘满 / 目录只读才现形。
// 这就是"看起来已完工"的形态——函数在、文案在、行为已经不一样。
//
// ## 这一层只负责什么
//
// 字节进 / 字节出 + 一条"打不开就说不出话"的失败约定。它不认识 manifest、不认识 lua、不认识
// 任何一台仪器的文件名与判据；换库（`std::expected` 传播错误 / mmap）只动这里。
// 报错前缀留在调用方是**有意的**：`ao-gt: 读不到文件 …` 与 `gi-ab: 读不到 …` 各点自己仪器的名，
// 排查者按文案找仪器。三个函数的 `errorPrefix` 默认值就是各份副本原来的文案；没有这个参数，
// 各仪器只能继续抄一份样板来保住自己的名字（`gi_ab_capture.cpp` 合并前的注释就是这么写的）。
//
// ## 不在本层的重复（登记，本批不动）
//
// 第 1 批收了 21 份读 + 5 份写；第 2 批收了 `engine_profile.cpp` / `engine_profile_gates.cpp`
// 的 `readFile`、`engine_profile_camera.cpp` 的 `readText` / `writeText`、`gi_gt_capture.cpp` 的
// `readGiGtFileText` / `readGiGtFileBytes`、`gi_ab_capture.cpp` 的 `readText` / `writeText`、
// `gi_ab.cpp` 的 `writeGiAbTextFile`。**下面 A–D 仍未收，别当已合并。**
//
// A. 同形、只差文案前缀 ⟹ 下一批带前缀直接并入（括号里是它现在的原话）：
//    · `judgments_table.cpp` `readWholeFile`（`判据数据档打不开: ` + 路径）
//    · `imgqa_lua_data.cpp` `readFileOrThrow`（`读不到数据档: ` + 路径）
//    · `regions_instrument.cpp` `readBytesOrThrow`（`regions：读不到文件 ` + 路径）
// B. 文案不是「前缀 + 路径」形态——路径后面还挂一句"怎么办 / 归因方向"，前缀参数装不下。收它们
//    要先给本层定一件事：加后缀参数，还是像 `rtgi_grid_engine.cpp::readGridBin` 那样 catch 住再
//    改写文案（已有先例，但那是把共用层的消息扔掉重来）。**这是 API 决定，不是搬移**：
//    `gi_ab_score.cpp` `readWholeText`、`gi_ab_artifact.cpp::giAbReadKey`、
//    `gi_gt_direct_io.cpp::readBytes(path, what)`、`regions_instrument.cpp::readFrameManifest`。
// C. 带领域守卫，**本层不该收**（守卫就是它的价值）：`gi_gt_capture.cpp::readGiGtBin` 与
//    `ao_gt.cpp::readBin`（先 `fs::exists` 才报"没落盘"，把"文件不在"和"打不开"分成两条归因）、
//    `rtgi_grid_engine.cpp::readGridBin`、`rtgi_hits.cpp::readBinOrThrow`。
// D. selftest 专用的裸读写（`selftest_shadow_profile.cpp` 两份 / `selftest_gi_ab_disk.cpp` 两份
//    / `selftest_rtgi.cpp` 一份）：五份全都不检查打开失败，其中 `selftest_shadow_profile.cpp`
//    那份读还少了 `ios::binary`——同头注上面那两类漂移，但只喂测试自己写的临时文件，下一条断言
//    就会红，不算"静默拿旧产物"。要不要收取决于一个还没定的问题：selftest 里"打不开"该报成
//    IO 失败还是判据失败。
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Knodax::imgqa {

/// 整份读一个文本文件（**一律以二进制模式打开**：文本模式在 Windows 上会把 `CRLF` 折成 `LF`，
/// 而这里的返回值常被拿去逐子串对账（键行、回显 needle、花括号配对），换行形态不该由 IO 层决定）。
/// @param p 路径（相对路径按进程 CWD 解析，与各仪器既有行为一致）。
/// @param errorPrefix 失败文案前缀，最终消息 = `errorPrefix + p.string()`；各台仪器点自己的名。
/// @return 文件全文（空文件返回空串；"文件在但内容为空"由调用方的判据负责）。
/// @throw std::runtime_error 打不开（不存在、无权限、是目录）。
[[nodiscard]] std::string readTextFile(const std::filesystem::path& p,
    const char* errorPrefix = "读不到文件: ");

/// 整份读一个二进制文件（png / raw 容器 / cells 字节）。约定同 `readTextFile`：读不到 = 抛，
/// 在这批调用点上"文件不在"永远是失败，不是空字节。
/// @param p 路径。
/// @param errorPrefix 失败文案前缀，最终消息 = `errorPrefix + p.string()`。
/// @return 文件全部字节。
/// @throw std::runtime_error 打不开。
[[nodiscard]] std::vector<uint8_t> readBinaryFile(const std::filesystem::path& p,
    const char* errorPrefix = "读不到文件: ");

/// 整份写一个文本文件（覆盖旧内容，二进制模式 ⟹ 不改动换行字节）。
/// 🔴 打不开**必须抛**：写不进去而继续跑，等于拿上一轮的产物做这一轮的判据（此前 5 份写文件里
/// 4 份不检查，本层是唯一一份，见头注 ②）。⚠ 只判"流能不能开"（与合并前那唯一一份检查的
/// 口径一致）：打开成功但中途写失败（磁盘满）不在本层，未加 `out.good()` 复查。
/// @param p 路径（父目录不存在 = 打不开 = 抛；建目录是调用方的职责）。
/// @param text 要写的全文。
/// @param errorPrefix 失败文案前缀，最终消息 = `errorPrefix + p.string()`；各台仪器点自己的名
///        （与两个读函数的口径一致：`gi-ab: 写不出 …` 这类前缀是排查者找仪器的入口）。
/// @throw std::runtime_error 打不开（父目录不存在、无权限、是目录），消息 = `errorPrefix + p`。
void writeTextFile(const std::filesystem::path& p, std::string_view text,
    const char* errorPrefix = "写不进文件: ");

}  // namespace Knodax::imgqa

#endif
