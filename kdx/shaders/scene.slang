// 场景级 bindless 数据契约（Phase 5 批次 2/3：光照 + 对象矩阵表）
// 材质类别收敛刀 A：import material_class 取具名 enum（ObjectDraw.materialClass 字段类型）。
import material_class;
//
// 物理载体 = 单一 storage buffer（Resources::ensureSceneData 创建，每帧 staging →
// vkCmdCopyBuffer 更新，见 vkrenderer.cppm）。🔴 批 N+1 起它**没有全区 binding 号了**：
// shader 侧一律经**子范围描述符**按类型化载体访问（逐行 = SceneDataService::writeRegionDescriptors；
// binding 表不在此抄，抄一次漂一次）。
// 🔴 类型化迁移（git:docs/archive/constantbuffer_迁移计划.md §9）：各区逐批从「binding 3 + 手写字节
// 偏移」迁到**类型化载体**（本文件零字节数）；已迁区 = 湿面（binding 32，批 1）、
// 辐照度（binding 27，批 2）、灯数组（binding 24，批 3，消费端在 lights.slang）、
// 阴影光空间 VP（binding 28，批 S-1）、阴影采样参数（binding 29，批 S-2，含 IZB/PCSS/EVSSM）、
// SSR（binding 31，批 S-3）、TAA（binding 30，批 S-4）、**头区**（binding 22，批 S-5）
// —— 批 N+1 起 binding 3 与 `sceneData` 声明**已删除**，本文件零字节数、零 ByteAddressBuffer。
// 字节布局真相源分两段（2026-09-15 勘误：旧注释称真相源 = vkresources.cppm 的
// LightDataGpu——该类型已删）：
//   · SceneLight（头区 @0）真相源 = **本文件**——scene_forward 反射管线从本文件
//     生成 scene_forward_types_generated.cppm（逐字段 offsetof static_assert 钉死），
//     scene_data.cppm 的 kSceneDataEnvOffset 等派生自 sizeof(SceneLight) 并 static_assert
//     钉死各区偏移，shader 结构漂移 = C++ 编译失败；
//   · 其余表区（@256 矩阵表 / @263424 MVP 表 / @525824 draw 表 / @740608 簇区间表）
//     **批 T1 起已类型化迁出本文件** → `scene_tables.slang` 的四个 `StructuredBuffer`
//     （binding 23 / 26 / 25 / 33），本文件只留结构体声明（= 反射契约 + 布局唯一真相源），
//     不再有任何字节字面量。C++ 侧基址/stride 仍由 scene_data.cppm 容量常量推导 +
//     static_assert 钉死。
//   头区 SceneHeaderBlock（批 S-5，binding 22）：
//     @0   direction vec3 | @12 eyePos vec3 | @24 color vec3（CPU 预乘 intensity）| @36 ambient vec3
//          （两个 intensity 语义：光色在此 CPU 预乘成最终值；env intensity 是 @48 的裸标量、
//            GPU 端乘——env 颜色在 GPU 侧无法预乘，调光两条路线各改各 config 的一个 intensity）
//     @48  env 参数（Phase 5.5，pbr.slang readEnvParams 消费；原在 env.slang，刀0 移入着色核）| @64 skyboxInvViewProj
//          mat4 列主序（Phase 5.5 批次 4，sky.slang skyClipToWorld 消费）
//   @256 对象矩阵表（批 L 起 256B 对齐，头 128B 后为对齐间隙）：mat4 列主序 ×
//        kSceneMatrixCapacity(4096)，[objectIndex] = spin·world
//        （DrawArgs.objectIndex = MeshRef.objectSlot，实例级槽，Phase 6 instancing）
//        消费端 = scene_tables.slang binding 23
//   @262656 灯数组（lights.slang 经 binding 24 类型化消费，本文件无字节读）
//   @263424 per-object MVP 表：mat4 列主序 × 4096，[objectIndex] = proj·view·world
//        （Phase 7b+ NV DGC 规避：DrawArgs 去 mvp（当时 push 36B，后 bindless 化终态 4B）
//          < NV 驱动 84B 挂死阈值；
//          CPU 每帧写，值 = 原 DrawArgs.mvp 位级一致；基址 = alignUp(256+4097×64+528,256)，
//          vkresources kSceneDataMvpTableOffset 同值——字面量同步，无反射端）
//   @525824 per-object 材质/几何表：stride 52 × 4096，[objectIndex]（Phase 7b+ 续：
//        DrawArgs 最终只留 objectIndex 4B push，其余全进此表；readObjectDraw 消费。
//        材质类别收敛刀 A 尾追加 materialClass 后 48→52，既有字段偏移 0/4/8/16/32 不动）
//
// 世界空间光照：本文件负责 object→world 变换（位置/法线各一次矩阵读，仅光照风格消费；
// unlit 风格不 import 本文件）。法线变换取 mat3 直接乘（假定均匀缩放——glTF 节点
// 基本满足；非均匀缩放失真为本期已知近似，Phase 7 真实 normalMatrix 再议）。

// 🔴 批 N+1：本文件**不再有** `ByteAddressBuffer sceneData`（binding 3）。迁移期它是
// 「binding 3 + 手写字节偏移」那条旧路的载体，S-5 迁完头区后读取面归零 ⟹ Slang 把它
// DCE 掉、不进任何 SPV。永久护栏 = tools/check_shader_deps.py 的 R6（任何 .slang 再出现
// `ByteAddressBuffer sceneData` 或 `sceneData.Load` = ERROR），判据见 docs/风格检查规则.md。
// scene data **物理 buffer 仍在**（Resources/SceneDataService 持有），只是全部经 12 条
// 子范围描述符按类型化载体访问。
struct SceneLight
{
    float3 direction;  // 照射方向（世界空间，归一化）
    float3 eyePos;     // 相机世界位置
    float3 color;      // 光色 × intensity
    float3 ambient;
};

// 对象世界矩阵（列主序 4 列显式读，列组合变换——无行/列主序约定歧义）
struct ObjectMatrix
{
    float4 c0, c1, c2, c3;
};

// 场景头区（scene data @0，144B）的**类型化载体**（批 S-5，git:docs/archive/constantbuffer_迁移计划.md
// §9.2 / §9.4）。与 C++ 写入侧 vkrenderer_impl.cppm writeSceneStaging 的头区三段 memcpy
// **逐字段对账**（SceneLight / envParams / skyInvVP 各一段，偏移由 scene_data.cppm 的
// kSceneDataEnvOffset / kSceneDataSkyOffset 派生并 static_assert 钉死）：
//   · light @0        —— 主光（各 pass 的 eyePos 同源；count=0 时 light.frag 回落本单灯；
//     当年 forward 直接光亦吃它，已随刀②.2 删除）
//   · envParams @48   —— x=envIntensity y=envMipRange z=exposure w=aoStrength
//   · skyInvVP @64    —— inverse(proj·view) 列主序 4 列（天穹反投影 / SSR 反投影 /
//                        shadow 级联选级取 camRight·camUp 三处同源；字段名 skybox 的来历
//                        = 已删的 forward skybox pass，契约字段名不动）
// 头区总 144B（= kSceneDataHeaderBytes）：前三字段 128B 逐字节不变，P2-I I1 在尾追加运行期灯元数据。
//   · lightCount       @128 —— 本帧前向灯数组有效数量（= scene data 灯存储 buffer count，动态）
//   · pointShadowWords @132 —— 点光可见度 buffer 的每像素 uint 数（0 = 点光阴影关/旁路）
//   · renderWidth      @136 —— 渲染网格宽（像素索引 / 点光可见度寻址）
//   · renderHeight     @140 —— 渲染网格高
struct SceneHeaderBlock
{
    SceneLight light;       // @0
    float4 envParams;       // @48
    ObjectMatrix skyInvVP;  // @64
    uint lightCount;        // @128
    uint pointShadowWords;  // @132
    uint renderWidth;       // @136
    uint renderHeight;      // @140
};

[[vk::binding(22, 0)]]
ConstantBuffer<SceneHeaderBlock> sceneHeader;

// 头区运行期灯元数据读取面（P2-I I1：lights.slang / pbr / point_shadow 共用这一份）。
uint readSceneLightCount()
{
    return sceneHeader.lightCount;
}

uint readScenePointShadowWords()
{
    return sceneHeader.pointShadowWords;
}

uint2 readSceneRenderSize()
{
    return uint2(sceneHeader.renderWidth, sceneHeader.renderHeight);
}

SceneLight readSceneLight()
{
    return sceneHeader.light;
}

// 头区 env 参数读取面（契约字段 SceneHeaderBlock::envParams：x=envIntensity
// y=envMipRange z=exposure w=aoStrength）。
//   · readEnvIntensity() / readEnvMipRange()：mip 选择与环境项的**共用字节读取面**（批 S-5 起
//     删掉各文件本地副本，原形 = `asfloat(envData.Load(48))` / `asfloat(envData.Load(52))`）。
//     ⚠ 本文件**不**提供 `readEnvParams()`——那个名字是 pbr.slang 返回 `EnvParams` 结构体的
//     同名函数（无参重载撞不上，但同名不同返回类型 = 直接编译错误），别再新增。
//     ⚠ 已知遗留副本：ssr_trace.frag 的 `EnvParamsS` / `readEnvParamsS()`（改名避撞）——
//     合并它要重跑 ssr 档逐位探针，账挂 git:docs/透明混合管线_plan.md §4。
//   · readExposure()：tonemap.frag.slang 唯一消费者（原形 = `envData.Load(56)`）。
//   · readSceneEyePos()：全屏 pass 取主光 eyePos 用（原形 =
//     `asfloat(sceneData.Load3(12))` = 主光 eyePos，装配层每帧写）。
//   · readSkyInvViewProj()：sky.slang 反投影与 shadow.slang 级联选级**两处共用**
//     （列主序 4 列；消费方按列取，勿 float4x4(c0,c1,c2,c3)——见 clipToWorld）。
float readEnvIntensity()
{
    return sceneHeader.envParams.x;
}

