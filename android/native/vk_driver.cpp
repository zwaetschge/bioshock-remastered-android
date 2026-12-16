// On-Demand DD-Turnip-Emu & Custom Vulkan driver loader via libadrenotools (BSD-2-Clause)
// with SELinux-safe Vulkan probe, ELF PT_LOAD page-size pre-flight, and .vk_boot_pending
// crash-guard automatic fallback to System Vulkan.
#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <unistd.h>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vulkan/vulkan.h>
#ifdef AC_ADRENOTOOLS
#include <adrenotools/driver.h>
#endif

extern "C" void dxvkAndroidSetInstanceProcAddr(PFN_vkGetInstanceProcAddr entry);

static char g_vk_summary[512] = "Vulkan driver: System (default, path=libvulkan.so)";
static char g_boot_marker_path[1400] = "";

extern "C" const char* acGetVulkanDriverSummary(void) {
    return g_vk_summary;
}

extern "C" void acMarkVulkanBootOk(void) {
    if (g_boot_marker_path[0]) {
        if (unlink(g_boot_marker_path) == 0) {
            __android_log_print(ANDROID_LOG_INFO, "BioShockRemastered", "[vulkan] boot crash-guard cleared");
        }
        g_boot_marker_path[0] = '\0';
    }
}

static void setSummary(const char* fmt, const char* a = "", const char* b = "",
                       const char* c = "", const char* d = "", const char* e = "") {
    std::snprintf(g_vk_summary, sizeof(g_vk_summary), fmt,
        a ? a : "", b ? b : "", c ? c : "", d ? d : "", e ? e : "");
    __android_log_print(ANDROID_LOG_INFO, "BioShockRemastered", "[vulkan] %s", g_vk_summary);
}

static bool probeVulkanDriverHasAdapter(void* gipaRaw, std::string* outName = nullptr,
                                        std::string* outApi = nullptr,
                                        uint32_t* outVendorId = nullptr,
                                        std::string* outDriverInfo = nullptr) {
    if (outVendorId) *outVendorId = 0;
    if (outDriverInfo) outDriverInfo->clear();
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipaRaw);
    if (!gipa) return false;
    auto createInst = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!createInst) return false;
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (createInst(&ici, nullptr, &inst) != VK_SUCCESS || !inst) {
        app.apiVersion = VK_API_VERSION_1_1;
        if (createInst(&ici, nullptr, &inst) != VK_SUCCESS || !inst) return false;
    }
    auto enumDevs = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices"));
    auto getProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
    auto getProps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(inst, "vkGetPhysicalDeviceProperties2"));
    auto destroyInst = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"));
    uint32_t count = 0;
    bool ok = enumDevs && enumDevs(inst, &count, nullptr) == VK_SUCCESS && count > 0;
    if (ok && getProps) {
        VkPhysicalDevice dev = VK_NULL_HANDLE;
        uint32_t one = 1;
        if (enumDevs(inst, &one, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE) {
            VkPhysicalDeviceProperties props{};
            getProps(dev, &props);
            if (outName) *outName = props.deviceName;
            if (outVendorId) *outVendorId = props.vendorID;
            if (outApi) {
                char vbuf[32];
                std::snprintf(vbuf, sizeof(vbuf), "%u.%u.%u",
                    VK_API_VERSION_MAJOR(props.apiVersion),
                    VK_API_VERSION_MINOR(props.apiVersion),
                    VK_API_VERSION_PATCH(props.apiVersion));
                *outApi = vbuf;
            }
            if (outDriverInfo && getProps2 && props.apiVersion >= VK_API_VERSION_1_2) {
                VkPhysicalDeviceDriverProperties dp{};
                dp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
                VkPhysicalDeviceProperties2 p2{};
                p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                p2.pNext = &dp;
                getProps2(dev, &p2);
                if (dp.driverInfo[0]) *outDriverInfo = dp.driverInfo;
                else if (dp.driverName[0]) *outDriverInfo = dp.driverName;
            }
        }
    }
    if (destroyInst) destroyInst(inst, nullptr);
    return ok;
}

