#pragma once
// 交付/合成**共用例外门**的跨 TU 面（B5 二次拆：engine_profile.cpp 加第 8 枚门后 521 代码行
// > 500，护栏逼的一刀；缝 = 「写盘之后的 read-modify-write 门」住 `engine_profile_gates.cpp`，
// 「配置怎么生成」住 `engine_profile.cpp`）。
//
// 五条门的共同契约（为什么它们是同一族）：
//  · 门闭 = 函数第一行返回 = 一个键都不多写 = 现有判据**逐位不变**（这条性质由门函数自己
//    保证，不靠调用侧记得加 if——这是它们从 makeProfile 里抽出来的原始动机，护栏 = 认知复杂度）；
//  · 门开 = 对已落盘的 profile 目录做 read-modify-write，**写后读回自检**（覆写与自检同一套
//    定位判据，`engine_lua_edit.h`），打偏即抛——「覆写了但没生效」是这类工具最贵的失效。
// 调用顺序有语义（后写的吃前写的结果），唯一出处 = `makeProfile` 调用点注释。

#include "imgqa.h"

#include <string>

namespace Knodax::imgqa {

/// 第 4 枚门：覆写 `shadow.lua` 软影滤波轴（mode/izb/太阳角）。实现与逐条理由 = `engine_profile_gates.cpp`。
void applyShadowRouteGate(const std::string& dir, const ProfileOpts& o);
/// 第 5 枚门：profile 切成一次性截图形态（`headless_size` ← size + RPC 形态）。两条路径共用。
/// 🔴 出图名与帧号**不写配置**——它们是 `POST /shot` 的请求字段（`runEngineOnce` 的 `ShotOnce`）。
void applyShotGate(const std::string& dir, const ProfileOpts& o);
/**
 * 把一份**已落盘**的 profile 目录铺成「可被 RPC 驱动」的形态（幂等，两条路径 + 冻结副本共用）：
 *  · `diagnostics.lua` 的 `rpc` ← true、`rpc_port` ← port —— **键在场就替换原行，整个缺席就
 *    追加到 return 表末尾**。追加必须在表尾：Lua 后写的同名键赢，追加在表前面会被先写的那行
 *    盖掉 = 配置里写了、什么都没发生（静默不生效，正是本工具要消灭的形态）。键在场但形状坏
 *    （命中 0/多处）仍抛——宽容只给「整个没这个键」，不给「有键但读不懂」。
 *  · 写后读回自检（`topLevelValueOf` 与覆写同一套定位判据）：不读回就等于「写了」被当成「生效了」。
 *
 * 为什么必须有它：`Engine` 的全部驱动能力（`/shot` `/state` `/quit`）都挂在 `diagnostics.rpc`
 * 这一枚门上，而 `qa/configs` 下的冻结靶配置是最小快照——有的写 `rpc = false`（当年为配置驱动
 * 自截让位），有的整个没写 `rpc_port`。没有这根线，每个复制冻结目录的工具都得自己改写一次，
 * 而"自己改写"的默认形态恰恰是静默不生效。
 * @throws diagnostics.lua / runtime.lua 读不到，或覆写后读回不是给定值
 */
void ensureRpcProfileForm(const std::string& dir, int port = kImgqaRpcPort);
/// 第 6 枚门：覆写 `runtime.lua` 的 `meshlet.shadow_lod`（★18 远级簇 LOD 选级 D）。
void applyShadowLodGate(const std::string& dir, const ProfileOpts& o);
/// 第 7 枚门：覆写 `shadow.lua` 的 `csm.force_cascade`（强制选级诊断键）。
void applyShadowForceCascadeGate(const std::string& dir, const ProfileOpts& o);
/// 第 8 枚门：整值覆写 `scene.lua` 顶层 entities（程序化靶装进交付配置）。
void applyDeliveryEntitiesGate(const std::string& dir, const ProfileOpts& o);
/// 第 9 枚门：覆写 `runtime.lua` 的 `coordinate.rebase`（相对坐标原点 rebase 总闸）。
void applyCoordinateRebaseGate(const std::string& dir, const ProfileOpts& o);
/// 第 10 枚门：把 `runtime.lua` 的 `wet` 块做**关于阈值的对称对比度展开**（债-154 的亚阈值注入）。
/// 🔴 必须两端等量反向：只挪一端会把二值阈值（= 两端点中点）一起挪走 ⟹ 注入退化成
/// 「新旧判据都看得见」，本批「旧绿新红」的核心验收当场失效。
void applyWetContrastGate(const std::string& dir, const ProfileOpts& o);

}  // namespace Knodax::imgqa
