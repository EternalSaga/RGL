---
name: kdx-shader-contract
description: 修改 Slang 着色器契约与反射管线——just reflect、scalar block layout、bindless 原则、关键契约文件位置表。触发词：改 shader、slang、schema、反射、reflect、DrawArgs、scene data、generated 产物、字节偏移。
---

# 着色器契约与反射管线

## 流程

- `kdx/shaders/` 的 Slang 在构建时编到 `build/kdx/generated_shaders/`（CWD 必须是 `build/kdx/`）。
- `generated/*.cppm` + `reflection_manifest.txt` 是**已提交产物**：改契约后 `just reflect` 重生成
  并提交；构建开头 `reflection_check` 比对输入 SHA1，忘跑 = FATAL。管线清单唯一真相源 =
  `cmake/KdxReflection.cmake`（别在文档里抄条数）。
- slang 管线走 `reflection_tool slang`（直接查 C API，不产 JSON 中间层）：struct 布局以编译器实查为
  真值（逐字段 `offsetof` static_assert），schema 只做提取清单 + 交叉校验。
- Profile `sm_6_6+spirv_1_6` + `spvDescriptorHeapEXT`。

## 四条硬规则

1. **compute 契约同样走反射，禁止双源**：`shaders/<name>.slang`（struct + push 变量）+
   `shaders/<name>_schema.lua` + `KdxReflection.cmake` 注册 → C++ `import <name>_types_generated`。
   shader 侧 `Buf.Load<T>(i * sizeof(T))`，一个偏移都不写。
   `cull.comp.slang` + `gpu_cull.cppm` 是红线之前的遗留形态，只准维持。
2. **Scalar Block Layout**：反射与 SPV 两处 flag 都写 `-fvk-use-scalar-layout`；依赖
   `scalarBlockLayout` feature（features_config.json + validateFeatures）。
3. **bindless**：push constant 冻结在纯索引级（`DrawArgs` 仅 `objectIndex` 4B）；场景级/每帧数据
   一律进 descriptor heap。shader 端保留 `[[vk::push_constant]]`，CPU 端经 `vkCmdPushDataEXT`
   （`vkCmdPushConstants` 与 heap 互斥，已被 source_checks 禁用）。
4. **字节布局不抄文档**：每个结构都有 `sizeof` / 逐字段 `offsetof` 断言，首选由反射生成物自带。
   要数字去读 static_assert 与 `generated/*_generated.cppm`，别信散文。

## glm 的两个 define 改的是静默错

- `GLM_FORCE_RADIANS` 让 `glm::radians()` 退化成恒等函数（配置字段叫 `fovDegrees`，须手动换算）。
- `GLM_FORCE_DEPTH_ZERO_TO_ONE` 让 clip z ∈ `[0,1]`（线性深度重建 / shadow 比较口径）。

细则以 `kdx/base/model/camera.cppm` / `kdx/base/model/scene_context.cppm` 头注释为准；回归 = `tests/test_camera.cppm`。

## 关键文件

| 位置 | 说明 |
|---|---|
| `shaders/material.slang` | 统一 push 契约：`DrawArgs` 单一真相源 → schema → `material_types_generated` |
| `shaders/scene.slang` | 场景 bindless 契约：`sceneData` + `SceneLight` + `read*` 访问函数 |
| `shaders/pbr.slang` | 共享着色核：GGX / 植被 / IBL / 多灯。**不声明绑定**，资源经函数参数传入；累加次序是语义 |
| `shaders/lights.slang` | 多灯契约 `GpuLight` + `readLightCount` / `readGpuLight` |
| `shaders/env.slang` / `sky.slang` | env cubemap 绑定 4/5 声明 / 天穹射线重建 |
| `shaders/transparent.frag` + 族 | BLEND 前向着色；路由 = `scene_config::resolvePipelineSpecName` |
| `shaders/deferred_geometry.frag` + `light.mesh/frag` | deferred G-buffer 写入 + 全屏逐灯 GGX + skybox |
| `shaders/model_schema.lua` `constants` | 契约常量真相源；`HeapSlotGeometryBase` = 用户槽区起点 |
| `shaders/meshlet_cull.slang` + schema | 逐簇剔除契约，compute 走反射的首个样板 |
| `shaders/cull.comp.slang` + `kdx/frame/services/gpu_cull.cppm` | 🔴 遗留形态勿效仿；DGC 序列契约见 `vk_indirect_commands.cppm` |
| `configs/*.lua` | 运行时配置（luacpp 沙箱）；与 `shaders/*_schema.lua`（build 时契约）是两套机制 |