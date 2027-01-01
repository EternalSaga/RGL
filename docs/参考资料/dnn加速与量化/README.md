# 参考资料 — DNN 矩阵加速与量化（2026-12-31 下载）

配套调研：`docs/DNN加速与量化_调研.md`。仅作阅读参考，规范以文件内来源与日期为准。

## Vulkan / SPIR-V 规范

| 文件 | 内容 |
|---|---|
| `SPV_KHR_cooperative_matrix.html` | SPV_KHR_cooperative_matrix：`OpTypeCooperativeMatrixKHR` / Load / Store / MulAdd |
| `SPV_EXT_cooperative_matrix_maintenance1.html` | SPV_EXT_cooperative_matrix_maintenance1：reduction / conversion / per-element / coordinate |
| `SPV_NV_cooperative_matrix2.html` | SPV_NV_cooperative_matrix2：可变 shape、tensor addressing、block load 等高级能力 |
| `SPV_NV_tensor_addressing.html` | SPV_NV_tensor_addressing（coop matrix2 依赖） |
| `SPV_EXT_float8.html` | SPV_EXT_float8：E4M3 / E5M2 类型与 `Float8CooperativeMatrixEXT` |
| `SPV_KHR_bfloat16.html` | SPV_KHR_bfloat16：BFloat16 类型与 coop matrix capability |
| `SPV_KHR_integer_dot_product.html` | SPV_KHR_integer_dot_product：`OpSDot`/`OpUDot`（DP4A 类） |
| `SPV_KHR_16bit_storage.html`、`SPV_KHR_8bit_storage.html` | 16/8-bit buffer 存储（coop matrix Load/Store 的存储前提） |
| `SPV_VALVE_mixed_float_dot_product.html` | SPV_VALVE_mixed_float_dot_product：fp16/bf16/fp8 混合点积（RADV 可选路径） |
| `VK_KHR_cooperative_matrix_{proposal,appendix}.adoc` | Vulkan `VK_KHR_cooperative_matrix` 提案与扩展说明 |
| `VK_EXT_shader_float8_{proposal,appendix}.adoc` | Vulkan FP8 扩展与类型限制 |
| `VK_NV_cooperative_matrix2_{proposal,appendix}.adoc` | Vulkan 高级 coop matrix 扩展 |
| `VK_EXT_cooperative_matrix_maintenance1_{proposal,appendix}.adoc` | Vulkan maintenance1 扩展 |
| `VK_KHR_shader_integer_dot_product_{proposal,appendix}.adoc` | Vulkan 整数点积扩展 |
| `VK_KHR_shader_bfloat16_{proposal,appendix}.adoc` | Vulkan BF16 扩展 |
| `VK_VALVE_shader_mixed_float_dot_product_appendix.adoc` | Vulkan VALVE 混合浮点点积扩展说明 |

## Slang 文档 / 提案

| 文件 | 内容 |
|---|---|
| `Slang_023_cooperative_matrix_proposal.md` | Slang cooperative matrix 提案：`CoopMat`、`coopMatMulAdd`、Load/Store、SPIR-V 映射 |
| `Slang_CoopMat_stdlib_reference.md.txt` | Slang 官方 `linalg::CoopMat` stdlib 参考（含 shape/类型说明） |
| `Slang_spirv_target_specific.md` | Slang SPIR-V 目标说明（含 `CoopMat` 自动启用 `vk_mem_model`） |

## 量化论文

| 文件 | 内容 |
|---|---|
| `fp8_formats_for_deep_learning_2209.05433.pdf` | Micikevicius et al., *FP8 Formats for Deep Learning*（E4M3 / E5M2 定义，`SPV_EXT_float8` 引用） |
| `quantization_integer_only_jacob2018_1712.05877.pdf` | Jacob et al., *Quantization and Training of Neural Networks for Efficient Integer-Arithmetic-Only Inference*（INT8 量化与训练） |

## 来源与校验

下载日期：2026-12-31。来源 URL：