float readEnvMipRange()
{
    return sceneHeader.envParams.y;
}

float readExposure()
{
    return sceneHeader.envParams.z;
}

float3 readSceneEyePos()
{
    return sceneHeader.light.eyePos;
}

ObjectMatrix readSkyInvViewProj()
{
    return sceneHeader.skyInvVP;
}

// 表读取函数 readObjectMatrix / readObjectMvp 已迁 **scene_tables.slang**（批 T1，
// StructuredBuffer<ObjectMatrix> @binding 23 / 26）——本文件零字节数，消费端 import 它。

// per-object MVP（列主序 4 列显式读，返回 ObjectMatrix 结构，消费方用 clipPos 列组合——
// 不用 float4x4(c0,c1,c2,c3)：Slang/HLSL 该构造把入参当【行】，会把列主序内存读成转置，
// 非对称变换（带旋转的建筑）直接炸形，地面近似对称侥幸正常。clipPos 与 mul(原push mvp) 位级一致）
float4 clipPos(ObjectMatrix m, float3 p)
{
    return m.c0 * p.x + m.c1 * p.y + m.c2 * p.z + m.c3;
}


// Phase 7b+（NV DGC 规避）：per-object 材质/几何表（DrawArgs 去 mvp 后剩余字段也进 heap，
// push 仅留 objectIndex）。基址 @525824 = alignUp(263424+4097×64, 256)，stride 52。
// **Phase 10 批 10.2a 单源化**：本 struct 声明 = 表布局唯一真相源——字段声明序按
// 内存序排（scalar layout 下 0/4/8/16/32/48 无 padding），消费端 readObjectDraw 整读
// （编译器管偏移，无手写 Load4 链）；C API 反射（scene_forward_schema
// 登记）生成 C++ 同名 struct + 逐字段 offsetof static_assert（generated/
// scene_forward_types_generated.cppm），手写 ObjectDrawGpu 已删。
// 基址/stride 的 C++ 侧 = scene_data.cppm 由容量常量推导（static_assert 钉 525824）；
// 批 T1 起读取面在 scene_tables.slang（StructuredBuffer<ObjectDraw> @binding 25），
// 本文件不再出现该基址的字面量。
//   @0  uint totalTriangles | uint vertexOffset | float roughness | float metallic
//   @16 float4 baseColor
//   @32 float4 emissive（Phase 8 ③：xyz=emissiveFactor；Phase 8 C1：w=MASK alphaCutoff，0 = 不测）
//   @48 MaterialClass materialClass（材质类别收敛刀 A 尾追加；本刀**零消费者**，见下字段注释）
struct ObjectDraw
{
    uint totalTriangles;
    uint vertexOffset;
    float2 roughnessMetallic;  // x=roughness y=metallic（@8，声明序 = 内存序，勿与 baseColor 对调）
    float4 baseColor;
    float4 emissive;  // Phase 8 ③：xyz=emissiveFactor（deferred 侧由 light.frag 叠加自发光）
    // 材质类别（**刀 A 只给容量 + CPU 写端，本刀零消费者**）：具名 enum 见 material_class.slang，
    // case 值 Pbr/Vegetation/Light/Unlit 与现在烘进 SPV 的 MATERIAL_CLASS 宏逐值同。
    // 写端 = 装配层按数值 RenderMode 派生（kdx/base/config/render_mode.cppm::materialClassOf；
    // 显式数值 render_mode 覆盖 + unlit/transmission 事实回落；不按 style/材质名串猜），
    // 经 MaterialAsset 落本表。
    // 消费端 = 刀 A′/B/C（把着色核里的编译期宏换成逐物体运行时读 + 具名谓词），刀 D 换路由。
    // 🔴 追加在**末尾**：scalar layout 下 enum tag = int = 4B，故 48→52 只长尾、既有字段偏移
    //    0/4/8/16/32 逐位不动 ⟹ 本刀「逐位不变」是构造性的，不是靠"没人读新字段"。
    MaterialClass materialClass;

    // Phase 8 C1：alpha-test cutout（MASK 材质 w=alphaCutoff>0；其余材质 w=0 = 恒不 discard，
    // 非 MASK 路径逐位不变）。采样后、着色前调用（discard 后 derivatives 仅余存活 lane）。
    bool alphaDiscard(float alpha)
    {
        return emissive.w > 0.0 && alpha < emissive.w;
    }
};

// readObjectDraw 已迁 **scene_tables.slang**（批 T1，StructuredBuffer<ObjectDraw> @binding 25）。

// 室内场景 P2a：per-object **材质扩展表**条目（scene data 尾区 @kSceneDataObjectMaterialExtOffset，
// stride 96，容量 4096 + 1 毒化哨兵，按 objectIndex 索引；读取面 = scene_tables.slang binding 54）。
// 布局唯一真相源 = 本声明（scene_forward_schema 登记 → C API 反射生成同名 C++ struct +
// 逐字段 offsetof static_assert）。字段按使用方分组（transmission/ior/volume、clearcoat、sheen、
// 法线约定、W-A3a 光瓣数据），**零/中性值 = 无扩展 = 老场景路径**：
//   · transmission / ior / thickness / attenuationDistance / attenuationColor —— 透射+体积
//     （KHR_materials_transmission / ior / volume；消费者归 P2b 的透射特性，本批只落表）；
//   · clearcoat / clearcoatRoughness —— KHR_materials_clearcoat；
//   · sheenColor / sheenRoughness        —— KHR_materials_sheen；
//   · normalYSign —— 法线贴图 Y 约定（+1 = 标准 glTF/OpenGL +Y，缺省；−1 = 旧 DirectX 兼容，
//     sidecar `asset.normal_convention = "dx"` 显式登记）。CPU 对所有对象都填 ±1；表项全零
//     （空表 / 越界邻区）时读 0，`tangentNormalYSign()` 把 0 归为标准 +1。
//   · surfaceModel / wetAmount / wetThickness / wetAbsorption / wetIor / wetRoughness ——
//     W-A3a 的 MaterialLobes GPU 数据面（尾追加 32B，旧 10 字段与偏移 0..63 逐位不动）。
struct ObjectMaterialExt
{
    float transmission;         // @0
    float ior;                  // @4
    float thickness;            // @8
    float attenuationDistance;  // @12
    float4 attenuationColor;    // @16
    float clearcoat;            // @32
    float clearcoatRoughness;   // @36
    float sheenRoughness;       // @40
    float normalYSign;          // @44
    float4 sheenColor;          // @48
    // ── W-A3a：MaterialLobes 数据面（尾追加）──
    // CPU 已解析好的 SurfaceModel 数值 tag（锚点 = material_lobes.slang 的 kSurfaceModel*，0..4），
    // 由 resolveSurfaceModel 唯一解析：显式声明 > unlit > transmission>0 > vegetation > opaque；
    // water_body 只能显式声明，Light 类别落 opaque。CPU 恒填 0..4，shader 只读 tag、不再判来源。
    // 🔴 用 uint 而不是 enum：本 struct 经 scene_forward 反射生成 C++ 同名类型，enum 字段会与
    // MaterialClass 的 enum 生成路径撞（同一契约里两种 enum 语义），而这里要的只是数值。
    uint surfaceModel;          // @64
    // 可选水膜 overlay 的原始参数（WetFilmParams 逐字段展开；无 wet_film = 全零）。
    // 🔴 零值是中性：wetAmount = 0 ⟹ applyWetFilmToCanonical 在任何算术之前早退（零位恒等），
    // 所以 wetIor / wetRoughness = 0 虽不在各自值域内也无害；消费者必须先看 wetAmount。
    float wetAmount;            // @68
    float wetThickness;         // @72
    float3 wetAbsorption;       // @76
    float wetIor;               // @88
    float wetRoughness;         // @92
};

/** 材质扩展条目的具名谓词（语义只拼写一次；open interval 魔数不进消费者）。 */
extension ObjectMaterialExt
{
    /// 法线贴图的 Y 符号：+1 = 标准 glTF/OpenGL +Y，−1 = DirectX 兼容。
    /// 🔴 0（空表 / 未写）按 **+1 标准约定**处理——若把 0 当 −1 或直接乘 0，法线 y 会变成 0
    /// （几何法线退化），无扩展的老场景会静默变色。
    float tangentNormalYSign() { return normalYSign < 0.0 ? -1.0 : 1.0; }
    /// 着色扩展层是否有活（clearcoat 或 sheen 非零）。**零扩展 = 精确旁路**的唯一判据
    /// （pbr.slang 的所有新增数学都住在本谓词为真的分支里）。transmission 归 P2b 透射特性，不在此。
    bool hasShadingExt()
    {
        return clearcoat > 0.0 || dot(sheenColor.rgb, sheenColor.rgb) > 0.0;
    }
}

// 骨骼动画 B1a：per-object **蒙皮表**条目（scene_forward_schema 登记 → C API 反射生成
// 同名 C++ struct + 逐字段 offsetof static_assert）。stride 16，按 objectSlot 索引，
// 与 ObjectDraw / ObjectMatrix 等 per-object 表同源；容量 = 4096 + 1 毒化哨兵，
// 基址 = scene_data.cppm kSceneDataObjectSkinOffset。
// 🔴 **本批零消费者**：ObjectSkin 只被 CPU 写端填满（jointCount 恒 0），五条 mesh shader
// 一行不动；B1b 才接读取面（BDA 读 skinVertexAddress + 调色板）。布局先落盘是为了
// 让 B1b 只动 shader 读路，不必再改 scene data 布局。
//   @0  uint skinVertexAddressLo  —— BDA 低 32 位
//   @4  uint skinVertexAddressHi  —— BDA 高 32 位
//   @8  uint paletteOffset        —— 关节调色板区内起始下标（B1b 写；本批 0）
//   @12 uint jointCount           —— 0 = 无蒙皮（本批恒 0，零消费者）
struct ObjectSkin
{
    uint skinVertexAddressLo;
    uint skinVertexAddressHi;
    uint paletteOffset;
    uint jointCount;
};

