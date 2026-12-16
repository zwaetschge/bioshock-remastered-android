// Optional frame generation: one or more generated pictures between two pictures of the game.
//
// The engine is lsfg-vk (MIT), built from source by the APK build as libbsrframegen.so. Its shaders
// are not part of it: they are read at run time from the user's own copy of Lossless.dll (the paid
// "Lossless Scaling" program), which is never bundled. Without that file nothing here is loaded.
//
//   <user dir>/Lossless.dll          the user's file (BSR_FRAMEGEN_DLL=<path> overrides)
//   BSR_FRAMEGEN=2                   pictures shown per picture of the game (0 or 1 = off, default)
//   BSR_FRAMEGEN_FLOW=0.70           size of the motion search, 0.25..1.00 (smaller = faster)
//   BSR_FRAMEGEN_FAST=1              lighter variant of the shaders (default 1)
//   BSR_FRAMEGEN_BASE=0              limit of the game's own pictures per second (0 = none)
//
// lsfg-vk is a Vulkan layer and expects a desktop Vulkan loader above it. This file plays that part:
// it hands the layer its link information, gives DXVK the layer's entry points, and steps aside for
// good when the layer refuses the device. The settings go through <temp dir>/framegen/conf.toml,
// which the engine re-reads while the game runs; it writes its measured rate to stats.txt there.
#include <android/log.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vulkan/vulkan.h>

extern "C" void dxvkAndroidSetInstanceProcAddr(PFN_vkGetInstanceProcAddr entry);
extern "C" PFN_vkGetInstanceProcAddr dxvkAndroidGetInstanceProcAddr(void);

#define FGLOG(...) do { std::fprintf(stderr, "[framegen] " __VA_ARGS__); std::fputc('\n', stderr); \
    __android_log_print(ANDROID_LOG_INFO, "BioShockRemastered", "[framegen] " __VA_ARGS__); } while (0)