```text
SPIR-V 扩展（Khronos SPIRV-Registry）:
https://github.khronos.org/SPIRV-Registry/extensions/KHR/SPV_KHR_cooperative_matrix.html
https://github.khronos.org/SPIRV-Registry/extensions/EXT/SPV_EXT_cooperative_matrix_maintenance1.html
https://github.khronos.org/SPIRV-Registry/extensions/NV/SPV_NV_cooperative_matrix2.html
https://github.khronos.org/SPIRV-Registry/extensions/NV/SPV_NV_tensor_addressing.html
https://github.khronos.org/SPIRV-Registry/extensions/EXT/SPV_EXT_float8.html
https://github.khronos.org/SPIRV-Registry/extensions/KHR/SPV_KHR_bfloat16.html
https://github.khronos.org/SPIRV-Registry/extensions/KHR/SPV_KHR_integer_dot_product.html
https://github.khronos.org/SPIRV-Registry/extensions/KHR/SPV_KHR_16bit_storage.html
https://github.khronos.org/SPIRV-Registry/extensions/KHR/SPV_KHR_8bit_storage.html
https://github.khronos.org/SPIRV-Registry/extensions/VALVE/SPV_VALVE_mixed_float_dot_product.html
Vulkan-Docs（GitHub main，proposals/ 与 appendices/）
Slang spec（GitHub main）与 https://docs.shader-slang.org/ 的 CoopMat 参考源
https://arxiv.org/pdf/2209.05433
https://arxiv.org/pdf/1712.05877
```

md5：

```text
690026161b05d8f9d51cb3ed263d4e36  fp8_formats_for_deep_learning_2209.05433.pdf
ae3ba24db141882575515059abfca2fe  quantization_integer_only_jacob2018_1712.05877.pdf
c64c133cefdba647fe7ba99fe686f07c  Slang_023_cooperative_matrix_proposal.md
a84e19d78e179988043a18a7423ed2cb  Slang_CoopMat_stdlib_reference.md.txt
9d1ec245270a50dd43c579f0c9caf2c3  Slang_spirv_target_specific.md
7b28e8348d905064454dd5815af07227  SPV_EXT_cooperative_matrix_maintenance1.html
2da31ea9bf9719433b9d40bacfca14db  SPV_EXT_float8.html
febe1bce896b98af678485e32cd97850  SPV_KHR_16bit_storage.html
e0b05737466fd0059217f8be12858749  SPV_KHR_8bit_storage.html
c85a626458cd8f6791eb70e9a3d29486  SPV_KHR_bfloat16.html
eb9163019f06f83b4ce51d17347cc3a4  SPV_KHR_cooperative_matrix.html
19dc40f40cd38b131bc21a8b25c9def5  SPV_KHR_integer_dot_product.html
975215dc401df18596d2f3913a73966c  SPV_NV_cooperative_matrix2.html
be67e5e98f12dcd5e4f21a7b239a80d6  SPV_NV_tensor_addressing.html
d3c82c8218a840ecc86f2d795f807f67  SPV_VALVE_mixed_float_dot_product.html
971958cf549bec1d5f4c52d687ae8486  VK_EXT_cooperative_matrix_maintenance1_appendix.adoc
6ed110b608061fe54eaa5ce8f0c9e4bb  VK_EXT_cooperative_matrix_maintenance1_proposal.adoc
b94deb3a64b54d6948d2573ae53e3970  VK_EXT_shader_float8_appendix.adoc
5797c98613894cd1fb840962876bd69f  VK_EXT_shader_float8_proposal.adoc
e0b5e19971c3e97d84f84fe3a480af36  VK_KHR_cooperative_matrix_appendix.adoc
e4b0667315403cade55c950dc02df485  VK_KHR_cooperative_matrix_proposal.adoc
0cf2899f2915b2b13dbdacb18d413154  VK_KHR_shader_bfloat16_appendix.adoc
c60dbdcbb414ade16bea46658a4c02ab  VK_KHR_shader_bfloat16_proposal.adoc
f44c4cf00d17a72d3a258e1583d9ee11  VK_KHR_shader_integer_dot_product_appendix.adoc
d5419bfdffd2c6591032bd1170e7d23e  VK_KHR_shader_integer_dot_product_proposal.adoc
c2eca31f6ce01ac2dfbf0717ad417b10  VK_NV_cooperative_matrix2_appendix.adoc
8a0913c8426b177445a01687cf094178  VK_NV_cooperative_matrix2_proposal.adoc
ed16bbfad16815028853c132aec21f1d  VK_VALVE_shader_mixed_float_dot_product_appendix.adoc
```