// 簇化轴 ★1-a1i：per-object 的**簇区间表**条目（scene data 尾区 @740608，stride 16，
// 容量 = kSceneMatrixCapacity，按 objectIndex 索引；基址/容量 = scene_data.cppm
// kSceneDataClusterRange* 推导 + static_assert 钉死；批 T1 起读取面在 scene_tables.slang
// 的 StructuredBuffer<ObjectClusterRange> @binding 33，本文件无字节字面量）。
// 布局走与 ObjectDraw 同一条反射路（scene_forward_schema 登记 → C API 反射生成 C++
// 同名 struct + 逐字段 offsetof static_assert），故本声明是布局唯一真相源。
// 消费者 = ★1-a1ii-α 的 meshlet.mesh.slang（`base + (groupID.x >> 1)` = 全局簇下标（★1-a1ii-α″ 去索引发射后每簇固定 2 槽：
// 半区号 = `groupID.x & 1`，每槽 ≤ 85 三角，3×85 = 255 ≤ maxMeshOutputVertices）；
// 恒 L0 档用 `l0Count`，`count` 留给 ★1-a2 全级档，见 docs/mdi_plan.md §10.1）。
// 表内容由装配层写入（门关 = 全 0），门关本区全 0 ⟹ 读取点天然零 group。
struct ObjectClusterRange
{
    uint base;      // 该 primitive 的簇区间起点（全局簇下标）
    uint count;     // 区间长度（全部 DAG 级；恒 L0 档只用前 l0Count 条）
    uint l0Count;   // 区间**前缀**里的 L0 簇条数（产物不变量：L0 恒为前缀）
    // ★1-a2-i 逐簇剔除项表的**本 object 首项下标**（= l0Count 按 objectSlot 升序的前缀和）。
    // 🔴 为什么不能拿 `base + 簇内序` 当剔除标志数组的下标：`base` 是**全局簇下标**，同资产被
    // 两个 object 复用时两者 `base` 相同 ⟹ 撞同一标志槽 = 一个对象的可见性替另一个决定
    // = **几何凭空消失**（误剔没有任何错误信号）。cullBase 按 objectSlot 前缀和 ⟹ 逐 object 唯一。
    // 本字段原为 `reserved` 补齐位（★2 选级预算）——★2 若要选级请另开字段/另表，勿与此争用。
    uint cullBase;
};

// readObjectClusterRange 已迁 **scene_tables.slang**（批 T1，StructuredBuffer<ObjectClusterRange>
// @binding 33）。原纪律（Load<T> 整读 = 反射真值 = 生成的 C++ 布局）不变，只是基址改由 binding
// 承载、步长由元素类型承载，本文件不再出现 740608 / 16 的字节字面量。

float3 worldPos(ObjectMatrix m, float3 p)
{
    return (m.c0 * p.x + m.c1 * p.y + m.c2 * p.z + m.c3).xyz;
}

float3 worldNormal(ObjectMatrix m, float3 n)
{
    return normalize(m.c0.xyz * n.x + m.c1.xyz * n.y + m.c2.xyz * n.z);
}

// Phase 8 方案 A：object-space 切线 → 世界（与 worldNormal 同款 mat3 直乘约定——
// 均匀缩放假设一致，见 AGENTS.md Phase 5 已知项；手性 w 原样透传）
float4 worldTangent(ObjectMatrix m, float4 t)
{
    return float4(normalize(m.c0.xyz * t.x + m.c1.xyz * t.y + m.c2.xyz * t.z), t.w);
}

// ── Phase 8 批次 ④a：完整版 IBL 辅助（当年 forward model_pbr_ibl 与 deferred light.frag
//    共用；forward 已随刀②.2 删除，现消费者 = light.frag）──
//
// 漫反射辐照度 = CPU 投影的 radiance SH9（scene data 尾区辐照度区）做辐照度余弦卷积。
// 卷积常数（Karis/Green 辐照度 A 因子：π·l0 + 2π/3·l1 + π/4·l2）在求值里施加，CPU 侧只投影
// radiance（texture_pool::projectRadianceSH9，基函数与本处逐式一致，两端必须同步）。
// 基函数与 CPU shBasis 严格相同（real SH，归一化常数烘焙）。
//
// 迁移批 2（§9.5 binding 27，先例 = 批 1 湿面）：载体 = `ConstantBuffer<IrradianceBlock>`
// 经 scene data 辐照度区**子范围 UBO 描述符**（C++ 侧 kSceneDataIrradianceOffset，
// SceneDataService::ensure 写一次）。本文件零字节字面量——9 条手写 Load4 清零，
// 字段偏移由 scalar layout + 反射契约（scene_forward_schema 登记 → 生成物
// IrradianceBlock，offsetof/sizeof assert 自带）两侧同源。
struct IrradianceBlock
{
    // 9 × vec4 排布（.xyz=系数，.w 留白；stride 16 与原 ByteAddressBuffer.Load4 的
    // 16B 对齐前提同源，布局真相源 = 本声明经反射）
    float4 sh[9];
};

[[vk::binding(27, 0)]]
ConstantBuffer<IrradianceBlock> sceneIrradiance;

// ── Phase 11 批 11.2：级联阴影（光空间 VP + 采样参数）──
//
// 迁移批 S-1（§9.5 binding 28，先例 = 批 2 辐照度）：4 槽光空间 VP 从「@722944 +
// cascade*64 手写四条 Load4」迁到 `ConstantBuffer<ShadowViewProjBlock>` 的**类型化数组**
// （载体 = scene data 阴影 VP 区子范围 UBO 描述符，C++ 侧 kSceneDataShadowMatrixOffset，
// SceneDataService::ensure 写一次）。字段偏移/总尺寸由 scalar layout + 反射契约
// （scene_forward_schema 登记 → 生成物 ShadowViewProjBlock，sizeof/offsetof assert 自带）
// 两侧同源，本函数零字节数。
//
// 元素类型 = 本文件的 `ObjectMatrix`（列主序 4 列）——与原手写读**逐字节同构**：
// 原来 Load4(base)/+16/+32/+48 依次填 c0..c3，现在数组元素就是同一个 ObjectMatrix，
// 元素步长 64 = 4×vec4（scalar layout 下无 padding），故 cascade 索引即原 cascade*64。
struct ShadowViewProjBlock
{
    ObjectMatrix viewProj[4];  // kSceneShadowCascadeCount = 4 槽，索引 = 级联号
};

[[vk::binding(28, 0)]]
ConstantBuffer<ShadowViewProjBlock> sceneShadowViewProj;

ObjectMatrix readShadowViewProj(uint cascadeIndex)
{
    return sceneShadowViewProj.viewProj[cascadeIndex];
}

// ── 阴影采样小参数（迁移批 S-2，§9.5 binding 29；债-157 起逐级偏置）──
//
// 原形态 = 7 个各 16B 的独立小区（splits/texel/params/atlas 连排 + IZB/PCSS/EVSSM/EVSSM
// 常量各占一个 256 台阶，共吃 1024B）。类型化后合并成**一个** `ShadowParamsBlock`
// （144B = 9×vec4，字段序 = 原物理序 + 债-157 的 depthBias 尾追加），载体 = scene data
// 阴影参数区子范围 UBO 描述符（C++ 侧 kSceneDataShadowParamsOffset）。字段偏移由反射契约
// 钉死（scene_forward_schema 登记 → 生成物 ShadowParamsBlock，sizeof/offsetof assert），
// 本文件零字节数；写端（writeSceneStaging）按同一个生成 struct 整块 memcpy
// ⟹ 两侧不可能各写一份偏移。
//
// 合并顺带把其后各区往下搬 768B（3 个 256 台阶的对齐间隙），搬家口径见 §9.7。
// 债-157 的尾追加 16B 不搬任何区：参数区基址 256 对齐，128B 与 144B 取整到同一台阶
// （其后 TAA 区基址 739072 不变，见 scene_data.cppm 的区注释）。
struct ShadowParamsBlock
{
    float4 splits;      // 级联分界远距（对 eyePos 的线性视深，选级用）
    float4 texelSizes;  // 各级阴影图 texel 世界尺寸（2·r/mapSize，normal offset 用）
    float4 params;      // (normalOffsetScale, enabled, shadowFar, 保留)
    float4 atlas;       // (图集边长, 单块边长, 分块列数, 保留)
    float4 izb;         // IZB 消费区 (开关 1/0, 像素 W, 像素 H, 保留)——light.frag 消费
    float4 pcss;        // PCSS (半影全宽系数 2·tan(θ/2), blocker 搜索半径, 半影半径上限, 保留)
    float4 evssm;       // EVSSM (半坡 tan(θ/2), 搜索半径, 半影上限, 矩链最大 mip)
    float4 evssmConst;  // (x = EVSM 指数 c, y 留白, z = 核宽下限[图集纹素], w 留白)
    float4 depthBias;   // 🔴 逐级 NDC 深度偏置，索引 = cascade（债-157；= 世界常数 / 该级跨度）
};

[[vk::binding(29, 0)]]
ConstantBuffer<ShadowParamsBlock> sceneShadowParams;

float4 readCascadeSplits()
{
    return sceneShadowParams.splits;
}

float4 readCascadeTexelSizes()
{
    return sceneShadowParams.texelSizes;
}

// (x = normal offset 系数（以 texel 为单位）、y = 总开关、z = shadowFar（世界单位，末级淡出）、
//  w 保留。关闭时仍读一下（uniform 读代价极低）但不取抽样 —— 图仍在图里、布局链完整
// （否则会报"采样未转换布局的图"）。
float4 readShadowParams()
{
    return sceneShadowParams.params;
}

// 逐级 NDC 深度偏置（索引 = cascade）。CPU 侧对每一级用**该级自己的光深跨度**把世界常数
// kShadowDepthBiasWorld 换算成 NDC（render_list.cppm::shadowDepthBiasNdc）⟹ 每级的
// 「NDC bias × 该级跨度」都等于同一个世界常数，级联距离与 shadowFar 不再改偏置的物理当量。
float4 readShadowDepthBias()
{
    return sceneShadowParams.depthBias;
}

