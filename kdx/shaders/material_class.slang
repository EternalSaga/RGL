// material_class.slang —— 材质类别的**类型化语义**（材质类别收敛刀 A）。
//
// 为什么单独成模块：类别的语义（有哪几类、每类怎么判、强制电介质与否）不该散成
// `float materialClass` + `>0.5/<1.5` 开区间魔数散落在 light.frag / transparent.frag / pbr.slang
// ——那是十年前 GLSL 的写法。这里用 Slang 的 enum + 具名谓词把语义钉在一处，所有消费者
// `import material_class;` 后只写 `mc.isVegetation()`，不再有裸数字。
//
// 存储与判断的分工（实测：`refl_probe2.cpp` + slangc 2026.16）：
//   · enum 在 C API 反射里 getKind()==SLANG_TYPE_KIND_ENUM、getName()=="MaterialClass"，
//     tag 默认 int（4B）⟹ ObjectDraw 的字段直接用本类型（C++ 生成物 = enum class，两侧类型安全）；
//   · SPIR-V 侧 enum 降级成整数 ⟹ 运行时零开销，谓词调用编译成整数比较。
//
// case 值用 `static const uint` 锚点：借 schema constants + 反射面 3 与 shader 字面量对账，
// 不在 enum 体里裸写魔数（enum 初始化器吃 link-time const，实测 slangc 2026.16 可编）。

// ── case 值锚点（schema constants 对账的目标，见 scene_forward_schema.lua）──
static const uint kMaterialClassPbr = 0u;
static const uint kMaterialClassVegetation = 1u;
static const uint kMaterialClassLight = 2u;
static const uint kMaterialClassUnlit = 3u;

/** 材质类别。与旧 MATERIAL_CLASS 宏逐值同（Pbr=0 / Vegetation=1 / Light=2 / Unlit=3），
 *  但每处判断用具名谓词，不再有开区间魔数。 */
enum MaterialClass
{
    Pbr = kMaterialClassPbr,
    Vegetation = kMaterialClassVegetation,
    Light = kMaterialClassLight,
    Unlit = kMaterialClassUnlit,
}

/** 类别谓词。extension on enum 的 `this` = 枚举值（types-extension.md + conformance 测试）；
 *  每个判断有名字，语义与 light.frag / transparent.frag 的旧分支逐条对齐。 */
extension MaterialClass
{
    bool isVegetation() { return this == MaterialClass.Vegetation; }
    bool isLight()      { return this == MaterialClass.Light; }
    bool isUnlit()      { return this == MaterialClass.Unlit; }
    /// 植被与光源两类在着色核里强制电介质（metal=0）——旧式 `isVeg || isLamp`。
    bool forcesDielectric() { return this.isVegetation() || this.isLight(); }
    /// 光源类自发光 ×1/4（2026-10-18 观感裁决净电平；旧式 `isLamp ? 0.25 : 1.0`）。
    float emissiveScale() { return this.isLight() ? 0.25 : 1.0; }
    /// 反射输入：从 ObjectDraw 里的 enum-typed 字段读出的值即是本类型（无需 fromTag 转换）。
    static MaterialClass fromDraw(MaterialClass mc) { return mc; }
}
