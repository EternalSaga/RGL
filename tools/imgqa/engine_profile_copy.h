#pragma once

#include <string>

#include "imgqa.h"

namespace RGL::imgqa {

/**
 * 交付配置模式的基底：把 `deliveryConfigDir` 里的 .lua/.json **连同子目录**
 *（场景档 `scenes/<name>.lua`）一起拷进 profile 目录。本函数一个键都不覆写。
 *
 * 2026-11-21 场景档迁移后 `configs/scene.lua` 的 `scene_profile` 指向
 * `configs/scenes/<name>.lua`；只拷顶层文件会让 profile 里缺档，引擎启动报
 * 「场景档文件不存在」。从 `engine_profile.cpp` 拆出 = 500 代码行护栏。
 *
 * @param outDir profile 输出目录（已创建）
 * @param o 含 deliveryConfigDir 的 profile 选项
 * @throws std::runtime_error 没有 .lua/.json 或子目录拷贝失败
 */
void copyDeliveryConfig(const std::string& outDir, const ProfileOpts& o);

}  // namespace RGL::imgqa