// (图集边长, 单块边长, 分块列数, 保留)——采样端把级联块的光空间 uv 叠到图集上
// 用。两个长度都从 C++ 传下来（不在本文件写死）——改图集尺寸时只要改 C++ 一处。
float4 readShadowAtlas()
{
    return sceneShadowParams.atlas;
}

// IZB 消费区（批 11.3-1e；light.frag 的 -DIZB_CONSUME 变体消费，原版 SPV 不读）。
// 迁移批 S-2 起本函数取代 light.frag 里手抄的 `sceneData.Load4(723456u)`——字面量只此一处。
float4 readShadowIzb()
{
    return sceneShadowParams.izb;
}

// 批 11.5 PCSS 参数（字段语义见上面 struct）：
// 只有 -DPCSS_SOFT 变体引用（shadow.slang），原版 SPV 不读本块。
float4 readShadowPcss()
{
    return sceneShadowParams.pcss;
}

// 批 11.6 EVSSM 参数（字段语义见上面 struct）：
// 只有 -DEVSSM_SOFT 变体引用（shadow.slang），原版 SPV 不读本块（门关红线构造性保证）。
float4 readShadowEvssm()
{
    return sceneShadowParams.evssm;
}

// 批 11.6 EVSSM 常量 vec4（x = EVSM 指数 c，yzw 留白）。
// c 由 host kEvssmExponent 下发——生产/消费/fallback 三方同源，此处禁写字面量。
float readShadowEvssmExponent()
{
    return sceneShadowParams.evssmConst.x;
}

// 滤波核宽下限（批 N6d，evssmConst.z；单位 = 图集纹素，0 = 不设下限）。
// ⚠ evssmConst.y 曾为「一致性闸门容差」，实测净负作用（foot=32 时覆盖率比 0.845→0.526）已删，
//   槽位保留为 0 不动布局 —— 理由与核宽权衡表见 shadow.slang STEP 2.5 注释。
// 出厂 0.53° 下半影 < 1 纹素 ⟹ 抽点半径 0.5 纹素 ⟹ 5 抽点全落同一双线性邻域（实测单抽头
// 变异与基线逐位相同）⟹ 核没张开、软度无从谈起。归因 → docs/shadow_routes_plan.md §4.2。
float readShadowEvssmFootprint()
{
    return sceneShadowParams.evssmConst.z;
}

/**
 * 9 个 SH9 radiance 系数 + 法向 → 出射漫反射辐照度（余弦卷积）。
 * 🔴 **唯一求值式**：`irradianceSH`（全局天空 IBL）与 RTGI 网格缓存（逐探针系数）都走
 * 本函数——两份表达式各写一遍的话，改卷积因子时必然只改到一半，而"两边都算完了、数字
 * 不一样"没有任何错误信号（AGENTS 哲学第 1 条的形态）。
 * 门红线：`irradianceSH` 的调用点只是转发，内联后算术序与抽出前逐位同。
 */
float3 sh9Irradiance(float3 sh0, float3 sh1, float3 sh2, float3 sh3, float3 sh4,
                     float3 sh5, float3 sh6, float3 sh7, float3 sh8, float3 n)
{
    float3 r = 3.14159265 * sh0 * 0.282095;
    r += 2.09439510 * sh1 * (0.48860251 * n.y);
    r += 2.09439510 * sh2 * (0.48860251 * n.z);
    r += 2.09439510 * sh3 * (0.48860251 * n.x);
    r += 0.78539816 * sh4 * (1.09254843 * n.x * n.y);
    r += 0.78539816 * sh5 * (1.09254843 * n.y * n.z);
    r += 0.78539816 * sh6 * (0.31539157 * (3.0 * n.z * n.z - 1.0));
    r += 0.78539816 * sh7 * (1.09254843 * n.x * n.z);
    r += 0.78539816 * sh8 * (0.54627422 * (n.x * n.x - n.y * n.y));
    return max(r, 0.0);  // SH 截断振铃（高对比 HDR 尤甚）可产生负辐照度 → 负 radiance clamp 成黑点（Filament 同款钳制）
}

float3 irradianceSH(float3 n)
{
    // 迁移批 2：9 条手写 Load4 字节字面量清零，读 binding 27 的 IrradianceBlock（.xyz =
    // 系数、.w 留白，与原排布逐字节同）；卷积算术一个 bit 未动（本函数只剩转发）。
    return sh9Irradiance(sceneIrradiance.sh[0].xyz, sceneIrradiance.sh[1].xyz,
        sceneIrradiance.sh[2].xyz, sceneIrradiance.sh[3].xyz, sceneIrradiance.sh[4].xyz,
        sceneIrradiance.sh[5].xyz, sceneIrradiance.sh[6].xyz, sceneIrradiance.sh[7].xyz,
        sceneIrradiance.sh[8].xyz, n);
}

// 环境镜面 split-sum 第二项 BRDF 积分（免 LUT 纹理）。返回 (F0 * A + B)：
// prefiltered env 采样值乘此即环境镜面反射（能量守恒、粗糙金属不塌黑、恒非负）。
// A/B = GGX(height-correlated Smith, Schlick (1-VoH)^5) 半球积分的二维三次多项式拟合，
// 系数由蒙特卡洛数值积分（52 万样本/格 × 29×29 网格，x=NoV、y=roughness、定义域 [0.05,1]²）
// 最小二乘得出，最大误差 0.056（掠射角角落，典型区域 <0.02）；复现脚本 tools/brdf_fit.py。
// 前版手抄 "Karis 拟合" 的 B=-a1² 项致粗糙度全域大负值（非金属像素被减去天空亮度 →
// 墙面特定角度死黑 + 地面脏噪点），复盘见 git:调试历史 2026-09-13。
float3 envBrdfFactor(float NoV, float roughness, float3 F0)
{
    float x = clamp(NoV, 0.05, 1.0);
    float y = clamp(roughness, 0.05, 1.0);
    float A = (-0.117235 + 5.220972 * x + -8.006398 * x * x + 3.885701 * x * x * x)
        + (1.954888 + -14.014978 * x + 28.979388 * x * x + -16.481228 * x * x * x) * y
        + (-0.131519 + 7.607602 * x + -28.805193 * x * x + 19.973097 * x * x * x) * y * y
        + (-0.881902 + -0.051407 * x + 9.053260 * x * x + -7.915266 * x * x * x) * y * y * y;
    float B = (1.155254 + -5.110554 * x + 7.342248 * x * x + -3.416029 * x * x * x)
        + (-3.041213 + 17.121746 * x + -28.588772 * x * x + 14.698225 * x * x * x) * y
        + (2.639804 + -20.172317 * x + 38.436536 * x * x + -21.248779 * x * x * x) * y * y
        + (-0.701261 + 8.016208 * x + -17.080260 * x * x + 9.950964 * x * x * x) * y * y * y;
    return F0 * A + B;
}

// ── 屏幕 ↔ 世界重建（Phase 14 批 14.4 自旧 ao.frag / taa.frag 抬升为单一来源）──
//
// 为什么抬上来：`clipToWorld` / `worldFromDepth` 此前在旧 ao.frag 与 taa.frag 里**逐字相同
// 各存一份**（本批实测 diff 过），速度场是第三家。而速度场与 TAA 重投影的正确性判据恰恰是
// 「两者必须互逆一致」——三份拷贝意味着"改了两处忘第三处"不报错、画面照样动，正是本项目
// 反复踩的漂移形态（同 `readAoStrength` 从 tonemap 局部函数抬进本模块的理由）。
// 抬升 = 逐字搬移，一个算术 bit 未动；红线 = `just shot` 与基线逐位相同（已实测）。
//
// ⚠ 口径（改任何一行都要同步 `kdx/velocity_field.cppm` 的 CPU 侧镜像与它的单测）：
//   · ndc.x = uv.x·2−1，**ndc.y = 1 − uv.y·2**（framebuffer uv 原点左上、NDC 原点左下）；
//   · ndc.z = Vulkan 深度 [0,1] 直接用（0 = near、1 = far，`GLM_FORCE_DEPTH_ZERO_TO_ONE`）；
//   · 用的矩阵是头区契约字段 `SceneHeaderBlock::skyInvVP` = inverse(proj·view) 的**抖动后**口径（与深度缓冲配套）。

// ObjectMatrix（列 c0..c3）× 列向量：clip/M 变换一律"列组合"写法（同 sky/ao 的
// clipToWorld 惯例；勿按行主序点乘——ObjectMatrix 存的是列）。
float4 mulM(ObjectMatrix m, float4 v)
{
    return m.c0 * v.x + m.c1 * v.y + m.c2 * v.z + m.c3 * v.w;
}

// clip → world（头区 skyInvVP = inverse(proj·view)，**抖动后**口径；批 S-5 起走类型化
// 载体 SceneHeaderBlock，列组合口径不变 = mulM 展开后与本式逐运算子一致）
float4 clipToWorld(float4 clip)
{
    return mulM(sceneHeader.skyInvVP, clip);
}

// 屏幕 uv + 深度 → 世界坐标（y 翻转，Vulkan 深度直接用）
float3 worldFromDepth(float2 uv, float depth)
{
    const float4 clip = clipToWorld(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0));
    return clip.xyz / clip.w;
}

// 相机前向（世界空间单位向量）。用途 = 把世界点换算成 **view-space z**（= 投影后的 `clip.w`），
// 也就是规格 §2.3 定义的线性视深（`o_viewDepth = clipPos.w`）；表面匹配的深度项必须用它，
// 不能用 `length(P − eye)` 的径向距离。
// 取 NDC 中心 near/far 两点之差：`skyInvVP` 是**抖动后**逆矩阵，抖动只动 x/y ⟹ 前向方向的
// 误差 < 亚像素，远小于 10% 的深度阈值；不要把这里换回径向距离（两条链会得到两个测度）。
float3 readSceneViewForward()
{
    const float4 nearH = clipToWorld(float4(0.0, 0.0, 0.0, 1.0));
    const float4 farH = clipToWorld(float4(0.0, 0.0, 1.0, 1.0));
    return normalize(farH.xyz / farH.w - nearH.xyz / nearH.w);
}

