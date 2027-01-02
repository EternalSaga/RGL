---
name: kdx-vulkan
description: Vulkan 写法规范——资源生命周期只用 RAII（VmaBuffer / vk::raii::*），裸 Vulkan/VMA C API 只允许在 VmaBuffer.cppm / vam_impl.cpp 两个包装文件；旧式 descriptor pool / descriptor set layout、pipeline、render pass、push constants、vertex input 全部禁用，改走 descriptor heap / shader object / dynamic rendering / mesh shader。触发词：vulkan、Vk、vkCreate、vkDestroy、vkAllocateMemory、vma、VMA、VmaBuffer、VmaImage、descriptor pool、descriptor set、VkDescriptorPool、VkDescriptorSetLayout、render pass、VkRenderPass、pipeline layout、push constants、shader object、descriptor heap、dynamic rendering、mesh shader、ray tracing pipeline、RAII、裸 C API。改渲染资源分配、建 buffer/image、看到旧式 Vulkan 调用时先读本条。
---

# Vulkan 写法规范

## 总原则

资源的创建和释放必须成对、且不能被异常或提前 return 拆开。项目用 RAII 承担这件事：
能 `VmaBuffer` / `VmaImage` / `vk::raii::*` 解决的，不要自己拿裸句柄配 `vkDestroy*`。
`just style-check` 会点名违规位置（非阻断，但 `just checks --strict` 会拿非零码）。

## 1. 资源生命周期：只用 RAII

- 建 buffer / image：用 `import VmaRaii` 的 `VmaAllocatorRAII::createBuffer` /
  `createImage` / `createBufferWithAddress`，拿到 `VmaBuffer` / `VmaImage`（move-only，
  析构时自动 `vmaDestroyBuffer` / `vmaDestroyImage`）。不要自己 `vmaCreateBuffer`
  再找地方 `vmaDestroyBuffer` 配对。
- device / swapchain / shader module / command buffer 等用 `vk::raii::*` 包装
  （`import kdxvk`），让析构负责释放。
- 裸调下面这些函数的位置只允许在 `kdx/gfx/vk/VmaBuffer.cppm` 与 `kdx/vam_impl.cpp`：
  `vkCreateBuffer` / `vkDestroyBuffer` / `vkCreateImage` / `vkDestroyImage` /
  `vkAllocateMemory` / `vkFreeMemory` / `vkMapMemory` / `vkUnmapMemory` /
  `vkBindBufferMemory` / `vkBindImageMemory` / `vmaCreateBuffer` / `vmaDestroyBuffer` /
  `vmaCreateImage` / `vmaDestroyImage` / `vmaCreateAllocator` / `vmaDestroyAllocator`。
  **精确名单与豁免文件以 `tools/checks/config.py` 的 `RAW_VULKAN_RESOURCE_APIS` /
  `VAM_WRAPPER_FILES` 为准**，本条只列代表，不另存副本。
- `kdx/vam_impl.cpp` 是 VMA 单头 C 库的实现单元，只有它和 `VmaBuffer.cppm` 能碰
  `VmaAllocator` 本体；其他文件即使要 VMA 的 usage 宏，也只 `#include <vk_mem_alloc.h>`
  取宏，不调 `vma*` 函数。
- 上面两份文件不是"只有它们允许写对"：如果你要在业务文件里写一个局部 RAII 包装
  （例如析构里调 `vkDestroyBuffer` 的 `ScopeBuffer`），那本来就是正确做法，别为了让检查
  闭嘴而改成手写配对。正确处置是二选一——把包装挪进 `VmaBuffer.cppm`，或者把你的文件
  加进 `config.py` 的 `VAM_WRAPPER_FILES` 并在提交说明里写清它管什么资源、为什么不能
  住进 `VmaBuffer.cppm`。**扩名单是正当操作，不是绕过检查**；规则拦的是绕开 RAII，
  不是在其他文件里做 RAII。
- 存量在 `tools/checks/raw_vulkan_baseline.json` 里按文件记数，只准降不准升。
  清掉一批之后用 `python3 tools/checks/main.py --update-raw-vulkan-baseline` 收账；
  新代码里再出现裸调用会报 `[style-check-ERROR]`。

## 2. 旧式管线对象：一个都别用

`just style-check` 的 `FORBIDDEN_VULKAN_APIS` 会拦下面这些旧形态，现代替代已经铺好：

| 别用 | 改用 |
|---|---|
| `VkDescriptorPool` / `vkCreateDescriptorPool` / `vkAllocateDescriptorSets` / `VkDescriptorSetLayout` / `vkCmdBindDescriptorSets` | `VK_EXT_descriptor_heap` + `VkDescriptorSetAndBindingMappingEXT` |
| `vkCreateGraphicsPipelines` / `vkCreateComputePipelines` / `vkCmdBindPipeline` / `VkPipelineLayout` | `VK_EXT_shader_object` + `vkCmdBindShadersEXT` / `vkCmdPushDataEXT` |
| `VkRenderPass` / `vkCmdBeginRenderPass` / `vkCmdEndRenderPass` | `VK_KHR_dynamic_rendering` |
| `vkCmdPushConstants` | `vkCmdPushDataEXT` |
| `vkCmdBindVertexBuffers*` / `vkCmdBindIndexBuffer*` / `VkVertexInput*` | mesh shader 路线 |

精确名单（含前缀匹配的条目）以 `tools/checks/config.py` 的 `FORBIDDEN_VULKAN_APIS`
为准；规则说明见 `docs/风格检查规则.md`。注意两条例外，别拿它们当口子：

- **RT 管线**没有 shader object 形态，`vkCmdTraceRaysKHR` 必须绑一条
  `VkPipeline` + `VkPipelineLayout`。只有**自己创建 RT 管线**
  （出现 `RayTracingPipelineCreateInfoKHR`）的文件才放行经典描述符 / 管线布局 /
  push constants（`RT_BOUND_TOKENS`）；graphics / compute 管线创建、render pass、
  vertex input 即使在 RT 文件里也照样红。
- Vulkan C++ 头 `vulkan/vulkan.hpp` / `vulkan_raii.hpp` 只允许 `kdx/gfx/vk_api/kdxvk.cppm`
  include，其他文件 `import kdxvk`。C 头 `vulkan.h` 仍可用（宏不随 import 走）。

## 3. 两条相邻纪律（别绕过 RAII 的另一半）

- `malloc` / `free` / 裸 `new` / 裸 `delete` 同样被禁；裸 `new`/`delete` 的唯一合法位置是
  `kdx/gfx/vk/VmaBuffer.cppm` 里 `shared_ptr` 控制块和 deleter（`NEW_DELETE_EXEMPT`）。
- `VmaBuffer` 持有的是**所有权**：成员声明顺序决定析构顺序。AS 句柄和背身 buffer 同处
  一个结构时，先声明 buffer、后声明句柄，析构才会先毁句柄再释放显存——写反编译器不报，
  运行期才表现为偶发黑块或设备丢失。

## 4. 失效与自查

- 新规则失效必须出声：基线读不到、扫描面为空都会打 `[style-check-ERROR]` 并明写
  "本次未执行"；不要把"零警告"读成"没人绕开 RAII"。
- 规则自带合成输入的边界检查（`raw_vulkan_scope_checks`）：非 VAM 文件裸调必须报、
  VAM 文件放行、注释里的 token 不算、旧式 API 不重复报。它红了说明规则本身坏了，
  要先修规则而不是去改业务代码。
- 想确认某条调用到底归哪条规则管：跑 `just style-check`，别靠记忆判断。
