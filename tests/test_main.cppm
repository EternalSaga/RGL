module;
// DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN 是 doctest 多 TU 用法里**唯一**的实现宿主：
// 其余测试 TU 只 include 头（拿 TEST_CASE/CHECK 声明），靠静态注册对象把用例挂进
// 本 TU 的实现里。**每个 TU 都 define 会 multiple definition 炸链接**（doctest 的
// AssertData 构造 + g_cs 都是非 inline 符号）——已踩过一次，见 tests/CMakeLists.txt。
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>  // doctest 实现 + main（唯一一处，GMF 收敛）

// 单元测试入口（tests/test_main.cppm）——doctest 实现与 main 的**唯一**宿主。
//
// 形状说明（与 main.cppm / main_impl.cppm 同惯例）：doctest 的实现宏放模块接口
// 单元是合法的（它只是展开成一堆全局定义），故这里既是接口单元也是入口单元。
// 若日后 doctest 与本项目模块的 ODR 冲突，拆分方式 = 本文件改为 `module
// test_main:impl;` + 另立接口单元声明（CMake FILE_SET 收实现单元，故接口单元
// 仍需存在）。
export module test_main;

import test_support;
import di_tile_math;
import upscale_trainable_params;  // 阶段 3B-1：参数缓冲字节数（生成契约 sizeof）
import render_graph;

namespace Knodax {

namespace {

// 测试进程启动期的图 buffer 名登记（生产由 main:graph 的 registerGraphResourceNames
// 登记，纯测试没有那条启动路径）：`di.raster` 是默认实现 ⟹ 默认装配图恒含
// `di_tile_lights`，而图编译的 buffer 注册表拒绝未登记名字。字节数口径 = 纯数学层
// `diTileBufferWordCount` × 4（1080p 上界），与后续 Resources 分配同源。
struct DiTileRegistryBootstrap {
	DiTileRegistryBootstrap() {
		registerBufferAttachment(kDiTileBufferResourceName, [] {
			return diTileBufferWordCount(1920u, 1080u) * 4u;
		});
		// 阶段 3B-1：自家上采样参数缓冲（尺寸 = 生成契约 sizeof 单源；生产由 main:graph 登记）。
		registerBufferAttachment(kUpscaleParamBufferName,
			[] { return upscaleTrainableParamsBytes(); });
	}
};
const DiTileRegistryBootstrap kDiTileRegistryBootstrap{};

}  // namespace

}  // namespace Knodax