/// 世界点 → 线性视深（view-space z = `clip.w`；规格 §2.3 的口径）。
/// 🔴 与 `prevViewProj * P` 的 `.w` **同测度**：temporal 的期望上一帧视深直接用后者，
/// 两者相减/相比才有意义。`eyePos` 与本函数的世界点都在**同一个渲染原点空间**。
float sceneViewDepth(float3 worldPos)
{
    return dot(worldPos - readSceneEyePos(), readSceneViewForward());
}

// clip → **framebuffer uv**（`worldFromDepth` 的逆方向；y 翻转互逆：uv.y = (1 − ndc.y)/2）。
// w ≤ 0（相机背后）时结果无意义，调用方须自行判——本函数不判，因为各消费者的拒收形态不同
// （taa.frag 直接输出本帧、velocity 写零）。刻意收 clip 而非世界点：调用方本来就要先拿
// clip 判 w，这样复用**不引入第二次矩阵乘**（taa.frag 换用它时算术逐位不变）。
float2 uvFromClip(float4 clip)
{
    const float2 ndc = clip.xy / clip.w;
    return float2(ndc.x * 0.5 + 0.5, (1.0 - ndc.y) * 0.5);
}

// 任意矩阵 × 世界点 → framebuffer uv（一步版；无需判 w 的调用方用这个）
float2 uvFromWorld(float3 world, ObjectMatrix m)
{
    return uvFromClip(mulM(m, float4(world, 1.0)));
}

// octahedral 解码（与 deferred_geometry.frag octEncode 同式自反；McTaggart **标准形
// +signNotZero**——折叠乘子两端必须一致。旧 −signNotZero 在赤道带 z≈0⁻ 产生 180°
// 翻转，2026-09-15 勘误）
//
// 批 15.1 后半自 light.frag 抬入本段（与 clipToWorld/worldFromDepth 同因、同法）：
// 它同属「从 G-buffer/深度恢复几何量」一族，而消费者从 light.frag 一个变成 light.frag +
// ssr.frag 多个——逐字各存一份正是上面段头写明的漂移形态（改了两处忘第三处不报错、
// 画面照样动）。抬升 = 逐字搬移，一个算术 bit 未动；红线 = `just regress ab` 逐位相同。
float3 octDecode(float2 e)
{
    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * select(n.xy >= 0.0, 1.0, -1.0);
    return normalize(n);
}

// ── 批 12.6 TAA（时域抗锯齿）尾区（迁移批 S-4 起 = 类型化载体，本文件零字节偏移）──
//
// 载体 = binding 30 的 `ConstantBuffer<TaaParamsBlock>`（§9.5 定案表给 TAA 区的号），物理
// 存储仍是 scene data 单 buffer 的 TAA 区（C++ 侧 kSceneDataTaaOffset 子范围描述符）。六段
// 本就同区连排（192B）⟹ 本批**零布局变更**；字段偏移只存在于反射生成物一处（写端
// writeSceneStaging 按同一个生成 struct 整块 memcpy ⟹ 两侧不可能各写一份偏移）。
//
// 字段语义（口径未变，全量推导 → scene_data.cppm kSceneDataTaa* 区注释）：
//   prevViewProj     上一帧**抖动后** proj·view（产出**抖动网格**坐标）
//   motion           prevSpin · inverse(curSpin)（spin 关 = 单位阵）
//   params           (feedback, historyValid, 本帧内容位移 c_t 的 x/y px)
//   prevContentShift (上一帧内容位移 c_{t−1} 的 x/y px, **AO 已施加标志** z, 保留) —— 13.5/13.6
//   inputKernel      (输入侧重建核选择 x, yzw 保留) —— 批 13.8，默认 0 = 双线性 = 逐位今天
//   clipControl      (历史裁剪消融门 x, 软裁剪 λ y, zw 保留) —— 批 13.11，默认 0 = 逐位今天
//
// 矩阵口径提醒（改动前必读）：
//   · 重建世界坐标用头区契约字段 `SceneHeaderBlock::skyInvVP`，它是**抖动后** proj·view 的逆（与深度配套）；
//   · 投回上一帧用这里的 prevViewProj（**也是抖动后**），产出**抖动网格**坐标；
//   · 批 13.5 起历史住**基空间** ⟹ 上一步的抖动网格坐标要**减 c_{t−1}** 才对齐历史。
//     ⚠ 这三条**成对**：prevViewProj 的口径与「减不减 c_{t−1}」必须二选一配套，
//       都做或都不做都会让静止机位 0.667px 游动原样回来。
// historyValid = 0 时 taa.frag 直接输出本帧（逐位旁路，首帧/resize/跳切走这条）。
struct TaaParamsBlock
{
    ObjectMatrix prevViewProj;  // @0  列主序 4 列（§9.4：契约里的矩阵一律 ObjectMatrix）
    ObjectMatrix motion;        // @64 列主序 4 列
    float4 params;              // @128
    float4 prevContentShift;    // @144
    float4 inputKernel;         // @160
    float4 clipControl;         // @176
};

[[vk::binding(30, 0)]]
ConstantBuffer<TaaParamsBlock> sceneTaa;

ObjectMatrix readTaaPrevViewProj()
{
    return sceneTaa.prevViewProj;
}

ObjectMatrix readTaaMotion()
{
    return sceneTaa.motion;
}

// ── Phase 15 批 15.1 SSR 尾区（迁移批 S-3 起 = 类型化载体，本文件零字节偏移）──
//
// 载体 = binding 31 的 `ConstantBuffer<SsrParamsBlock>`（§9.5 定案表给 SSR 区的号），物理
// 存储仍是 scene data 单 buffer 的 SSR 区（C++ 侧 kSceneDataSsrOffset 子范围描述符）。
// 三段合并成一个契约 struct ⟹ 原来「只有 C++ 那一侧有 static_assert 钉、shader 侧漂移
// 只能靠端到端判据 just ssr-check 抓」的**单向钉**换成两侧同源（生成物逐字段 offsetof
// assert + 写端整块 memcpy）。区内布局（字节 = 契约字段偏移，反射真值）：
//   @0   mat4 viewProj —— 本帧**抖动后** proj·view（与 @64 skyInvViewProj 严格互逆、
//   与深度缓冲配套；SSR 命中点投回屏幕 uv 用正向矩阵，消费方配 mulM/uvFromWorld 列组合惯例）。
//   @64  vec4 params —— (sceneRadius, maxDistanceRadii, thicknessPx, biasPx)：
//   x = SceneBounds.radius（世界空间场景并集包围球半径 = 尺度无关参数锚点），yzw = 由它
//   导出的三个无量纲系数（configs/runtime.lua `ssr` 块）。
//   @80  vec4 gate —— (roughFull, roughCutoff, blurScale, 保留)：x/y = 粗糙度门控区间
//   （与场景尺度无关，故单独一槽；分组理由 → scene_data.cppm 同槽注释）；z = 螺旋模糊半径
//   系数（批 15.3 子步 B，ssr_apply 消费，全分辨率 px 口径）。
// 为什么是 CPU 直传正向矩阵而不是 shader 里 inverse(@64)：inverse(inverse(M)) 与 M 无位级
// 契约，而 SSR 的 uv 精度直接进 ray march 采样位置（全量推导 → scene_data.cppm 同槽注释）。
struct SsrParamsBlock
{
    ObjectMatrix viewProj;  // 本帧抖动后 proj·view（列主序 4 列，同阴影 VP 惯用法）
    float4 params;          // (sceneRadius, maxDistanceRadii, thicknessPx, biasPx)
    float4 gate;            // (roughFull, roughCutoff, blurScale, 保留)
};

[[vk::binding(31, 0)]]
ConstantBuffer<SsrParamsBlock> sceneSsr;

ObjectMatrix readSsrViewProj()
{
    return sceneSsr.viewProj;
}

// SSR 尺度锚点与三个导出系数（x = SceneBounds.radius，空场景 = 0；yzw = maxDistanceRadii /
// thicknessPx / biasPx）。消费者 = ssr.frag；口径与兜底责任 → scene_data.cppm SSR 区注释。
// **系数无 shader 侧默认值**（唯一真相源 = RuntimeConfig）。
float4 readSsrParams()
{
    return sceneSsr.params;
}

// SSR 粗糙度门控 + 模糊旋钮（x = roughFull、y = roughCutoff、z = blurScale、w 保留）。
// x/y 消费者 = ssr_trace.frag 的 `1 - smoothstep(x, y, roughness)`；⚠ 要求 x < y（反了 =
// 门控反向），不变式落点与「配置层为何不校验」→ scene_data.cppm SSR 区注释。
// z 消费者 = ssr_apply.frag 的螺旋模糊半径（roughness × z，**全分辨率 px**；0 = 消融档 =
// 纯双线性上采样）。批 15.3 子步 B 起占用（此前措辞「zw 保留」，w 仍保留）。
float4 readSsrGate()
{
    return sceneSsr.gate;
}

// ── Phase 15 批 15.2 子步 A 湿面区（迁移批 1 起 = 类型化载体，本文件零字节偏移）──
//
// 载体 = binding 32 的 `ConstantBuffer<WetParamsBlock>`（§9.5 定案表给湿面区的号）。
// 物理存储仍是 scene data 单 buffer 的湿面区（C++ 侧 kSceneDataWetOffset 子范围描述符，
// SceneDataService::ensure 写一次），但**本文件不再有任何字节字面量**——字段偏移由
// scalar layout + 反射契约（scene_forward_schema 登记 → scene_forward_types_generated）
// 两侧同源，C++ 写侧子区偏移与 struct 字段偏移的同步由生成物 static_assert 兜底。
// 湿面**身份**（哪些面湿）不占参数 = `1 - smoothstep(readSsrGate().x, readSsrGate().y,
// roughness)`，与 SSR 粗糙度门控同区间同源（结构上排除「反射了但没压暗」的错配；
// 理由 → scene_data.cppm 湿面区注释）。
// 消费者 = deferred_geometry.frag.slang 湿面 G-buffer 调制（15.2B 已接线，默认开；
// 消融档 `--set strength=0` 实测逐位 = 换锚前旧图）。
// **系数无 shader 侧默认值**（唯一真相源 = WetTuning 成员初始化器，kdx/runtime_config.cppm）。
struct WetParamsBlock
{
    float4 params;   // (strength, dark, roughLo, roughHi) = 身份调制系数（@0）
    // (rippleAmp, puddleFreqRadii, 锚定偏移 x, 锚定偏移 z) = 空间变化参数（@16）。
    // 🔴 zw 自债-152 起**占用**（此前是「保留」）= 图案锚定偏移，见 readWetSpatial。
    float4 spatial;
};

