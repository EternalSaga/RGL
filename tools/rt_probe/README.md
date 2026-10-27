# RTGI 批 1 定点探针

**不参与构建**（`tools/CMakeLists.txt` 不登记本目录，`just build` / `just gates` 都不碰它）。
存在的唯一目的：在写任何 RT 引擎代码之前，用一条命令回答「slang 能不能干这件事」。

## 复现

```bash
SLANGC=$(ls -d build/_deps/slang-prebuilt-src/bin/slangc)
# SLANG_FLAGS 的四个值必须与 cmake/RglSlang.cmake 逐字相同（那是唯一声明点，抄它的理由见该文件头）
$SLANGC tools/rt_probe/probe.slang -target spirv -capability spvDescriptorHeapEXT \
    -profile sm_6_6+spirv_1_6 -fvk-use-scalar-layout -o /tmp/opencode/rt_probe/probe.spv
spirv-dis /tmp/opencode/rt_probe/probe.spv | grep -E "RayQuery|AccelerationStructure"
```

## 2026-10-27 实测读数（slang 2026.16 / 本机）

编译 **RC=0，零警告**。产物头部：

```
OpCapability RayQueryKHR
OpExtension "SPV_KHR_ray_query"
OpDecorate %g_tlas Binding 0 / DescriptorSet 0
%17 = OpTypeRayQueryKHR
%48 = OpTypeAccelerationStructureKHR
OpRayQueryInitializeKHR &this $accelerationStructure $rayFlags $instanceInclusionMask $origin $tMin $direction $tMax
OpRayQueryProceedKHR / OpRayQueryGetIntersectionTypeKHR / OpRayQueryGetIntersectionTriangleVertexPositionsKHR …
```

三条含义：

1. **拍板⑤ 成立**（`docs/rtgi_plan.md` §8）：ray_query 作为三形式统一原语，前端这一环不缺。
   三形式全是普通 compute dispatch，不碰 SBT / raygen-indirect，也就不碰债-140 相邻的命令流面。
2. **不需要新绑定模型**：AS 落成常规 UniformConstant + `Binding/DescriptorSet`，与 env_prefilter
   的「set → heap 偏移」映射同形。
3. **驱动侧不是问号**（同批查的源码，非推断）：
   - spec：`VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR` 在 `VkResourceDescriptorInfoEXT::type`
     的合法枚举里（`Vulkan-Docs/chapters/descriptorheaps.adoc` VUID-11210），且要求地址 256 对齐
     （VUID-11454）。
   - RADV：`radv_WriteResourceDescriptorsEXT` 有 `case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR`
     → `radv_write_accel_struct_descriptor`（`ab/mesa-2625/src/src/amd/vulkan/radv_descriptors.c:262`）
     ⟹ descriptor heap 上放 AS 描述符**已实现**，不是"spec 允许但驱动没写"。
   - 本机 `AMD Radeon 8060S Graphics (RADV STRIX_HALO)` / Mesa 26.2.4：`rayQuery = true`。

## 下一步（本探针的退役条件）

批 1 把 BLAS/TLAS 真装进引擎、ray query compute 跑出第一张命中图之后，本目录的三条结论就该
被引擎里的真代码 + `just test` 用例取代。届时**删掉本目录**，别让它长成第二份"文档说可以"。
