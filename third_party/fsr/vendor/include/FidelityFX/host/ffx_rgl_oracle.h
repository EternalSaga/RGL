// RGL-PATCH(P15) —— **开发期观测缝**（只在 `FFX_RGL_FSR_DUMP` 定义的构建里存在）。
//
// 为什么单独一个头而不是塞进 ffx_fsr3upscaler.h：
//   · 交付库 `ffx_fsr3upscaler_vk` **不定义** `FFX_RGL_FSR_DUMP` ⟹ 整个头内容被预处理掉，
//     交付二进制里没有事件类型、没有 sink 符号、没有回读查询（`nm` 可核）。
//   · 本头只描述「缝里发什么」：事件类型 + 一个 sink 回调 + 一个资源句柄查询。
//     **不含档位/比较/落盘逻辑**——那些住 dev-only 夹具 `smoke/fsr_oracle.cpp` 的
//     concept/policy 层。vendor 树保留（2026-12-30 用户裁决：frame generation 后续复用）⟹
//     本文件与所有 `RGL-PATCH(P15)` 点保留在 oracle 变体里；若将来退役 vendor 再整体删。
//
// 事件的发射点（共 8 个，逐条见 PATCHES.md P15）：
//   1. 6 类 clear/discard/reset 动作（ACTION）——`ffx_fsr3upscaler.cpp`
//   2. 8 个 dispatch/pass 边界（PASS_BEGIN / PASS_END）——`ffx_fsr3upscaler.cpp`
//   3. 每帧 ping-pong 绑定（BINDINGS）——`ffx_fsr3upscaler.cpp`
//   4. 每帧常量快照指针（FRAME_CONSTANTS）——`ffx_fsr3upscaler.cpp`
//   5. 内部资源创建（RESOURCE）——`ffx_fsr3upscaler.cpp`（创建循环）
//   6. 每个 GPU job 执行边界（JOB_BEGIN / JOB_END）——`ffx_vk.cpp`
//   7. 内部资源句柄查询 `ffxRglOracleResourceImage`——`ffx_vk.cpp`
//   8. 资源 usage 补 `TRANSFER_SRC`（dump 变体）——`ffx_vk.cpp`
#pragma once

#ifdef FFX_RGL_FSR_DUMP

#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include <FidelityFX/host/ffx_interface.h>

