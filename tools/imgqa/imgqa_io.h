#ifndef RGL_IMGQA_IO_H
#define RGL_IMGQA_IO_H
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
// 排查者按文案找仪器。丢掉前缀 = 把排查者送到别的仪器那里去（`gi_ab_capture.cpp:33` 的注释为
// 同一条理由拒绝复用 `gi_gt_capture.cpp` 的读函数）。
//
// ## 不在本层的重复（只登记，本批不动）
//
//   · `engine_profile.cpp:39` 与 `engine_profile_gates.cpp:27` 各还有一份名为 `readFile` 的读文本
//     （本批只收了它们那两份**写**）；
//   · `gi_gt_capture.cpp:40` `readGiGtFileText`、`gi_ab_capture.cpp:35` `readText` /
//     `gi_ab_capture.cpp:43` `writeText` 同形；
//   · `gi_ab.cpp:226` 是第 6 份写副本。**本批把它从 `writeTextFile` 改名成
//     `writeGiAbTextFile`**：本层函数就叫 `writeTextFile`，同一个 TU 里出现两个同名写函数会遮住
//     共用层那份（编得过，但没人会去核对绑定的是谁）；**行为一字未改**，下一批合并时要带前缀
//     （它自己的文案 = `gi-ab: 写不出 `，与本层的 `写不进文件: ` 不同）。
//
// 要不要一起收，等下一批按同样口径量，不在这里顺手改。
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace RGL::imgqa {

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
/// @throw std::runtime_error 打不开（父目录不存在、无权限、是目录），消息 = `"写不进文件: " + p`。
void writeTextFile(const std::filesystem::path& p, std::string_view text);

}  // namespace RGL::imgqa

#endif