[[vk::binding(32, 0)]]
ConstantBuffer<WetParamsBlock> sceneWet;

float4 readWetParams()
{
    return sceneWet.params;
}

// 湿面空间变化参数（x = rippleAmp 水膜法线扰动幅度、y = puddleFreqRadii 水洼噪声频率
// = 本值 / sceneRadius，尺度无关口径同 ssrParams.x 的锚点；🔴 zw = **图案锚定偏移** =
// 「本帧渲染原点 − 场景锚」的 xz，由 CPU 在 double 域做差后收窄，见 deferred_geometry 注）。
// 消费者 = deferred_geometry 湿面 G-buffer 调制（15.2B 已接线）；⚠ wetParams 的 z < w（roughLo < roughHi，反了 = 空间
// 调制方向倒置），不变式落点与「配置层为何不校验」→ scene_data.cppm 湿面区语义注释（params 槽）。
// 🔴 zw **不是**调参旋钮：它由 fillWetParams 每帧按渲染原点算，配置里没有对应键。出厂工作点
// （entity 不写 position）+ 门关（原点恒零）⟹ zw 恒 (+0.0, +0.0) ⟹ 消费点 `P.xz + zw` 与
// 债-152 之前逐位相同（三枚截图锚逐位不变就是这条的图像级判据）。
float4 readWetSpatial()
{
    return sceneWet.spatial;
}

// ── 水面 v0 参数区（binding 53，scene data 尾区）──
//
// 载体 = scene data 单 buffer 的 water 子区（C++ 侧 kSceneDataWaterOffset 子范围描述符）。
// 水面 v0 是**屏幕空间 compute**：从 depth 还原世界坐标，视线与水位平面求交，只有交点落在
// 相机与场景表面之间时才着色；不建水面网格。参数由 `WaterTuning`（kdxbase）每帧填充，
// shader 侧**不留 fallback 常量**（默认值唯一真相源 = WaterTuning 成员初始化器）。
//
// 字段 = 十六个 vec4（256B，scalar layout 无 padding；P1-E2 起尾区从 96B 扩到 256B，
// 恰好填满 kSceneRegionAlign 的 256B 对齐间隙 ⟹ 后续各区基址不动）：
//   view       = (水位[渲染原点相对 Y], 波尺度, 波速, 法线强度)
//   optics     = (折射 UV 强度, 吸收距离尺度, 泡沫深度, 泡沫强度)
//   shallow    = (浅水色 rgb, F0)
//   deep       = (深水色 rgb, 深水色混合距离)
//   absorption = (吸收系数 rgb, 反射权重倍率 saturation(F × gain))
//   reflection = (环境未上传时的反射回落色 rgb, 水面粗糙度)
//   maskShapes[7] = 每形 (ax, az, bx, bz)：世界 XZ 的胶囊轴（渲染原点相对；a == b = 圆盘）。
//                   水体掩码 = 这些形状的并集——只在其内合成水，修掉「无限水平面把地形
//                   侧壁/地图边缘也当水」的亮蓝圈（E2）。来源 = 资产配置（单一真相源在
//                   资产侧 scene_layout 的水域定义），引擎不硬编码场景常量。
//   maskRadii  = (r0, r1, r2, r3) 前四个形状的半径
//   maskRadii2 = (r4, r5, r6, _) 后三个形状的半径（r <= 0 = 空槽）
//   maskParams = (有效形状数, 软边宽度[米], 保留, 保留)
struct WaterParamsBlock
{
    float4 view;
    float4 optics;
    float4 shallow;
    float4 deep;
    float4 absorption;
    float4 reflection;
    float4 maskShapes[7];
    float4 maskRadii;
    float4 maskRadii2;
    float4 maskParams;
};

// 载体与 `readWater*` 访问器住 **water_params.slang**（只被 water.comp import）：binding 53
// 若声明在本文件，所有 `import scene` 的 compute shader 都会多一条绑定（compute binding 表
// 与 push 计数测试随之漂）。本文件只保留契约 struct 供反射/生成物使用。

// ── 标准透射参数区（P2b，binding 56，scene data 尾区 kSceneDataTransmissionOffset）──
//
// 载体 = scene data 单 buffer 的 transmission 子区（C++ 侧子范围 UBO 描述符）。字段 =
// 一个 vec4 `viewport` = (渲染宽, 渲染高, 1/宽, 1/高)，由 renderListSystem 从 registry 的
// `RenderExtent` 每帧填入（与投影 / TAA 抖动同一个渲染网格口径——shader 里**没有**第二份
// 分辨率常量，这就是唯一真相源）。
// 消费者 = transparent.frag 的 transmission 分支：SV_Position.xy 是像素中心（framebuffer
// 坐标、原点左上），乘 zw 即归一屏幕 uv（Vulkan 纹理 uv 同为左上原点），用于采样
// transmission_color（binding 55）。点光可见度按像素坐标读 binding 63 SSBO（尺寸取
// scene header 的 renderWidth/renderHeight）。
struct TransmissionParamsBlock
{
    float4 viewport;  // (width, height, 1/width, 1/height)
};

[[vk::binding(56, 0)]]
ConstantBuffer<TransmissionParamsBlock> sceneTransmission;

float4 readTransmissionViewport()
{
    return sceneTransmission.viewport;
}

// ── 点光阴影策略区（I2 Phase 1b，binding 73，scene data 尾区 kSceneDataPointShadowPolicyOffset）──
//
// 策略归编辑器/配置所有（docs/I2_混合阴影_plan.md §3.1/§3.4）：引擎只提供两个后端原语 +
// 这份契约 + 一个默认 preset，不把「近景必须 RT、远景必须 EVSSM」写死。本块 = `PointShadowPolicy`
//（shadow_config）每帧下发到 GPU 的字节形态；决策函数住 point_shadow_policy.slang
//（pointShadowBackendForLight / pointShadowSspForLight），消费方（point_shadow.frag /
// rtgi_di_final.comp）在后续 Phase 只调用那几个函数。
//
// 🔴 旧档 `point_shadows = "off"/"rt"` 构造性逐位不变：CPU 侧对这两档写**全零块**
//（flags.x = policyActive = 0），shader 决策函数先看 flags.x 早退；`"rt"` 档不读 near_ssp。
//
// 编码（C++ 常量 = scene_forward_types_generated 的 schema constants；shader 侧同名
// `static const uint` 锚点住 point_shadow_policy.slang，反射对账面 3 对账）：
//   后端：0 off / 1 rt_ssp / 2 evssm；度量：0 view_depth；
//   档位 policyMode：0 legacy（off/rt）/ 1 rt_ssp / 2 evssm / 3 hybrid；
//   覆盖容量 = 8（overrides 数组长度 = 常量 kPointShadowOverrideCapacity）。
struct PointShadowPolicyBlock
{
    // x = backendNear code, y = backendFar code, z = layerMetric code, w = nearDistance（米）
    float4 selection;
    // x = nearSsp, y = evssmMaxLights, z = evssmFaceResolution, w = evssmExponent
    float4 rt;
    // x = evssmSearchRadius, y = evssmMaxPenumbra, z = policyMode code, w = 保留 0
    float4 evssm;
    // x = policyActive（只在 rt_ssp/evssm/hybrid 为 1）, y = overrideCount, z/w 保留 0
    float4 flags;
    // 每项：x = lightIndex, y = backend code, z = ssp（0 = 用全局）, w = nearDistance（<0 = 用全局）
    float4 overrides[8];
};

[[vk::binding(73, 0)]]
ConstantBuffer<PointShadowPolicyBlock> pointShadowPolicy;

PointShadowPolicyBlock readPointShadowPolicy()
{
    return pointShadowPolicy;
}

// ── 点光 EVSSM face 数据区（I2 Phase 3a，binding 74，scene data 尾区
//    kSceneDataPointShadowFaceOffset）──
//
// 固定容量的 CPU→GPU 契约：点光深度图集的每面 view-proj、每面 near/range、以及入选灯的
// 位置/参数/图集布局/tile 映射。容量由 schema 常量钉死（scene_forward_schema.lua 与 C++
// 侧 shadow_config::kPointShadowEvssmMaxLights 同值）：
//   kPointShadowEvssmMaxLights        = 8   （灯数组每段 8 项）
//   kPointShadowEvssmFaceCapacity    = 48  （8 灯 × 6 面）
//   kPointShadowEvssmLightIndexCapacity = 32（lightTileBase 映射的场景灯下标范围）
// faceSlot = slot × 6 + face（face 序：0 +X, 1 −X, 2 +Y, 3 −Y, 4 +Z, 5 −Z）。
// 未入选灯的槽 = 全零（lightParams.w = selected = 0）；lightTileBase 默认全 −1（不在图集）。
// 生产端 = render_list_point_shadow（CPU 选灯 + 面矩阵），布局数学 = point_evssm_layout。
struct PointShadowFaceBlock
{
    // 每面 view-proj（透视 90°，列主序 4 列；faceSlot = slot×6+face）
    ObjectMatrix viewProj[48];
    // 每面 (x = near, y = range, z/w = 0)
    float4 nearRange[48];
    // 每灯 (xyz = 渲染相对空间的灯位置, w = range)
    float4 lightPositionRange[8];
    // 每灯 (x = 灯半径, y = near, z = tileBase, w = 入选标志 1/0)
    float4 lightParams[8];
    // 每灯 (x = faceRes, y = cols, z = atlasSize, w = maxMipLevel)；未用槽全 0
    float4 lightAtlas[8];
    // 场景灯下标 0..31 → tileBase（≥0）或 −1（不在图集 = 回退 RT）；每 vec4 装 4 项
    float4 lightTileBase[8];
};