static std::string queryKgslGpuModel() {
    FILE* f = std::fopen("/sys/class/kgsl/kgsl-3d0/gpu_model", "r");
    if (!f) return {};
    char buf[128]{};
    std::string out;
    if (std::fgets(buf, sizeof(buf), f)) {
        size_t len = std::strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' '))
            buf[--len] = '\0';
        out = buf;
    }
    std::fclose(f);
    return out;
}

static std::string querySystemVulkanGpu(std::string* outApi = nullptr,
                                        uint32_t* outVendorId = nullptr,
                                        std::string* outDriverInfo = nullptr) {
    if (outVendorId) *outVendorId = 0;
    void* sysVk = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!sysVk) return {};
    void* fn = dlsym(sysVk, "vkGetInstanceProcAddr");
    std::string name;
    if (fn) probeVulkanDriverHasAdapter(fn, &name, outApi, outVendorId, outDriverInfo);
    dlclose(sysVk);
    return name;
}

static bool isTurnipAutoGpu(const std::string& raw, uint32_t vendorId) {
    if (vendorId != 0 && vendorId != 0x5143) return false;
    std::string lower;
    lower.reserve(raw.size());
    for (char c : raw) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    size_t pos = lower.find("adreno");
    if (pos == std::string::npos) return false;
    pos += 6;
    while (pos < lower.size() && !std::isdigit(static_cast<unsigned char>(lower[pos]))) ++pos;
    if (pos >= lower.size()) return false;
    return lower[pos] == '6' || lower[pos] == '7' || lower[pos] == '8';
}

static bool checkElfPageAlignment(const std::string& path, long* outPageSize, uint64_t* outMinAlign) {
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) ps = 4096;
    if (outPageSize) *outPageSize = ps;
    if (outMinAlign) *outMinAlign = 0;

    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    Elf64_Ehdr eh{};
    bool ok = (std::fread(&eh, 1, sizeof(eh), f) == sizeof(eh))
        && eh.e_ident[EI_MAG0] == ELFMAG0 && eh.e_ident[EI_MAG1] == ELFMAG1
        && eh.e_ident[EI_MAG2] == ELFMAG2 && eh.e_ident[EI_MAG3] == ELFMAG3
        && eh.e_ident[EI_CLASS] == ELFCLASS64 && eh.e_ident[EI_DATA] == ELFDATA2LSB
        && eh.e_machine == EM_AARCH64 && eh.e_phentsize >= sizeof(Elf64_Phdr) && eh.e_phnum > 0;
    if (!ok) { std::fclose(f); return false; }

    uint64_t minAlign = UINT64_MAX;
    bool hasLoad = false;
    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        if (std::fseek(f, static_cast<long>(eh.e_phoff + static_cast<uint64_t>(i) * eh.e_phentsize), SEEK_SET) != 0)
            break;
        Elf64_Phdr ph{};
        if (std::fread(&ph, 1, sizeof(ph), f) != sizeof(ph)) break;
        if (ph.p_type == PT_LOAD) {
            hasLoad = true;
            if (ph.p_align < minAlign) minAlign = ph.p_align;
        }
    }
    std::fclose(f);
    if (!hasLoad) return false;
    if (outMinAlign) *outMinAlign = minAlign;
    return minAlign >= static_cast<uint64_t>(ps);
}

static void* openCustomVulkanLib(const char* tempDir, const std::string& hooks,
                                 const std::string& drvDir, const std::string& drvLib,
                                 const std::string& fullPath, std::string* outLoader) {
    void* h = nullptr;
#ifdef AC_ADRENOTOOLS
    if (!hooks.empty()) {
        h = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM,
            tempDir && *tempDir ? tempDir : nullptr, hooks.c_str(),
            drvDir.c_str(), drvLib.c_str(), nullptr, nullptr);
        if (h) { if (outLoader) *outLoader = "libadrenotools"; return h; }
    }
#else
    (void)tempDir; (void)hooks; (void)drvDir; (void)drvLib;
#endif
    /* Preload Android runtime libs with RTLD_GLOBAL for non-adrenotools ICDs (e.g. PanVK). */
    dlopen("libhardware.so", RTLD_NOW | RTLD_GLOBAL);
    dlopen("libcutils.so", RTLD_NOW | RTLD_GLOBAL);
    dlopen("libsync.so", RTLD_NOW | RTLD_GLOBAL);
    h = dlopen(fullPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (h && outLoader) *outLoader = "dlopen";
    return h;
}

