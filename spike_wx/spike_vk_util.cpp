// Vulkan 侧的「名字/口径」工具 + VVL 计数器。与设备/帧都无关，单独一个 TU。
#include "spike_vk_impl.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <initializer_list>

namespace spike
{

VvlCounters& Vvl()
{
    static VvlCounters c;
    return c;
}

VKAPI_ATTR VkBool32 VKAPI_CALL
DebugMessengerCb(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                 VkDebugUtilsMessageTypeFlagsEXT types,
                 VkDebugUtilsMessengerCallbackDataEXT const* data,
                 void* /*userData*/)
{
    auto& v = Vvl();
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        ++v.errors;
    else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        ++v.warnings;
    else
        ++v.infos;

    char const kind = severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? 'E'
                  : severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? 'W' : 'I';
    // 立刻打到 stderr：崩在驱动里的时候，唯一能看到的线索就是最后这几条 VVL 原文。
    std::fprintf(stderr, "VVL_%c %s | %s\n", kind, data->pMessageIdName ? data->pMessageIdName : "(noname)",
                 data->pMessage ? data->pMessage : "(nomsg)");
    std::fflush(stderr);
    if (v.kept.size() < 40)
    {
        v.kept.push_back(std::format("{} {}{} | {} | {}", kind,
                                     (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) ? "val" : "",
                                     (types & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) ? "perf" : "",
                                     data->pMessageIdName ? data->pMessageIdName : "(noname)",
                                     data->pMessage ? data->pMessage : "(nomsg)"));
    }
    return VK_FALSE; // 绝不返回 VK_TRUE：那会让被验证的调用直接失败
}

VkDebugUtilsMessengerCreateInfoEXT MakeMessengerInfo()
{
    VkDebugUtilsMessengerCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    info.pfnUserCallback = &DebugMessengerCb;
    return info;
}

bool PackPixel(VkFormat fmt, float r, float g, float b, float a, uint8_t out[4])
{
    auto byte = [](float v) {
        float const c = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        return static_cast<uint8_t>(c * 255.0f + 0.5f);
    };
    // 只有这两种 8bit 排布能做逐字节判定。其它格式（16bit / packed / sRGB 之外）
    // 一律返回 false —— 锚点必须显式标「未验到」，不许换个格式继续报「通过」。
    switch (fmt)
    {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        out[0] = byte(b); out[1] = byte(g); out[2] = byte(r); out[3] = byte(a);
        return true;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
        out[0] = byte(r); out[1] = byte(g); out[2] = byte(b); out[3] = byte(a);
        return true;
    default:
        return false;
    }
}

namespace
{
template <typename T>
std::string EnumName(std::initializer_list<std::pair<T, char const*>> table, T value)
{
    for (auto const& [v, n] : table)
        if (v == value)
            return n;
    return std::format("UNKNOWN({})", static_cast<int>(value));
}
} // namespace

std::string VkTransformName(VkSurfaceTransformFlagBitsKHR t)
{
    return EnumName<VkSurfaceTransformFlagBitsKHR>(
        {{VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, "IDENTITY"},
         {VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR, "ROTATE_90"},
         {VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR, "ROTATE_180"},
         {VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR, "ROTATE_270"},
         {VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_BIT_KHR, "H_MIRROR"},
         {VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR, "INHERIT"}},
        t);
}

std::string VkAlphaName(VkCompositeAlphaFlagBitsKHR a)
{
    return EnumName<VkCompositeAlphaFlagBitsKHR>(
        {{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, "OPAQUE"},
         {VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, "PRE_MULTIPLIED"},
         {VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, "POST_MULTIPLIED"},
         {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, "INHERIT"}},
        a);
}

std::string VkResultName(VkResult r)
{
    return EnumName<VkResult>(
        {{VK_SUCCESS, "VK_SUCCESS"}, {VK_NOT_READY, "VK_NOT_READY"}, {VK_TIMEOUT, "VK_TIMEOUT"},
         {VK_INCOMPLETE, "VK_INCOMPLETE"}, {VK_ERROR_OUT_OF_HOST_MEMORY, "VK_ERROR_OUT_OF_HOST_MEMORY"},
         {VK_ERROR_OUT_OF_DEVICE_MEMORY, "VK_ERROR_OUT_OF_DEVICE_MEMORY"},
         {VK_ERROR_INITIALIZATION_FAILED, "VK_ERROR_INITIALIZATION_FAILED"},
         {VK_ERROR_EXTENSION_NOT_PRESENT, "VK_ERROR_EXTENSION_NOT_PRESENT"},
         {VK_ERROR_FEATURE_NOT_PRESENT, "VK_ERROR_FEATURE_NOT_PRESENT"},
         {VK_ERROR_TOO_MANY_OBJECTS, "VK_ERROR_TOO_MANY_OBJECTS"},
         {VK_ERROR_FORMAT_NOT_SUPPORTED, "VK_ERROR_FORMAT_NOT_SUPPORTED"},
         {VK_ERROR_SURFACE_LOST_KHR, "VK_ERROR_SURFACE_LOST_KHR"},
         {VK_ERROR_NATIVE_WINDOW_IN_USE_KHR, "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR"},
         {VK_SUBOPTIMAL_KHR, "VK_SUBOPTIMAL_KHR"},
         {VK_ERROR_OUT_OF_DATE_KHR, "VK_ERROR_OUT_OF_DATE_KHR"},
         {VK_ERROR_INCOMPATIBLE_DISPLAY_KHR, "VK_ERROR_INCOMPATIBLE_DISPLAY_KHR"},
         {VK_ERROR_INVALID_SHADER_NV, "VK_ERROR_INVALID_SHADER_NV"}},
        r);
}

std::string VkFormatName(VkFormat f)
{
    return EnumName<VkFormat>(
        {{VK_FORMAT_UNDEFINED, "UNDEFINED"}, {VK_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM"},
         {VK_FORMAT_B8G8R8A8_SRGB, "B8G8R8A8_SRGB"}, {VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"},
         {VK_FORMAT_R8G8B8A8_SRGB, "R8G8B8A8_SRGB"}},
        f);
}

std::string VkImageLayoutName(VkImageLayout l)
{
    return EnumName<VkImageLayout>(
        {{VK_IMAGE_LAYOUT_UNDEFINED, "UNDEFINED"},
         {VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, "COLOR_ATTACHMENT_OPTIMAL"},
         {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, "TRANSFER_SRC_OPTIMAL"},
         {VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, "PRESENT_SRC_KHR"}},
        l);
}

std::string PresentModeName(VkPresentModeKHR m)
{
    return EnumName<VkPresentModeKHR>(
        {{VK_PRESENT_MODE_IMMEDIATE_KHR, "IMMEDIATE"}, {VK_PRESENT_MODE_MAILBOX_KHR, "MAILBOX"},
         {VK_PRESENT_MODE_FIFO_KHR, "FIFO"}, {VK_PRESENT_MODE_FIFO_RELAXED_KHR, "FIFO_RELAXED"}},
        m);
}

std::string DeviceTypeName(VkPhysicalDeviceType t)
{
    return EnumName<VkPhysicalDeviceType>(
        {{VK_PHYSICAL_DEVICE_TYPE_OTHER, "OTHER"}, {VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, "INTEGRATED_GPU"},
         {VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, "DISCRETE_GPU"}, {VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU, "VIRTUAL_GPU"},
         {VK_PHYSICAL_DEVICE_TYPE_CPU, "CPU"}},
        t);
}

std::string ApiVersionName(uint32_t v)
{
    return std::format("{}.{}.{}", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
}

std::vector<std::string> InstanceExtensionNames()
{
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> props(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, props.data());
    std::vector<std::string> names;
    names.reserve(n);
    for (auto const& p : props)
        names.emplace_back(p.extensionName);
    std::ranges::sort(names);
    return names;
}

std::vector<std::string> DeviceExtensionNames(VkPhysicalDevice pd)
{
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> props(n);
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, props.data());
    std::vector<std::string> names;
    names.reserve(n);
    for (auto const& p : props)
        names.emplace_back(p.extensionName);
    std::ranges::sort(names);
    return names;
}

std::vector<std::string> InstanceLayerNames()
{
    uint32_t n = 0;
    vkEnumerateInstanceLayerProperties(&n, nullptr);
    std::vector<VkLayerProperties> props(n);
    vkEnumerateInstanceLayerProperties(&n, props.data());
    std::vector<std::string> names;
    names.reserve(n);
    for (auto const& p : props)
        names.emplace_back(p.layerName);
    std::ranges::sort(names);
    return names;
}

VvlSnapshot TakeVvlSnapshot()
{
    auto const& v = Vvl();
    return VvlSnapshot{v.errors, v.warnings, v.infos, v.kept};
}

bool ContainsStr(std::vector<std::string> const& v, std::string_view s)
{
    return std::ranges::find(v, s) != v.end();
}

std::string MissingExtensions(std::vector<std::string> const& available,
                              std::vector<std::string> const& required)
{
    std::string missing;
    for (auto const& r : required)
        if (!ContainsStr(available, r))
            missing += (missing.empty() ? "" : ", ") + r;
    return missing;
}

} // namespace spike
