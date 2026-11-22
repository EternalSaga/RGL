// SpikeVk 的「建立」阶段：instance → surface → 物理设备 → 逻辑设备 → 着色器模块。
// 这一批对象与窗口尺寸无关，只活一次；随 resize 死掉的东西全在 spike_vk_frame.cpp。
#include "spike_vk_impl.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <vector>

// 构建期由 CMake 用 glslc 编译 shaders/*.glsl 后内嵌（见 CMakeLists.txt 的 SHADER 段）。
#include "spike_shaders_spv.h"

namespace spike
{

bool CreateShaderModules(VkState& I, std::string& err)
{
    auto makeModule = [&](unsigned char const* bytes, size_t n, VkShaderModule* out, char const* what) {
        // 先自检再交给驱动：曾经因为生成器把数组写成空的（sizeof==0）而崩在 VVL 内部，
        // 那种崩法看不出根因。magic / 长度在这里挡住，报错直接指向生成环节。
        if (n < 8)
        {
            err = std::format("{} 的 SPIR-V 数组长度 {} —— 生成环节坏了（不是着色器写错）", what, n);
            return false;
        }
        uint32_t magic = 0;
        std::memcpy(&magic, bytes, 4);
        if (magic != 0x07230203u)
        {
            err = std::format("{} 的 SPIR-V magic 是 {:#010x}（应为 0x07230203）", what, magic);
            return false;
        }
        if (n % 4 != 0)
        {
            err = std::format("{} 的 SPIR-V 长度不是 4 的倍数（{} 字节）", what, n);
            return false;
        }
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = n;
        ci.pCode = reinterpret_cast<uint32_t const*>(bytes); // 数组已 alignas(4)
        if (auto const r = vkCreateShaderModule(I.device, &ci, nullptr, out); r != VK_SUCCESS)
        {
            err = std::format("vkCreateShaderModule({}) 失败: {}", what, VkResultName(r));
            return false;
        }
        return true;
    };

    if (!makeModule(kTriVertSpv, sizeof(kTriVertSpv), &I.vsModule, "tri.vert"))
        return false;
    if (!makeModule(kTriFragSpv, sizeof(kTriFragSpv), &I.fsModule, "tri.frag"))
        return false;
    return true;
}

SpikeVk::SpikeVk() : m_state(std::make_unique<VkState>()) {}

SpikeVk::~SpikeVk() { Shutdown(); }

bool SpikeVk::HaveSwapchain() const { return m_state != nullptr && m_state->HasSwapchain(); }

bool SpikeVk::Init(NativeWindowInfo const& native, uint32_t scale, bool wantValidation, std::string& err)
{
    auto& I = *m_state;
    m_readings.scale = scale > 0 ? scale : 1u;

    // ---- 先问 loader：这个后端要的 surface 扩展到底存不存在（不存在就直接出声）----
    auto const instExts = InstanceExtensionNames();
    m_readings.instanceExtensions = instExts;

    std::vector<std::string> wanted{VK_KHR_SURFACE_EXTENSION_NAME};
    if (native.backend == NativeBackend::Wayland)
        wanted.push_back(VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
    else if (native.backend == NativeBackend::X11)
        wanted.push_back(VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
    else
    {
        err = "GDK 后端未识别，无法决定 surface 扩展";
        return false;
    }

    std::vector<std::string> layers;
    if (wantValidation)
    {
        layers = InstanceLayerNames();
        if (ContainsStr(layers, "VK_LAYER_KHRONOS_validation"))
        {
            m_readings.validationEnabled = true;
            m_readings.validationLayerUsed = "VK_LAYER_KHRONOS_validation";
            wanted.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        else
        {
            m_readings.validationLayerUsed = "(系统未安装 VK_LAYER_KHRONOS_validation → 本次没开 VVL)";
        }
    }
    else
    {
        m_readings.validationLayerUsed = "(--no-vvl，本次没开 VVL)";
    }

    if (auto const missing = MissingExtensions(instExts, wanted); !missing.empty())
    {
        err = std::format("loader 未暴露实例扩展: {}", missing);
        return false;
    }

    // ---- instance（messenger 挂 pNext，连建 instance 期间的消息也收）----
    auto messengerInfo = MakeMessengerInfo();

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    app.pApplicationName = "spike_wx_vulkan";

    // Vulkan 要的是 char const* const*，不是 std::string 的数组：在这里转一次。
    std::vector<char const*> extPtrs;
    extPtrs.reserve(wanted.size());
    for (auto const& e : wanted)
        extPtrs.push_back(e.c_str());

    VkInstanceCreateInfo instInfo{};
    instInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instInfo.pNext = m_readings.validationEnabled ? &messengerInfo : nullptr;
    instInfo.enabledExtensionCount = static_cast<uint32_t>(extPtrs.size());
    instInfo.ppEnabledExtensionNames = extPtrs.data();
    std::vector<char const*> layerPtrs;
    if (m_readings.validationEnabled)
    {
        layerPtrs.push_back("VK_LAYER_KHRONOS_validation");
        instInfo.enabledLayerCount = static_cast<uint32_t>(layerPtrs.size());
        instInfo.ppEnabledLayerNames = layerPtrs.data();
    }

    if (auto const r = vkCreateInstance(&instInfo, nullptr, &I.instance); r != VK_SUCCESS)
    {
        err = std::format("vkCreateInstance 失败: {}", VkResultName(r));
        return false;
    }

    auto* createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(I.instance, "vkCreateDebugUtilsMessengerEXT"));
    if (m_readings.validationEnabled)
    {
        if (!createMessenger)
        {
            Vvl().kept.push_back("E val | (no-name) | vkCreateDebugUtilsMessengerEXT 取不到，VVL 计数不可用");
            ++Vvl().errors;
        }
        else if (createMessenger(I.instance, &messengerInfo, nullptr, &I.messenger) != VK_SUCCESS)
        {
            Vvl().kept.push_back("E val | (no-name) | messenger 创建失败，VVL 计数不可用");
            ++Vvl().errors;
        }
    }

    // ---- surface ----
    if (native.backend == NativeBackend::Wayland)
    {
        if (!native.wlDisplay || !native.wlSurface)
        {
            err = std::format("Wayland 后端但句柄有空: wl_display={} wl_surface={}", native.wlDisplay,
                              native.wlSurface);
            return false;
        }
        VkWaylandSurfaceCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
        ci.display = static_cast<wl_display*>(native.wlDisplay);
        ci.surface = static_cast<wl_surface*>(native.wlSurface);
        m_readings.surfaceExtension = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
        if (auto const r = vkCreateWaylandSurfaceKHR(I.instance, &ci, nullptr, &I.surface); r != VK_SUCCESS)
        {
            err = std::format("vkCreateWaylandSurfaceKHR 失败: {}（风险提示：本 spike 的 GTK 来自 vcpkg，"
                              "libwayland 是 vcpkg 静态副本，而 ICD 用系统 libwayland-client.so.1；"
                              "跨副本传 wl_* 指针是已知雷区）",
                              VkResultName(r));
            return false;
        }
    }
    else
    {
        if (!native.xDisplay || native.xid == 0)
        {
            err = std::format("X11 后端但句柄有空: Display*={} xid={}", native.xDisplay, native.xid);
            return false;
        }
        VkXlibSurfaceCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        ci.dpy = static_cast<Display*>(native.xDisplay);
        ci.window = static_cast<Window>(native.xid);
        m_readings.surfaceExtension = VK_KHR_XLIB_SURFACE_EXTENSION_NAME;
        if (auto const r = vkCreateXlibSurfaceKHR(I.instance, &ci, nullptr, &I.surface); r != VK_SUCCESS)
        {
            err = std::format("vkCreateXlibSurfaceKHR 失败: {}", VkResultName(r));
            return false;
        }
    }

    // ---- 选物理设备：判据只有「有 graphics 队列 && 能向该 surface present && 支持 swapchain」----
    uint32_t devCount = 0;
    vkEnumeratePhysicalDevices(I.instance, &devCount, nullptr);
    std::vector<VkPhysicalDevice> devs(devCount);
    vkEnumeratePhysicalDevices(I.instance, &devCount, devs.data());

    for (auto pd : devs)
    {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(pd, &p);

        uint32_t famCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &famCount, nullptr);
        std::vector<VkQueueFamilyProperties> fams(famCount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &famCount, fams.data());

        int gfx = -1, pres = -1;
        for (uint32_t f = 0; f < famCount; ++f)
        {
            if (gfx < 0 && (fams[f].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                gfx = static_cast<int>(f);
            VkBool32 ok = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(pd, f, I.surface, &ok);
            if (pres < 0 && ok == VK_TRUE)
                pres = static_cast<int>(f);
        }
        auto const devExts = DeviceExtensionNames(pd);
        bool const hasSwap = ContainsStr(devExts, VK_KHR_SWAPCHAIN_EXTENSION_NAME);

        m_readings.candidateDevices.push_back(
            std::format("{} [{}] api={} swapchain={} gfx_qfamily={} present_qfamily={}", p.deviceName,
                        DeviceTypeName(p.deviceType), ApiVersionName(p.apiVersion), hasSwap ? "yes" : "no",
                        gfx, pres));

        if (I.physical != VK_NULL_HANDLE || gfx < 0 || pres < 0 || !hasSwap)
            continue;

        I.physical = pd;
        I.gfxFamily = static_cast<uint32_t>(gfx);
        I.presentFamily = static_cast<uint32_t>(pres);
        m_readings.deviceName = p.deviceName;
        m_readings.deviceType = DeviceTypeName(p.deviceType);
        m_readings.deviceApiVersion = ApiVersionName(p.apiVersion);
        m_readings.driverName = std::format("driverVersion={}.{}.{}", VK_API_VERSION_MAJOR(p.driverVersion),
                                            VK_API_VERSION_MINOR(p.driverVersion),
                                            VK_API_VERSION_PATCH(p.driverVersion));
    }

    if (I.physical == VK_NULL_HANDLE)
    {
        err = "没有任何物理设备同时满足 graphics + present + swapchain（候选清单见 candidateDevices）";
        return false;
    }

    // ---- 逻辑设备 ----
    float prio = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> qinfos;
    auto addQueue = [&](uint32_t fam) {
        VkDeviceQueueCreateInfo qi{};
        qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qi.queueFamilyIndex = fam;
        qi.queueCount = 1;
        qi.pQueuePriorities = &prio;
        qinfos.push_back(qi);
    };
    addQueue(I.gfxFamily);
    if (I.presentFamily != I.gfxFamily)
        addQueue(I.presentFamily);

    std::vector<char const*> enableExts{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo devInfo{};
    devInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    devInfo.queueCreateInfoCount = static_cast<uint32_t>(qinfos.size());
    devInfo.pQueueCreateInfos = qinfos.data();
    devInfo.enabledExtensionCount = static_cast<uint32_t>(enableExts.size());
    devInfo.ppEnabledExtensionNames = enableExts.data();

    if (auto const r = vkCreateDevice(I.physical, &devInfo, nullptr, &I.device); r != VK_SUCCESS)
    {
        err = std::format("vkCreateDevice 失败: {}", VkResultName(r));
        return false;
    }
    vkGetDeviceQueue(I.device, I.gfxFamily, 0, &I.gfxQueue);
    vkGetDeviceQueue(I.device, I.presentFamily, 0, &I.presentQueue);

    if (!CreateShaderModules(I, err))
        return false;

    // ---- 命令池（不随 resize 重建；帧缓冲在 frame 阶段建）----
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = I.gfxFamily;
    if (auto const r = vkCreateCommandPool(I.device, &poolInfo, nullptr, &I.cmdPool); r != VK_SUCCESS)
    {
        err = std::format("vkCreateCommandPool 失败: {}", VkResultName(r));
        return false;
    }

    // 命令缓冲 / fence / 信号量随 swapchain 一起建（数量 = image 数，见 CreateSyncObjects）。

    m_ready = true;
    return true;
}

void SpikeVk::Shutdown()
{
    if (!m_state)
        return;
    auto& I = *m_state;
    if (I.device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(I.device);

    DestroySwapchain();

    auto dev = I.device;
    auto inst = I.instance;
    if (dev != VK_NULL_HANDLE)
    {
        if (I.cmdPool) vkDestroyCommandPool(dev, I.cmdPool, nullptr);
        if (I.vsModule) vkDestroyShaderModule(dev, I.vsModule, nullptr);
        if (I.fsModule) vkDestroyShaderModule(dev, I.fsModule, nullptr);
        vkDestroyDevice(dev, nullptr);
    }
    if (inst != VK_NULL_HANDLE)
    {
        if (I.surface) vkDestroySurfaceKHR(inst, I.surface, nullptr);
        if (I.messenger)
        {
            auto* destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(inst, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroy)
                destroy(inst, I.messenger, nullptr);
        }
        vkDestroyInstance(inst, nullptr);
    }

    I = VkState{};
    m_ready = false;
}

} // namespace spike
