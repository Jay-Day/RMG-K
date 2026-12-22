#include "GpuSelect.hpp"

#ifdef __linux__

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <vector>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if __has_include(<drm/amdgpu_drm.h>)
#include <drm/amdgpu_drm.h>
#define GPUSELECT_HAS_AMDGPU_DRM 1
#elif __has_include(<libdrm/amdgpu_drm.h>)
#include <libdrm/amdgpu_drm.h>
#define GPUSELECT_HAS_AMDGPU_DRM 1
#endif

namespace
{

constexpr unsigned int VENDOR_AMD   = 0x1002;
constexpr unsigned int VENDOR_INTEL = 0x8086;

struct Gpu
{
    std::string  address; // PCI address, e.g. 0000:03:00.0
    unsigned int vendor = 0;
    bool         bootVga = false;
    std::string  driver;
    std::string  renderNode; // e.g. renderD128
};

std::string read_first_line(const std::filesystem::path& path)
{
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return line;
}

std::vector<Gpu> list_gpus(const std::filesystem::path& sysDrmDirectory)
{
    std::vector<Gpu> gpus;
    std::error_code error;

    for (const auto& entry : std::filesystem::directory_iterator(sysDrmDirectory, error))
    {
        // card0, card1, ... but not the connectors (card0-DP-1)
        const std::string name = entry.path().filename().string();
        if (name.size() <= 4 || name.compare(0, 4, "card") != 0 ||
            !std::all_of(name.begin() + 4, name.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }))
        {
            continue;
        }

        const std::filesystem::path device = entry.path() / "device";
        const std::filesystem::path subsystem = std::filesystem::canonical(device / "subsystem", error);
        if (error || subsystem.filename() != "pci")
        {
            continue;
        }

        Gpu gpu;
        gpu.address = std::filesystem::canonical(device, error).filename().string();
        if (error || gpu.address.size() != 12)
        {
            continue;
        }

        gpu.vendor  = static_cast<unsigned int>(std::strtoul(read_first_line(device / "vendor").c_str(), nullptr, 16));
        gpu.bootVga = read_first_line(device / "boot_vga") == "1";

        const std::filesystem::path driver = std::filesystem::canonical(device / "driver", error);
        if (error)
        { // no driver bound: nothing can render on it
            continue;
        }
        gpu.driver = driver.filename().string();

        for (const auto& node : std::filesystem::directory_iterator(device / "drm", error))
        {
            const std::string nodeName = node.path().filename().string();
            if (nodeName.compare(0, 7, "renderD") == 0)
            {
                gpu.renderNode = nodeName;
                break;
            }
        }

        // two cards can't share a PCI device, but stay safe
        if (std::none_of(gpus.begin(), gpus.end(), [&](const Gpu& other) { return other.address == gpu.address; }))
        {
            gpus.push_back(gpu);
        }
    }

    std::sort(gpus.begin(), gpus.end(), [](const Gpu& a, const Gpu& b) { return a.address < b.address; });
    return gpus;
}