#if defined(__cplusplus)
extern "C" {
#endif

typedef enum FfxRglOracleEventKind {
    FFX_RGL_ORACLE_EVENT_PASS_BEGIN      = 0,
    FFX_RGL_ORACLE_EVENT_PASS_END        = 1,
    FFX_RGL_ORACLE_EVENT_ACTION          = 2,
    FFX_RGL_ORACLE_EVENT_BINDINGS        = 3,
    FFX_RGL_ORACLE_EVENT_FRAME_CONSTANTS = 4,
    FFX_RGL_ORACLE_EVENT_RESOURCE        = 5,
    FFX_RGL_ORACLE_EVENT_JOB_BEGIN       = 6,
    FFX_RGL_ORACLE_EVENT_JOB_END         = 7,
} FfxRglOracleEventKind;

typedef enum FfxRglOracleActionClass {
    FFX_RGL_ORACLE_ACTION_FIRST_EXECUTION_CLEAR = 0,
    FFX_RGL_ORACLE_ACTION_RESET_CLEAR           = 1,
    FFX_RGL_ORACLE_ACTION_CLEAR_RECONSTRUCTED   = 2,
    FFX_RGL_ORACLE_ACTION_CLEAR_SPD_ATOMIC      = 3,
    FFX_RGL_ORACLE_ACTION_DISCARD_ALIASABLE     = 4,
    FFX_RGL_ORACLE_ACTION_CLEAR_SPD_MIPS        = 5,
} FfxRglOracleActionClass;

typedef struct FfxRglOracleEvent {
    int32_t kind;
    int32_t passOrdinal;       ///< COMPUTE 的 pass 序号（PASS_BEGIN 起按调度序 0..7）
    int32_t actionClass;       ///< FfxRglOracleActionClass（ACTION 事件用）
    int32_t pass;              ///< FFX_FSR3UPSCALER_PASS_*（PASS 事件用）
    int32_t resourceIdentifier;///< FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_*（ACTION/RESOURCE/BINDINGS）
    int32_t internalIndex;     ///< 后端 resource slot（RESOURCE/JOB 用）
    const char* label;         ///< 静态字面量：pass 标签 / action class 名 / binding 名
    float clearValue[4];       ///< ACTION 的 clear 值（discard 恒 0）
    uint32_t dims[3];          ///< compute dispatch 维度
    int32_t srvIds[16];        ///< PASS 事件：pipeline 的 srv 绑定 resourceIdentifier（按 slot 序）
    int32_t srvCount;
    int32_t uavIds[16];        ///< PASS 事件：pipeline 的 uav 绑定 resourceIdentifier（含 SPD mip 展开）
    int32_t uavCount;
    int32_t bindingSrvId;      ///< BINDINGS 事件：本帧该槽位的 SRV 逻辑 id
    int32_t bindingUavId;      ///< BINDINGS 事件：本帧该槽位的 UAV 逻辑 id（无 = -1）
    int32_t isOddFrame;        ///< BINDINGS 事件：resourceFrameIndex & 1
    uint32_t resourceFrameIndex;///< 调度时的 resourceFrameIndex（递增前的值）
    int32_t resetAccumulation; ///< 本帧 resetAccumulation（含 firstExecution）
    float frameIndex;          ///< 本帧写入 CB 的 frameIndex
    const void* dispatch;      ///< const FfxFsr3UpscalerDispatchDescription*
    const void* constants;     ///< const Fsr3UpscalerConstants*
    size_t constantsSize;
    const void* spdConstants;  ///< const Fsr3UpscalerSpdConstants*
    size_t spdConstantsSize;
    const void* rcasConstants; ///< const Fsr3UpscalerRcasConstants*
    size_t rcasConstantsSize;
    const void* job;           ///< const FfxGpuJobDescription*（JOB 事件，回调返回后失效）
    void* commandList;         ///< VkCommandBuffer（JOB 事件）
    FfxResourceDescription resDesc;   ///< RESOURCE 事件
    const wchar_t* resourceName;      ///< RESOURCE 事件
} FfxRglOracleEvent;

typedef void (*FfxRglOracleSink)(void* user, const FfxRglOracleEvent* event);

/// 注册/清除全局观测 sink（只服务 dev 夹具；交付变体无此符号）。
FFX_API void ffxRglOracleSetSink(FfxRglOracleSink sink, void* user);
FFX_API FfxRglOracleSink ffxRglOracleGetSink(void** user);

/// 回读查询：给定后端 internalIndex，取 VkImage/格式/尺寸/mip 数与**当前追踪布局**。
/// 返回 1 = 图像资源可查；0 = 不是图像 / 索引越界。`outLayout` 是后端状态机当前布局，
/// 夹具据此在拷贝前后做合法布局转换并原样恢复（不扰后端的状态追踪）。
FFX_API int32_t ffxRglOracleResourceImage(FfxInterface* backendInterface, int32_t internalIndex,
    VkImage* outImage, VkFormat* outFormat, uint32_t* outWidth, uint32_t* outHeight,
    uint32_t* outMipCount, int32_t* outLayout, uint32_t* outUsage);

/// dev-only 能力覆盖（阶段 3 采「fp32 非 LUT」参考表用）：
/// 在 `GetDeviceCapabilitiesVK` 末尾覆盖设备能力，使 vendor 在同一 GPU 上选出指定的 shader
/// 排列（例如 waveLaneMin=16/waveLaneMax=32/fp16=0 ⟹ useLut=false、fp16=false）。
/// 参数语义：waveLaneMin/waveLaneMax 都为 0 表示不改；fp16 < 0 表示不改（>=0 覆盖
/// `fp16Supported`）。全传 (0, 0, -1) 清除覆盖。只在 `FFX_RGL_FSR_DUMP` 构建里存在。
FFX_API void ffxRglOracleSetCapabilityOverride(uint32_t waveLaneMin, uint32_t waveLaneMax,
    int32_t fp16);

#if defined(__cplusplus)
}
#endif

#endif  // FFX_RGL_FSR_DUMP