[[vk::binding(74, 0)]]
ConstantBuffer<PointShadowFaceBlock> pointShadowFaces;

ObjectMatrix readPointShadowFaceViewProj(uint faceSlot)
{
    return pointShadowFaces.viewProj[faceSlot];
}

float4 readPointShadowFaceNearRange(uint faceSlot)
{
    return pointShadowFaces.nearRange[faceSlot];
}

float4 readPointShadowLightPositionRange(uint slot)
{
    return pointShadowFaces.lightPositionRange[slot];
}

float4 readPointShadowLightParams(uint slot)
{
    return pointShadowFaces.lightParams[slot];
}

float4 readPointShadowLightAtlas(uint slot)
{
    return pointShadowFaces.lightAtlas[slot];
}

// lightTileBase 是 32 项扁平表（8×vec4，每 vec4 四项）：index 越界返回 −1（不在图集）。
float readPointShadowLightTileBase(uint lightIndex)
{
    if (lightIndex >= 32)
        return -1.0;
    return pointShadowFaces.lightTileBase[lightIndex >> 2][lightIndex & 3];
}

// AO 施加强度：契约字段 SceneHeaderBlock::envParams.w，ao.strength 键（出厂值来自 sidecar），0 = 逐位旁路。
// ⚠ 自批 13.6 起有**两个**消费者（taa.frag 施加 / tonemap 按标志施加），故从 tonemap 的
//   局部函数**抬进本模块**——同一个标量写两处必然漂移（本项目反复踩过）。
float readAoStrength()
{
    return sceneHeader.envParams.w;
}

// (x = feedback 本帧权重, y = historyValid 1/0, z/w = **本帧内容位移 c_t** 像素)。
// ⚠ zw 自批 13.5 起被 taa.frag 真读（输入侧 un-jitter）；此前装 jitterPx 但从未被读。
// 口径 = `taa_jitter.cppm::contentShiftPx` = `(+jx, −jy)`，**不是** jitterPx（差一个 y 轴翻号）。
float4 readTaaParams()
{
    return sceneTaa.params;
}

// 批 13.5 历史基空间修正：**上一帧内容位移 c_{t−1}** 像素（x/y）+ 批 13.6 AO 施加点标志（z）。
// 用途：prevViewProj 产出的是抖动网格坐标，减本值才落到基空间历史网格。
// 语义与「为什么偏移由 CPU 算好」全在 scene_data.cppm TAA 区 `prevContentShift` 字段注释里。
float4 readTaaPrevContentShift()
{
    return sceneTaa.prevContentShift;
}

// 批 13.6：AO 是否**已在 tonemap 之前施加过**（1/0）。= 1 ⟹ tonemap 必须跳过自己的 AO
// 乘法，否则双施；= 0 ⟹ tonemap 照旧施加（没有更早的施加点时的唯一施加点）。
// 施加者有两个（批 14.5 第三批起）：**taa pass**（批 13.6，乘在时域滤波之前）或专用的
// **ao_apply pass**（与"谁做时域"解耦，FSR 当时域滤波器时用它）。两者互斥。
// 名字从 `readTaaAoApplied` 改成本名正因此——旧名在只有 taa 一个来源时对，现在会误导。
// ⚠ 该标志由 CPU 侧写**实际图形态**（`aa.taa` plan 是否落图），**不是**配置键 taa.enabled
//   ——自定义 blit 上屏图配置开了 TAA 也装饰失败，若拿配置派生就会「taa pass 不存在 + tonemap
//   又跳过」= AO 一次都不施加。零布局变更（复用 .z 保留位，static_assert 不变）。
float readAoAppliedPreTemporal()
{
    return sceneTaa.prevContentShift.z;
}

// 历史拒收诊断门标志（`taa.diag_reject`，1/0，默认 0 = 今天）。= 1 ⟹ taa.frag 把逐像素
// 「历史怎么了」码写进输出 alpha（0 收下 / 0.25 裁剪 / 0.5 盒拒收 / 0.75 重投影拒收 /
// 1 无历史），RGB 一个 bit 不动。回读 = `POST /shot {"attachment":"taa_out"}`。
// 零布局变更（复用 .w 保留位，static_assert 不变）。
float readTaaDiagReject()
{
    return sceneTaa.prevContentShift.w;
}

// 输入侧 un-jitter 的**重建核选择**（`taa.input_kernel`，默认 0 = 双线性 = 逐位今天）。
// 0 = 双线性（4 抽头，权重恒 ∈[0,1]）｜ 1 = Catmull-Rom 4×4（与历史侧同一份权重实现）｜
// 2 = Lanczos3 6×6（Filament 输入侧用的那个）。消费端 = taa.frag.slang `sampleInputColor`。
// ⚠ 本区**新增** 16B（@723616，kSceneDataTaaBytes 160 → 176）——前四个槽的四个分量
//   全部有主（feedback/historyValid/c_t.xy、c_{t−1}.xy/aoApplied/diagReject），无处复用。
//   门关（0）⟹ taa.frag 走双线性分支，一个 bit 不动（红线由 `just shot` sha256 钉）。
float readTaaInputKernel()
{
    return sceneTaa.inputKernel.x;
}

/**
 * 历史裁剪消融门（`taa.clip_mode` / `taa.clip_soft`，批 13.11）。
 * x = clip_mode（0 现行 = **逐位今天** / 1 关盒 / 2 绕 centroid 扩 1.5× / 3 box9 / 4 软裁剪），
 * y = 软裁剪 λ（仅 mode=4 读；**无量纲** = 每帧最多走完「到盒边界距离」的 λ 分之一）。
 * 消费端 = taa.frag.slang 历史裁剪段。为什么这条门存在（clip 在 blend 之前 ⟹ 一次裁剪 =
 * 一次历史重置 ⟹ 相位依赖方差 100% 注入输出）→ `scene_data.cppm` 同槽注释与
 * `git:调试历史` 2026-10-06。
 */
float4 readTaaClipControl()
{
    return sceneTaa.clipControl;
}

/**
 * RTGI 探针网格参数（binding 35；scene data 尾区 `kSceneDataRtgiOffset`，`RtgiParamsBlock`
 * 80B = 5×vec4）。消费端 = light.frag 的 GI 项（`rtgiIrradiance`，经 `rtgi.slang`）。
 *
 * 三个字段的口径（**全部由 CPU 从 `RtgiGridParams` 算一次**，shader 不重推）：
 *  · `grid.x` = 1/0：网格缓存里有没有真数据（= 烘焙跑过）。
 *    = 0 时 9 枚 3D 纹理内容是 Resources 的 1×1×1 零占位图，读出来也是 0——本标志
 *    让"没有 RTGI"与"有 RTGI 但探针全黑"在像素上可分，也让门关路径不付采样代价。
 *  · `grid.yzw` = (resX, resY, resZ)：三维格点数（探针取格单元中心，见 `gridProbePosition`）。
 *  · `origin.xyz` = AABB 下角（**渲染相对空间**：`fillRtgiParams` 写 `aabbMin − 本帧渲染原点`，
 *    与 G-buffer/采样点 P 同空间；不要再加渲染原点）。
 *  · `extent.xyz` = AABB 边长（上角 − 下角）。
 *
 * 🔴 采样坐标换算（探针取格单元中心，纹素中心在 (i+0.5)/n）：
 *    uvw = saturate((P − origin) / extent)        世界 → 3D 纹理采样坐标（三线性）
 *    推导与 GT 侧 `gridProbePosition` 同一份格点定义，改一端必须改另一端。
 */