// The amdgpu driver itself says whether a GPU is part of the processor.
std::optional<bool> amdgpu_is_integrated(const Gpu& gpu, const std::filesystem::path& devDriDirectory)
{
#ifdef GPUSELECT_HAS_AMDGPU_DRM
    if (gpu.renderNode.empty())
    {
        return std::nullopt;
    }

    const int fd = open((devDriDirectory / gpu.renderNode).c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
    {
        return std::nullopt;
    }

    struct drm_amdgpu_info_device deviceInfo = {};
    struct drm_amdgpu_info request = {};
    request.return_pointer = reinterpret_cast<std::uintptr_t>(&deviceInfo);
    request.return_size    = sizeof(deviceInfo);
    request.query          = AMDGPU_INFO_DEV_INFO;

    int ret;
    do
    {
        ret = ioctl(fd, DRM_IOCTL_AMDGPU_INFO, &request);
    } while (ret == -1 && (errno == EINTR || errno == EAGAIN));
    close(fd);

    if (ret != 0)
    {
        return std::nullopt;
    }
    return (deviceInfo.ids_flags & AMDGPU_IDS_FLAGS_FUSION) != 0;
#else
    (void)gpu;
    (void)devDriDirectory;
    return std::nullopt;
#endif
}

// Whether the GPU is certainly an integrated one.  "Don't know" counts as no:
// leaving a machine alone is better than moving it to the wrong GPU.
bool is_integrated(const Gpu& gpu, const std::filesystem::path& devDriDirectory)
{
    if (gpu.vendor == VENDOR_INTEL)
    { // Intel's integrated graphics always sit at 00:02.0, its cards never do
        return gpu.address.compare(4, 8, ":00:02.0") == 0;
    }

    if (gpu.vendor == VENDOR_AMD)
    {
        if (gpu.driver == "amdgpu")
        {
            return amdgpu_is_integrated(gpu, devDriDirectory).value_or(false);
        }
        if (gpu.driver == "radeon")
        { // processors old enough for this driver have their graphics on bus 0
            return gpu.address.compare(4, 4, ":00:") == 0;
        }
    }

    return false;
}

// Only drivers DRI_PRIME applies to.  NVIDIA is left out: its own driver
// needs other variables, and the open one is rarely the faster choice.
bool is_mesa_target(const Gpu& gpu)
{
    if (gpu.vendor == VENDOR_AMD)
    {
        return gpu.driver == "amdgpu" || gpu.driver == "radeon";
    }
    if (gpu.vendor == VENDOR_INTEL)
    {
        return gpu.driver == "i915" || gpu.driver == "xe";
    }
    return false;
}

} // namespace

std::string Utilities::FindDedicatedGpu(const std::string& sysDrmDirectory,
                                        const std::string& devDriDirectory)
{
    const std::vector<Gpu> gpus = list_gpus(sysDrmDirectory);
    if (gpus.size() < 2)
    {
        return {};
    }

    // the GPU the firmware started on is the one the desktop renders with
    const Gpu* defaultGpu = nullptr;
    for (const Gpu& gpu : gpus)
    {
        if (gpu.bootVga)
        {
            if (defaultGpu != nullptr)
            {
                return {};
            }
            defaultGpu = &gpu;
        }
    }
    if (defaultGpu == nullptr || !is_integrated(*defaultGpu, devDriDirectory))
    {
        return {};
    }

    // a second GPU beside an integrated default is a dedicated one, so it
    // needs no query (which would wake it up just to ask)
    for (const Gpu& gpu : gpus)
    {
        if (&gpu == defaultGpu || !is_mesa_target(gpu))
        {
            continue;
        }

        // the form Mesa has understood the longest: pci-0000_03_00_0
        std::string tag = "pci-" + gpu.address;
        std::replace(tag.begin(), tag.end(), ':', '_');
        std::replace(tag.begin(), tag.end(), '.', '_');
        return tag;
    }

    return {};
}

std::string Utilities::PreferDedicatedGpu()
{
    // the user (or the desktop's "run on dedicated GPU" entry) already chose;
    // DRI_PRIME=0 is the way to keep the integrated GPU
    for (const char* variable : { "DRI_PRIME", "__NV_PRIME_RENDER_OFFLOAD", "__GLX_VENDOR_LIBRARY_NAME",
                                  "MESA_VK_DEVICE_SELECT" })
    {
        if (std::getenv(variable) != nullptr)
        {
            return {};
        }
    }

    const std::string tag = FindDedicatedGpu("/sys/class/drm", "/dev/dri");
    if (tag.empty())
    {
        return {};
    }

    setenv("DRI_PRIME", tag.c_str(), 0);
    return "Default GPU is integrated, using the dedicated one (DRI_PRIME=" + tag +
           "); set DRI_PRIME=0 to keep the integrated GPU";
}

#else // __linux__

std::string Utilities::PreferDedicatedGpu()
{
    return {};
}

#endif // __linux__
