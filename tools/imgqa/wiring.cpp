// wiring —— 材质接线表的逐字节 dump（元命令，不起引擎、不读图像）。
//
// 为什么是 imgqa 而不是 /tmp Python：这是"要用来做搬家对账决定"的读数（形态 A 的金标准），
// 按 kdx-diag 的硬规则必须由仓库量具产出。共享装载器 = kdxbase 的 `material_wiring`，
// 于是 imgqa 与引擎侧未来消费方读的是同一张表、同一套 schema 校验，不可能各说各话。
#include "imgqa.h"

#include <cstdio>
#include <expected>
#include <string>

import kdxstd;
import material_wiring;

namespace Knodax::imgqa {

namespace {

/// 数据档路径：源码树 projectRoot() 下（本工具读源树配置，与引擎读 build 副本是同一份内容）。
std::string wiringPath()
{
    return projectRoot() + "/configs/material_wiring.lua";
}

/// 引擎 CWD（build/kdx）——数据档里的 SPV 路径已含 `generated_shaders/` 前缀，基址就用 CWD。
std::string spvDir()
{
    return buildKdxDir();
}

}  // namespace

int cmdWiring()
{
    auto w = loadMaterialWiring(wiringPath());
    if (!w) {
        std::fprintf(stderr, "错误: %s\n", w.error().message.c_str());
        return 3;  // 坏档 = 拒跑（rc=3），不静默拿 C++ 默认集当"表"dump
    }
    const auto d = dumpWiring(*w, spvDir());
    std::fputs(d.text.c_str(), stdout);
    std::printf("RESULT: %s routes=%zu spv=%s\n",
        d.allSpvPresent ? "OK" : "MISSING_SPV", d.routeCount,
        d.allSpvPresent ? "all-present" : "some-missing");
    return d.allSpvPresent ? 0 : 3;
}

}  // namespace Knodax::imgqa