struct RtgiParamsBlock
{
    float4 grid;     // (enabled, resX, resY, resZ)
    float4 origin;   // (minX, minY, minZ, 0)
    float4 extent;   // (sizeX, sizeY, sizeZ, 0)
    // (**x = 保留位（恒 0）**, **y = directGt**, **z = 实时消费门**, **w = 半→全 uv 换算常数**)：
    // x 曾是 AO 通道编码（1 = SSAO / 2 = RTAO，读取面 `readAoMode`）——AO 只剩 RTAO 一条通道后
    // 已删除，x 恒写 0；保留这个 vec4 布局以免改 struct/schema（reflect 不需要动）。
    // y = 🔴 **debug-only** 门 `rtgi.direct_gt`（configs/runtime.lua）：1 = light.frag 的 GI 项
    // **不采 SH9 探针网格**，改采 binding 47 的屏幕空间逐像素直接辐照度（`/gt-direct` 产出，
    // `readRtgiDirectGt` 消费）；0 = 出厂 bake（逐位不变）。2AFC「真 GT 渲染」的前置。
    // z = 实时单帧消费门（图事实 `rtgiTraceDecorated`，**不是**配置意图 `rtgi.realtime`）：
    // 1 = `rtgiIrradiance` 改采 binding 52 的 `rtgi_signal` 并乘 π（读取面唯一 =
    // `rtgi.slang::readRtgiRealtime`）；0 = 一次比较都不进（逐位不变）。
    // w = `kRtgiSignalScale`（rtgi_signal 相对渲染网格的缩放，当前 0.5）：消费者据此把全分辨率
    // 像素折回半分辨率网格，**不在 shader 里写死**（实时 GI 将来单独降档只改 CPU 一处）。
    // 🔴 为什么 z/w 复用本 vec4 的保留位、而不是加第 6 个 vec4：加字段 = 改 `RtgiParamsBlock`
    //    的 sizeof（80B → 96B）⟹ 牵动 scene data 尾区宽度、区基址的 256 对齐、反射生成物与
    //    `tests/test_rtgi_params.cppm` 的偏移镜像；而这两枚与 x/y 是**同一个配置面**（GI 来源
    //    怎么选）+ 同帧同生产者（fillRtgiParams）写入，语义上也该同槽。
    // 🔴 为什么这四枚标志住 RTGI 区：它们是「AO/GI 如何组合」的同一个配置面
    // （docs/rtgi_gt_参考路径追踪.md §3.2），与 GI 的 consume 位同源同帧写入。
    float4 aoParams;
    // RTGI **表面探针消费**（阶段 3；x = 门，yzw = 每帧平移）：
    //  · x = `rtgi.surface_probes_consume` 且查找表已装进 binding 48..51 ⟹ 1（读取面唯一 =
    //    `rtgi.slang::readRtgiSurfaceEnabled`）：`rtgiIrradiance` 先走「表面探针 + 最近 K 查找」，
    //    无候选回退本块上面的体网格三线性。门关 = 0 ⟹ 分支不进，逐位不变（红线）。
    //  · yzw = **渲染原点 − RT 原点**（小偏移，double 域做差后收窄）：探针表住 **RT 原点空间**
    //    （阶段 1 内存表逐位拷贝，消费端零原点算术），而 P 是渲染原点相对的 ⟹ 查询点
    //    P_rt = P + yzw。门关写 0（不读）。为什么每帧写：渲染原点跟相机走、RT 原点是启动期
    //    建 TLAS 的冻结事实，两者差随相机移动增长——烘进静态表 = 相机一动 GI 整体平移。
    // 🔴 为什么是本块的第五个 vec4（80B = 5×vec4）而不是新区域：它与 grid/aoParams 同为
    //    「GI 来源怎么选 + 在哪个空间查」的每帧量，同帧同生产者（fillRtgiParams）写入；
    //    新开区域 = 给同一族配置造第二个载体（先例裁决 → scene_data.cppm RTGI 区注释）。
    float4 surfaceParams;
    // ── 布局占位（探针 GI 删除后保留的两个 vec4，offset 80/96）──
    // reservedGi0.x = 自发光烘焙探针场消费门（>0.5 才采 binding 64..72）；
    // y = 主表面自发光烘焙抑制位（= 自发光灯具已导出真实点光：`rtgiEmissiveBakeReady`
    // 额外要求 y < 0.5，避免主表面无影场与灯具点光双计；次级 GI 的 `rtgiEmissiveFieldReady`
    // 仍只看 x）；z = 命中面直接光灯数组无有效非灯具灯（`rtgiHitRadiance` 跳过灯循环）；
    // w = 自发光场已并入主体体场（`rtgiVolumeIncludesEmissive`；消费端不重复叠加/采样）。
    // reservedGi1 保留。两者 CPU 侧每帧写（门关 = 精确 +0），保留 144B 布局与其后基址。
    float4 reservedGi0;
    float4 reservedGi1;
    // xyz = **渲染原点 − RT 原点**（小偏移，double 域做差后收窄）：探针位置与 TLAS 住 RT 原点
    //   空间（烘焙那枚冻结原点），而 G-buffer 的 P 住渲染原点相对空间 ⟹ 查询点要平移。
    //   与上面 surfaceParams.yzw 是**同一个差**，但刻意不复用那三个分量：那三个的门是
    //   `surfaceConsume`（门关写 0 是它的既有契约，有单测钉），复用 = 让两扇互不相干的门
    //   共享一份字节。w = 0（未用）。
    float4 rtgiGridShift;
    // ── ReSTIR GI 的 final 口径门（2026-11-11 标准 BRDF final 那一刀加的，第 9 个 vec4）──
    // x = **ReSTIR final 出射 radiance 门**：1 ⟹ `rtgi_diffuse_full` 里装的是**出射 radiance**
    //   （`restir_resolve` 已经乘过 BRDF 与 visibility），消费者 `light.frag` / `transparent.frag`
    //   的 GI 项**直接加**它，不再走 `rtgiDiffuse`（那条会再乘 π 与 albedo/π = **双乘 albedo**，
    //   暗一个与材质成比例的量，而画面照动、VVL 静默）。读取面唯一 =
    //   `rtgi.slang::readRtgiFinalBrdf`。
    //   🔴 CPU 侧真值 = **图事实** `rtgiTraceDecorated && rtgi.restir`（不是配置意图
    //   `rtgi.restir` 单独一个）：装饰没落图而 shader 去按出射口径消费一张没人写的图 = 无声黑 GI，
    //   与 `aoParams.z` 是同一条既有纪律。
    //   0 = 走旧的 `rtgiDiffuse`（探针 / 对照臂 trace 两条路照旧，出厂逐位不变）。
    // y = **ReSTIR DI 点光源直出门**（图事实 `rtgiDiDecorated`，读取面唯一 =
    //   `rtgi.slang::readRtgiDiConsume`）：1 ⟹ light.frag 采 binding 57 的 `rtgi_di_out`
    //   并直接加（出射 radiance）；0 = 不读。
    // z = **SSGI 接管门**（图事实 ssgi 落图，读取面唯一 = `rtgi.slang::readRtgiSsgiConsume`）：
    //   1 ⟹ light.frag 不叠加 RTGI 漫反射（SSGI apply 合入 scene_hdr，零双计）；0 = 原路径。
    // w = 保留（恒 0）。
    // 🔴 **为什么必须新开第 9 个 vec4、而不是复用 aoParams 的保留位**（与上面那段"为什么 z/w
    //    复用 aoParams"看似矛盾，差别在门归谁）：aoParams 的四格是「AO/GI 如何组合」这一个配置面，
    //    而本位是「ReSTIR 这条 pass 的产物是什么量」—— 它由**图形态**决定，与 AO 档正交
    //    （ssao 档与 rtao 档下它都要能是 1）。复用 = 让两扇互不相干的门共享字节，
    //    先例裁决同 rtgiGridShift 与 surfaceParams.yzw 那一对。
    // 🔴 加这一格 = `RtgiParamsBlock` 从 128B（8×vec4）长到 **144B**（9×vec4）⟹
    //    `kSceneDataRtgiBytes` / `kSceneDataBytes` 两处 static_assert 与 `tests/test_rtgi_params`
    //    的偏移镜像同步跟改（那是这条布局面的守卫）。
    float4 finalParams;
    // ── 上一帧的坐标平移（债-211，第 10 个 vec4）──
    // xyz = **上一帧渲染原点 − RT 原点**（`originDelta(taa.payloadPrevOrigin, rtOrigin)`，double 域
    //   做差后收窄；w = 0）。历史表面点住**上一帧**渲染相对空间，进 RT 空间要用上一帧的平移，
    //   不能用当前的 `rtgiGridShift`（跳点帧差一个吸附步长，本场景 6.25 cm）。
    //   用途 = `scene.slang::prevSceneToScene` 把历史点搬回本帧渲染空间；不改当前帧消费者的
    //   `rtgiGridShift`。门关 / 静止机位两枚 shift 相等 ⟹ `prevSceneToScene` 是逐位恒等。
    // 🔴 加这一格 = `RtgiParamsBlock` 从 144B（9×vec4）长到 **160B**（10×vec4）⟹
    //    `kSceneDataRtgiBytes` / `kSceneDataBytes` 两处 static_assert 与 `tests/test_rtgi_params`
    //    的偏移镜像同步跟改（那是这条布局面的守卫）。
    float4 prevRtgiGridShift;
};

[[vk::binding(35, 0)]]
ConstantBuffer<RtgiParamsBlock> rtgiParams;

RtgiParamsBlock readRtgiParams()
{
    return rtgiParams;
}

/// 渲染相对点 → **RT 原点空间**（TLAS 实例矩阵所在的那个冻结空间）。
///
/// `rtgiGridShift.xyz = 渲染原点 − RT 原点`；G-buffer 位置、`worldFromDepth`、灯位置都在渲染
/// 相对空间，而 `TraceRayInline` 打的 TLAS 在 RT 原点空间 ⟹ **凡是拿渲染相对点当射线起点
/// 的地方都必须过本函数**。不过的后果不是"略有偏差"：射线起点整体偏一个「当前渲染原点 −
/// 启动机位」，静止机位下只差几厘米（看不出），相机一走，阴影/遮挡就整片跟着相机滑。
///
/// 🔴 只作用在**起点**上：方向量（`toLight` / 采样方向）平移不变，别顺手也加一遍。
/// ⚠ 本函数只认**本帧**渲染相对点；上一帧历史点（surface 历史）先过 `prevSceneToScene`
/// 搬回本帧，再走本函数（债-211）。
float3 sceneToRtSpace(float3 p)
{
    return p + readRtgiParams().rtgiGridShift.xyz;
}

/// 上一帧渲染相对点 → **本帧渲染相对空间**（只修正渲染原点跨帧跳变，债-211）。
///
/// 历史表面点（G-buffer/surface 历史里的 `pos`）写于上一帧渲染空间；本帧用它时（重投影后的
/// Jacobian / target / 视线方向 / 上一帧 TLAS 射线）必须先减掉两帧原点差 ΔO：
/// `rtgiGridShift − prevRtgiGridShift = origin_t − origin_{t−1}`。
/// 门关 / 静止机位（两枚 shift 相等）⟹ 减 0 逐位恒等（不改出厂静止帧）。
float3 prevSceneToScene(float3 p)
{
    const float3 shiftDelta = readRtgiParams().rtgiGridShift.xyz
        - readRtgiParams().prevRtgiGridShift.xyz;
    return p - shiftDelta;
}

/// **RT 原点空间 → 渲染相对空间**（`sceneToRtSpace` 的逆：同一个平移、同一个出处）。
///
/// 用途 = 把 RT 射线求出的命中点交回渲染相对空间的消费者（灯位置、G-buffer 同空间的距离判据
/// …）。🔴 两处必须成对写、成对改：只改一边 = 某个量偏一个 `rtgiGridShift`，而它在静止机位
/// 下恰好接近 0（渲染原点 ≈ RT 原点时才看得出是"相机一动就整片滑"）。
float3 rtSpaceToScene(float3 p)
{
    return p - readRtgiParams().rtgiGridShift.xyz;
}