static void* resolveInstanceProcAddr(void* h) {
    void* fn = dlsym(h, "vkGetInstanceProcAddr");
    if (!fn) fn = dlsym(h, "vk_icdGetInstanceProcAddr");
    return fn;
}

static void writeSmallFile(const char* path, const char* text) {
    if (!path || !*path) return;
    FILE* f = std::fopen(path, "w");
    if (f) { std::fputs(text ? text : "", f); std::fclose(f); }
}

extern "C" void acLoadCustomVulkanDriver(const char* tempDir) {
    dxvkAndroidSetInstanceProcAddr(nullptr);
    g_boot_marker_path[0] = '\0';

    Dl_info dli{};
    std::string hooks;
    if (dladdr(reinterpret_cast<const void*>(&acLoadCustomVulkanDriver), &dli) && dli.dli_fname) {
        hooks = dli.dli_fname;
        auto slash = hooks.rfind('/');
        if (slash != std::string::npos) hooks.resize(slash + 1);
        else hooks.clear();
    }

    const char* mode = std::getenv("BSR_VK_DRIVER");
    if (!mode || !*mode) mode = std::getenv("AC_VK_DRIVER");
    if (!mode || !*mode) mode = "auto";
    const char* extDir = std::getenv("BSR_VK_DRIVER_DIR");
    const char* extLib = std::getenv("BSR_VK_DRIVER_LIB");
    const char* extName = std::getenv("BSR_VK_DRIVER_NAME");
    const char* ddDir = std::getenv("BSR_VK_DD_DIR");
    const char* ddLib = std::getenv("BSR_VK_DD_LIB");
    const char* ddName = std::getenv("BSR_VK_DD_NAME");
    const char* ddDesc = std::getenv("BSR_VK_DD_DESC");
    const char* bootMarker = std::getenv("BSR_VK_BOOT_MARKER");
    const char* fallbackMarker = std::getenv("BSR_VK_FALLBACK_MARKER");

    std::string sysApi, sysDriverInfo;
    uint32_t sysVendorId = 0;
    std::string sysGpu = querySystemVulkanGpu(&sysApi, &sysVendorId, &sysDriverInfo);
    if (sysGpu.empty()) sysGpu = queryKgslGpuModel();

    if (std::strcmp(mode, "system") == 0) {
        if (bootMarker && *bootMarker) unlink(bootMarker);
        setSummary("Vulkan driver: System (selected, gpu='%s', vk=%s, info='%s')",
            sysGpu.c_str(), sysApi.c_str(), sysDriverInfo.c_str());
        return;
    }

    std::string drvDir, drvLib, label, tag;
    bool requireAdreno = false;
    if (std::strcmp(mode, "custom") == 0) {
        if (!extDir || !*extDir || !extLib || !*extLib) {
            setSummary("Vulkan driver: System fallback (custom selected, none imported; gpu='%s', vk=%s)",
                sysGpu.c_str(), sysApi.c_str());
            return;
        }
        drvDir = extDir; drvLib = extLib;
        label = (extName && *extName) ? extName : drvLib;
        tag = "custom";
    } else if (std::strcmp(mode, "turnip") == 0) {
        if (!ddDir || !*ddDir || !ddLib || !*ddLib) {
            setSummary("Vulkan driver: System fallback (DD-Turnip-Emu not downloaded yet; gpu='%s', vk=%s)",
                sysGpu.c_str(), sysApi.c_str());
            return;
        }
        drvDir = ddDir; drvLib = ddLib;
        label = (ddName && *ddName) ? ddName : "DD-Turnip-Emu";
        if (ddDesc && *ddDesc) label += std::string(" (") + ddDesc + ")";
        tag = "turnip";
        requireAdreno = true;
    } else {
        if (isTurnipAutoGpu(sysGpu, sysVendorId)) {
            if (ddDir && *ddDir && ddLib && *ddLib) {
                drvDir = ddDir; drvLib = ddLib;
                label = (ddName && *ddName) ? ddName : "DD-Turnip-Emu";
                if (ddDesc && *ddDesc) label += std::string(" (") + ddDesc + ")";
                tag = "auto";
                requireAdreno = true;
            } else {
                setSummary("Vulkan driver: System (auto, Adreno detected; download DD-Turnip-Emu in launcher; gpu='%s', vk=%s)",
                    sysGpu.c_str(), sysApi.c_str());
                return;
            }
        } else {
            setSummary("Vulkan driver: System (auto, gpu='%s', vk=%s, info='%s')",
                sysGpu.c_str(), sysApi.c_str(), sysDriverInfo.c_str());
            return;
        }
    }

    if (requireAdreno && sysVendorId != 0 && sysVendorId != 0x5143) {
        char vbuf[24];
        std::snprintf(vbuf, sizeof(vbuf), "0x%x", sysVendorId);
        setSummary("Vulkan driver: System fallback ('%s' requires Qualcomm Adreno, found gpu='%s' vendor=%s)",
            label.c_str(), sysGpu.c_str(), vbuf);
        return;
    }

    if (!drvDir.empty() && drvDir.back() != '/') drvDir += '/';
    std::string fullPath = drvDir + drvLib;
    if (access(fullPath.c_str(), R_OK) != 0) {
        setSummary("Vulkan driver: System fallback (file missing: %s)", fullPath.c_str());
        return;
    }

    if (bootMarker && *bootMarker && access(bootMarker, F_OK) == 0) {
        unlink(bootMarker);
        writeSmallFile(fallbackMarker, label.c_str());
        setSummary("Vulkan driver: System fallback (crash-guard triggered after unfinished boot with '%s'; gpu='%s', vk=%s)",
            label.c_str(), sysGpu.c_str(), sysApi.c_str());
        return;
    }

    long pageSize = 4096;
    uint64_t minAlign = 0;
    if (!checkElfPageAlignment(fullPath, &pageSize, &minAlign)) {
        char pbuf[96];
        std::snprintf(pbuf, sizeof(pbuf), "PT_LOAD p_align=0x%llx < page_size=%ld",
            static_cast<unsigned long long>(minAlign), pageSize);
        setSummary("Vulkan driver: System fallback (skipping '%s': %s; gpu='%s', vk=%s)",
            label.c_str(), pbuf, sysGpu.c_str(), sysApi.c_str());
        return;
    }

    if (bootMarker && *bootMarker) {
        std::snprintf(g_boot_marker_path, sizeof(g_boot_marker_path), "%s", bootMarker);
        writeSmallFile(g_boot_marker_path, label.c_str());
    }

    std::string loader;
    void* h = openCustomVulkanLib(tempDir, hooks, drvDir, drvLib, fullPath, &loader);
    if (h) {
        void* fn = resolveInstanceProcAddr(h);
        std::string adapterName, apiVer, drvInfo;
        if (fn && probeVulkanDriverHasAdapter(fn, &adapterName, &apiVer, nullptr, &drvInfo)) {
            dxvkAndroidSetInstanceProcAddr(reinterpret_cast<PFN_vkGetInstanceProcAddr>(fn));
            setSummary("Vulkan driver: %s [%s] (adapter='%s', vk=%s, info='%s')",
                label.c_str(), tag.c_str(),
                adapterName.empty() ? drvLib.c_str() : adapterName.c_str(),
                apiVer.c_str(),
                drvInfo.empty() ? loader.c_str() : drvInfo.c_str());
            return;
        }
        acMarkVulkanBootOk();
        setSummary("Vulkan driver: System fallback ('%s' loaded via %s but Vulkan probe failed; gpu='%s', vk=%s)",
            label.c_str(), loader.c_str(), sysGpu.c_str(), sysApi.c_str());
    } else {
        acMarkVulkanBootOk();
        setSummary("Vulkan driver: System fallback (failed to load '%s': %s; gpu='%s', vk=%s)",
            label.c_str(), dlerror() ? dlerror() : "unknown", sysGpu.c_str(), sysApi.c_str());
    }
}

extern "C" void acFrameGenBootOk(void);
extern "C" void tmMarkVulkanBootOk(void) {
    acMarkVulkanBootOk();
    acFrameGenBootOk();
}
