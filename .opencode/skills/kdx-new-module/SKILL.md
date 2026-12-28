---
name: kdx-new-module
description: 新建或拆分 C++20 模块 (.cppm)——kdxstd/GMF include 细则与完整可用面、partition implementation unit 接口瘦身的分层原则。触发词：新建模块、新 cppm、拆 impl、接口瘦身、GMF、kdxstd、加 include。
---

# 新建 / 拆分 .cppm

机器会点名的此处不写（`source_checks` 点名到文件:行）：扩展名、Doxygen、>100 行拆 impl、
分层 import 方向；FILE_SET 漏登记由 configure 期闸门 `FATAL_ERROR`。规则唯一真相源 =
`tools/checks/config.py`。

## 文件放哪

`kdx/{base,gfx,scene,frame,app}/<模块>.cppm`；`kdx/` 根下不放 `.cppm`（`generated/` 例外）。
目录与五份清单是两份独立事实，configure 期逐条对账并点名「应住哪个目录」。判据只有一条：
**这段逻辑需不需要一个 VkDevice 才能跑**。

## 机器不知道的两条

1. **入口 = `main.cppm` + `main_impl` / `main_scene` 分区**；FILE_SET 不收无 module 声明的裸
   实现文件，入口不能留裸 `.cpp`。
2. **新用 `vk::` 名报 not visible → 去 `kdxvk.cppm` 补 `export using`**（保持字典序），不要
   `#include` Vulkan C++ 头。只用 `VK_*` 宏 / C 函数的文件可额外 include `<vulkan/vulkan.h>`。

## kdxstd / GMF

- **kdxstd 必须导出完整可用面**：类型 + 自由运算符/函数（`operator==`、`begin/end/swap`、
  `__gnu_cxx` 的迭代器比较）。BMI 不序列化自由运算符 ⟹ 缺名症状是
  `invalid operands to binary expression`，不是「找不到符号」。
- GMF 只留第三方头 + `<ranges>`/`<filesystem>`/`<chrono>`；未用的第三方 include 删掉
  （GMF 解析 + BMI 序列化是编译耗时大头）。

## 接口瘦身

函数体 >100 行拆 `xxx_impl.cppm`（`module xxx:impl;`，与接口同登记 FILE_SET）：接口 = 声明 +
轻量类型 + 文档注释，实现 = 叶子单元（importer 不再付函数体 BMI）。小函数/模板/constexpr 留接口
内联无妨。

两条坑（实现单元漏 `import 主接口`、定义上带 `export`）由 `source_checks` §1.1 / §1.2 点名；
**clang 自己都不拦**（后者实测 rc=0 静默通过），兜底的是项目护栏。