namespace {

// The part of vulkan/vk_layer.h that is needed (the NDK does not always ship that header).
enum LayerFunction { LINK_INFO = 0, LOADER_DATA_CALLBACK = 1 };
typedef PFN_vkVoidFunction (VKAPI_PTR* GetPhysicalDeviceProcAddr)(VkInstance, const char*);
typedef VkResult (VKAPI_PTR* SetDeviceLoaderData)(VkDevice, void*);
struct InstanceLink { InstanceLink* pNext; PFN_vkGetInstanceProcAddr gipa; GetPhysicalDeviceProcAddr gpdpa; };
struct InstanceNode {
    VkStructureType sType; const void* pNext; LayerFunction function;
    union { InstanceLink* link; void* pad[2]; } u;
};
struct DeviceLink { DeviceLink* pNext; PFN_vkGetInstanceProcAddr gipa; PFN_vkGetDeviceProcAddr gdpa; };
struct DeviceNode {
    VkStructureType sType; const void* pNext; LayerFunction function;
    union { DeviceLink* link; SetDeviceLoaderData set; void* pad[2]; } u;
};

PFN_vkGetInstanceProcAddr g_real;       // the driver (system loader or custom driver)
PFN_vkGetInstanceProcAddr g_layer;      // the engine
PFN_vkGetDeviceProcAddr g_real_device, g_layer_device;
VkInstance g_instance;
std::atomic<bool> g_off{false};         // the engine refused: straight to the driver from now on
std::string g_marker;

// What the game asked for, before the link nodes were put in front. Creation is single-threaded.
const void* g_instance_next;
const void* g_device_next;

template <class T> T sym(PFN_vkGetInstanceProcAddr gipa, VkInstance i, const char* n) {
    return reinterpret_cast<T>(gipa(i, n));
}

// ---- below the engine: what it believes is the next layer ------------------------------------
VKAPI_ATTR VkResult VKAPI_CALL below_CreateInstance(const VkInstanceCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkInstance* out) {
    VkInstanceCreateInfo ci = *info;
    ci.pNext = g_instance_next;
    // the translated compute shaders and their features belong to Vulkan 1.2; DXVK asks for 1.1
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    if (ci.pApplicationInfo) app = *ci.pApplicationInfo;
    if (app.apiVersion < VK_API_VERSION_1_2) app.apiVersion = VK_API_VERSION_1_2;
    ci.pApplicationInfo = &app;
    return sym<PFN_vkCreateInstance>(g_real, VK_NULL_HANDLE, "vkCreateInstance")(&ci, alloc, out);
}

VKAPI_ATTR VkResult VKAPI_CALL below_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkDevice* out) {
    VkDeviceCreateInfo ci = *info;
    // The engine may have put a VkPhysicalDeviceVulkan12Features in front. DXVK chains the individual
    // structures (host query reset, ...), and the two forms must not be mixed: keep the two features
    // that were meant, in their individual form.
    VkPhysicalDeviceShaderFloat16Int8Features f16{};
    VkPhysicalDeviceVulkanMemoryModelFeatures vmm{};
    f16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
    vmm.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES;
    auto* first = static_cast<const VkBaseInStructure*>(ci.pNext);
    bool extra = false;
    if (first && first->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES
            && static_cast<const void*>(first) != g_device_next) {
        auto* v12 = reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(first);
        f16.shaderFloat16 = v12->shaderFloat16;
        vmm.vulkanMemoryModel = v12->vulkanMemoryModel;
        vmm.vulkanMemoryModelDeviceScope = v12->vulkanMemoryModelDeviceScope;
        extra = true;
    }
    ci.pNext = g_device_next;
    if (extra) {
        bool has16 = false, hasvmm = false;
        for (auto* n = static_cast<const VkBaseInStructure*>(g_device_next); n; n = n->pNext) {
            has16 |= n->sType == f16.sType;
            hasvmm |= n->sType == vmm.sType;
        }
        if (!hasvmm) { vmm.pNext = const_cast<void*>(ci.pNext); ci.pNext = &vmm; }
        if (!has16) { f16.pNext = const_cast<void*>(ci.pNext); ci.pNext = &f16; }
    }
    VkResult r = sym<PFN_vkCreateDevice>(g_real, g_instance, "vkCreateDevice")(phys, &ci, alloc, out);
    FGLOG("device created: %d (fp16 %u, memory model %u)", int(r), f16.shaderFloat16, vmm.vulkanMemoryModel);
    return r;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL below_GetInstanceProcAddr(VkInstance inst, const char* name) {
    if (!std::strcmp(name, "vkCreateInstance")) return reinterpret_cast<PFN_vkVoidFunction>(below_CreateInstance);
    if (!std::strcmp(name, "vkCreateDevice")) return reinterpret_cast<PFN_vkVoidFunction>(below_CreateDevice);
    return g_real(inst, name);
}

// The driver's own entry points fill in the dispatch data of what they return.
VKAPI_ATTR VkResult VKAPI_CALL set_loader_data(VkDevice, void*) { return VK_SUCCESS; }

// ---- above the engine: what DXVK calls --------------------------------------------------------
VKAPI_ATTR VkResult VKAPI_CALL above_CreateInstance(const VkInstanceCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkInstance* out) {
    // DXVK makes one instance per DXGI factory, always with the same content, and the engine knows
    // only one: they all share the first, which lives as long as the process.
    if (g_instance) { *out = g_instance; return VK_SUCCESS; }
    if (!g_off.load()) {
        InstanceLink link{nullptr, below_GetInstanceProcAddr, nullptr};
        InstanceNode node{};
        node.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
        node.pNext = info->pNext;
        node.function = LINK_INFO;
        node.u.link = &link;
        g_instance_next = info->pNext;
        VkInstanceCreateInfo ci = *info;
        ci.pNext = &node;
        VkResult r = sym<PFN_vkCreateInstance>(g_layer, VK_NULL_HANDLE, "vkCreateInstance")(&ci, alloc, out);
        if (r == VK_SUCCESS) {
            g_instance = *out;
            g_real_device = sym<PFN_vkGetDeviceProcAddr>(g_real, g_instance, "vkGetDeviceProcAddr");
            return r;
        }
        FGLOG("instance refused (%d): frame generation off", int(r));
        g_off.store(true);
    }
    VkResult r = sym<PFN_vkCreateInstance>(g_real, VK_NULL_HANDLE, "vkCreateInstance")(info, alloc, out);
    if (r == VK_SUCCESS) {
        g_instance = *out;
        g_real_device = sym<PFN_vkGetDeviceProcAddr>(g_real, g_instance, "vkGetDeviceProcAddr");
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL above_DestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL above_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkDevice* out) {
    if (!g_off.load()) {
        DeviceLink link{nullptr, below_GetInstanceProcAddr, g_real_device};
        DeviceNode data{}, node{};
        data.sType = node.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
        data.function = LOADER_DATA_CALLBACK;
        data.u.set = set_loader_data;
        data.pNext = info->pNext;
        node.function = LINK_INFO;
        node.u.link = &link;
        node.pNext = &data;
        g_device_next = info->pNext;
        VkDeviceCreateInfo ci = *info;
        ci.pNext = &node;
        VkResult r = sym<PFN_vkCreateDevice>(g_layer, g_instance, "vkCreateDevice")(phys, &ci, alloc, out);
        if (r == VK_SUCCESS) return r;
        FGLOG("device refused (%d): frame generation off", int(r));
        g_off.store(true);
    }
    return sym<PFN_vkCreateDevice>(g_real, g_instance, "vkCreateDevice")(phys, info, alloc, out);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL above_GetDeviceProcAddr(VkDevice dev, const char* name) {
    if (!g_off.load()) return g_layer_device(dev, name);
    return g_real_device(dev, name);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL above_GetInstanceProcAddr(VkInstance inst, const char* name) {
    if (!std::strcmp(name, "vkCreateInstance")) return reinterpret_cast<PFN_vkVoidFunction>(above_CreateInstance);
    if (inst) {
        if (!std::strcmp(name, "vkCreateDevice")) return reinterpret_cast<PFN_vkVoidFunction>(above_CreateDevice);
        if (!std::strcmp(name, "vkDestroyInstance")) return reinterpret_cast<PFN_vkVoidFunction>(above_DestroyInstance);
        if (!std::strcmp(name, "vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(above_GetDeviceProcAddr);
    }
    return g_real(inst, name);
}

float env_float(const char* name, float def, float lo, float hi) {
    const char* s = std::getenv(name);
    float v = s && *s ? std::strtof(s, nullptr) : def;
    return v < lo ? lo : v > hi ? hi : v;
}

}

// Called once the log file is open and before DXVK creates its instance.
extern "C" void acLoadFrameGen(const char* userDir, const char* tempDir) {
    int mult = (int)env_float("BSR_FRAMEGEN", 0, 0, 4);
    if (mult < 2) return;
    const char* e = std::getenv("BSR_FRAMEGEN_DLL");
    std::string dll = e && *e ? e : std::string(userDir) + "/Lossless.dll";
    struct stat st{};
    char mz[2] = {0, 0};
    if (FILE* f = std::fopen(dll.c_str(), "rb")) { if (std::fread(mz, 1, 2, f) != 2) mz[0] = 0; std::fclose(f); }
    // the engine ends the process when it cannot read its shaders, so look first
    if (stat(dll.c_str(), &st) != 0 || st.st_size < (1 << 20) || mz[0] != 'M' || mz[1] != 'Z') {
        FGLOG("off: no usable Lossless.dll at %s", dll.c_str());
        return;
    }
    // a start that never reached its first picture: play without it once
    g_marker = std::string(userDir) + "/.framegen_pending";
    if (access(g_marker.c_str(), F_OK) == 0) {
        unlink(g_marker.c_str());
        g_marker.clear();
        FGLOG("off for this run: the last start with it did not finish");
        return;
    }
    if (FILE* f = std::fopen(g_marker.c_str(), "w")) std::fclose(f);

    std::string dir = std::string(tempDir) + "/framegen", conf = dir + "/conf.toml";
    mkdir(tempDir, 0700); mkdir(dir.c_str(), 0700);
    FILE* f = std::fopen(conf.c_str(), "w");
    if (!f) { FGLOG("off: cannot write %s", conf.c_str()); unlink(g_marker.c_str()); return; }
    std::fprintf(f, "version = 1\n\n[global]\ndll = \"%s\"\n\n[[game]]\nexe = \"bioshock\"\nmultiplier = %d\n"
        "flow_scale = %.2f\nperformance_mode = %s\nhdr_mode = false\nfps_limit = %d\n"
        "experimental_present_mode = \"fifo\"\n", dll.c_str(), mult,
        (double)env_float("BSR_FRAMEGEN_FLOW", 0.70f, 0.25f, 1.0f),
        env_float("BSR_FRAMEGEN_FAST", 1, 0, 1) >= 0.5f ? "true" : "false",
        (int)env_float("BSR_FRAMEGEN_BASE", 0, 0, 120));
    std::fclose(f);
    setenv("LSFG_CONFIG", conf.c_str(), 1);
    setenv("LSFG_PROCESS", "bioshock", 1);
    setenv("TMPDIR", dir.c_str(), 1);

    void* h = dlopen("libbsrframegen.so", RTLD_NOW | RTLD_LOCAL);
    if (h) {
        g_layer = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(h, "layer_vkGetInstanceProcAddr"));
        g_layer_device = reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(h, "layer_vkGetDeviceProcAddr"));
    }
    if (!g_layer || !g_layer_device) {
        FGLOG("off: engine not loaded (%s)", h ? "entry points missing" : dlerror());
        unlink(g_marker.c_str());
        return;
    }
    g_real = dxvkAndroidGetInstanceProcAddr();
    dxvkAndroidSetInstanceProcAddr(above_GetInstanceProcAddr);
    FGLOG("on: x%d, settings in %s", mult, conf.c_str());
}

// A picture was shown: the start went well.
extern "C" void acFrameGenBootOk(void) {
    if (!g_marker.empty()) { unlink(g_marker.c_str()); g_marker.clear(); }
}
