/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "VidExt.hpp"

#include <RMG-Core/Callback.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Kaillera.hpp>
#include <RMG-Core/Netplay.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/rmgk_gekko.hpp>
#include <RMG-Core/rmgk_matchreport.hpp>
#include <RMG-Core/VidExt.hpp>
#include <RMG-Core/Video.hpp>

#include "OnScreenDisplay.hpp"

#include <QVulkanInstance>
#include <QVulkanFunctions>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QApplication>
#include <QThread>
#include <QScreen>

#include <chrono>

#include <string>
#include <vector>

//
// Local Variables
//

static Thread::EmulationThread* l_EmuThread             = nullptr;
static UserInterface::MainWindow* l_MainWindow          = nullptr;
static UserInterface::Widget::OGLWidget** l_OGLWidget   = nullptr;
static UserInterface::Widget::VKWidget** l_VulkanWidget = nullptr;
static QThread* l_RenderThread                          = nullptr;
static bool l_OpenGLInitialized                         = false;
static bool l_OsdInitialized                            = false;
static QSurfaceFormat l_SurfaceFormat;
static m64p_render_mode l_RenderMode;

// Names the GPU the context landed on: a PC with two GPUs can use either.
static void VidExt_LogOpenGLInfo(const GLubyte* vendor, const GLubyte* renderer, const GLubyte* version)
{
    auto text = [](const GLubyte* value)
    {
        return value != nullptr ? std::string(reinterpret_cast<const char*>(value)) : std::string("unknown");
    };

    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        "OpenGL vendor: " + text(vendor) + ", renderer: " + text(renderer) + ", version: " + text(version));
    CoreMatchReportSetGraphics(text(renderer) + " (" + text(vendor) + ")", "OpenGL " + text(version));
}

static QVulkanInstance l_VulkanInstance;
static QVulkanInfoVector<QVulkanExtension> l_VulkanExtensions;
static QVector<const char*> l_VulkanExtensionList;

// The same for match reports with Vulkan. The plugin picks the GPU, so with
// more than one, all of them are listed.
static void VidExt_ReportVulkanInfo(void)
{
    QVulkanFunctions* functions = l_VulkanInstance.functions();
    uint32_t count = 0;
    functions->vkEnumeratePhysicalDevices(l_VulkanInstance.vkInstance(), &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    functions->vkEnumeratePhysicalDevices(l_VulkanInstance.vkInstance(), &count, devices.data());
    devices.resize(count);

    std::string names, drivers;
    for (const VkPhysicalDevice device : devices)
    {
        VkPhysicalDeviceProperties properties = {};
        functions->vkGetPhysicalDeviceProperties(device, &properties);
        const uint32_t version = properties.driverVersion;
        // NVIDIA packs its driver version its own way.
        const std::string driver = properties.vendorID == 0x10de
            ? std::to_string(version >> 22) + "." + std::to_string((version >> 14) & 0xff)
            : std::to_string(VK_VERSION_MAJOR(version)) + "." + std::to_string(VK_VERSION_MINOR(version)) + "." +
                std::to_string(VK_VERSION_PATCH(version));
        names += (names.empty() ? "" : " or ") + std::string(properties.deviceName);
        drivers += (drivers.empty() ? "Vulkan, " : " or ") + driver;
    }
    CoreMatchReportSetGraphics(names.empty() ? "unknown" : names, drivers.empty() ? "unknown" : drivers);
}

static void VidExt_UpdateOsdDisplaySize(void)
{
    if (l_RenderMode != M64P_RENDER_OPENGL || !l_OsdInitialized || l_OGLWidget == nullptr)
    {
        return;
    }

    QOpenGLContext* context = (*l_OGLWidget)->GetContext();
    if (context == nullptr)
    {
        return;
    }

    // The window's own size in pixels. The viewport a plugin leaves behind isn't
    // always the window: Angrylion's is the size of the N64 picture, which drew
    // the OSD tiny in the bottom left corner.
    const QSize windowSize = (*l_OGLWidget)->size() * (*l_OGLWidget)->devicePixelRatio();
    if (windowSize.width() > 0 && windowSize.height() > 0)
    {
        OnScreenDisplaySetDisplaySize(windowSize.width(), windowSize.height());
        return;
    }

    GLint viewport[4] = {};
#ifdef __APPLE__
    // Qt has no functions for a context it didn't make current itself
    // (see OGLWidget.cpp), so this calls OpenGL directly
    glGetIntegerv(GL_VIEWPORT, viewport);
#else
    QOpenGLFunctions* functions = context->functions();
    if (functions == nullptr)
    {
        return;
    }

    functions->glGetIntegerv(GL_VIEWPORT, viewport);
#endif // __APPLE__
    if (viewport[2] > 0 && viewport[3] > 0)
    {
        OnScreenDisplaySetDisplaySize(viewport[2], viewport[3]);
    }
}

// the log line alone never reaches the error dialog
static void VidExt_OglSetupFailed(const std::string& message)
{
    CoreAddCallbackMessage(CoreDebugMessageType::Error, message);
    CoreSetEmulationStartError(message);
}

// On a PC with two GPUs, the one Windows picks for RMG-K (see the GPU exports
// in main.cpp) can refuse OpenGL while the other works.
static std::string VidExt_OglContextAdvice(void)
{
#ifdef _WIN32
    return " Update your graphics driver. If this PC has two graphics cards, open Windows Settings > System > "
           "Display > Graphics, add RMG-K.exe, and try the other GPU (\"Power saving\" or \"High performance\").";
#else
    return " Update your graphics driver.";
#endif
}

//
// VidExt Functions
//

static bool VidExt_OglSetup(void)
{
    l_EmuThread->on_VidExt_SetupOGL(l_SurfaceFormat, QThread::currentThread());

    while (!(*l_OGLWidget)->isVisible())
    {
        continue;
    }

    if (!(*l_OGLWidget)->GetContext()->isValid())
    {
        if (QSurfaceFormat::defaultFormat().renderableType() == QSurfaceFormat::OpenGLES)
        {
            VidExt_OglSetupFailed("Couldn't create an OpenGL ES context." + VidExt_OglContextAdvice());
        }
        else
        {
            VidExt_OglSetupFailed("Couldn't create an OpenGL context." + VidExt_OglContextAdvice());
        }
        return false;
    }

    if (!(*l_OGLWidget)->MakeCurrent())
    {
        VidExt_OglSetupFailed("Couldn't make the OpenGL context current." + VidExt_OglContextAdvice());
        return false;
    }

#ifdef __APPLE__
    // Qt has no functions for a context it didn't make current itself
    // (see OGLWidget.cpp), so this calls OpenGL directly
    VidExt_LogOpenGLInfo(glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
#else
    {
        QOpenGLFunctions* functions = (*l_OGLWidget)->GetContext()->functions();
        VidExt_LogOpenGLInfo(functions->glGetString(GL_VENDOR), functions->glGetString(GL_RENDERER),
            functions->glGetString(GL_VERSION));
    }
#endif // __APPLE__

    // Some drivers hand back a *valid* context at a lower version than requested
    // (outdated AMD/Intel drivers, Microsoft Basic Render Driver, Remote Desktop,
    // VMs). GLideN64 needs desktop OpenGL 3.3+; on a lower context it fails later
    // with an opaque PLUGIN_FAIL, so catch it here and name the actual version.
    {
        const QSurfaceFormat actualFormat = (*l_OGLWidget)->GetContext()->format();
        if (actualFormat.renderableType() != QSurfaceFormat::OpenGLES &&
            (actualFormat.majorVersion() < 3 ||
             (actualFormat.majorVersion() == 3 && actualFormat.minorVersion() < 3)))
        {
            const QString msg = QString(
                "Your GPU/driver provides only OpenGL %1.%2, but the graphics plugin "
                "needs OpenGL 3.3 or newer. Update your graphics driver — outdated AMD/Intel "
                "drivers, Remote Desktop, and virtual machines commonly cause this.")
                .arg(actualFormat.majorVersion()).arg(actualFormat.minorVersion());
            VidExt_OglSetupFailed(msg.toStdString());
            return false;
        }
    }

    l_OpenGLInitialized = true;
    return true;
}

static m64p_error VidExt_InitWithRenderMode(m64p_render_mode RenderMode)
{
    l_RenderMode = RenderMode;
    l_RenderThread = QThread::currentThread();
    rmgk_gekko::set_pictures_timed(RenderMode == M64P_RENDER_OPENGL);

    if (RenderMode == M64P_RENDER_OPENGL)
    {
        l_SurfaceFormat = QSurfaceFormat::defaultFormat();
        l_SurfaceFormat.setOption(QSurfaceFormat::DeprecatedFunctions, 1);
        l_SurfaceFormat.setDepthBufferSize(24);
        l_SurfaceFormat.setStencilBufferSize(8);
#ifdef __APPLE__
        // macOS only offers OpenGL 3.2+ as core profile
        l_SurfaceFormat.setProfile(QSurfaceFormat::CoreProfile);
#else
        l_SurfaceFormat.setProfile(QSurfaceFormat::CompatibilityProfile);
#endif // __APPLE__
        l_SurfaceFormat.setSwapInterval(0);
        if (l_SurfaceFormat.renderableType() != QSurfaceFormat::OpenGLES)
        {
            l_SurfaceFormat.setMajorVersion(3);
            l_SurfaceFormat.setMinorVersion(3);
        }
        else
        {
            l_SurfaceFormat.setMajorVersion(2);
            l_SurfaceFormat.setMinorVersion(0);
        }
    }

    l_EmuThread->on_VidExt_Init(RenderMode == M64P_RENDER_OPENGL ? VidExtRenderMode::OpenGL : VidExtRenderMode::Vulkan);

    return M64ERR_SUCCESS;
}

static m64p_error VidExt_Init(void)
{
    return VidExt_InitWithRenderMode(M64P_RENDER_OPENGL);
}

static m64p_error VidExt_Quit(void)
{
    OnScreenDisplayShutdown();

    if (l_RenderMode == M64P_RENDER_OPENGL)
    {
        // move OpenGL context back to the GUI thread
        (*l_OGLWidget)->MoveContextToThread(QApplication::instance()->thread());
    }
    else
    {
        // remove vulkan instance from widget
        // and destroy the instance
        (*l_VulkanWidget)->setVulkanInstance(nullptr);
        if (l_VulkanInstance.isValid())
        {
            l_VulkanInstance.destroy();
        }
    }
    l_EmuThread->on_VidExt_Quit();

    l_OpenGLInitialized = false;
    l_OsdInitialized    = false;

    return M64ERR_SUCCESS;
}

static m64p_error VidExt_ListModes(m64p_2d_size *SizeArray, int *NumSizes)
{
    return M64ERR_UNSUPPORTED;
}

static m64p_error VidExt_ListRates(m64p_2d_size Size, int *NumRates, int *Rates)
{
    return M64ERR_UNSUPPORTED;
}

static m64p_error VidExt_SetMode(int Width, int Height, int BitsPerPixel, int ScreenMode, int Flags)
{
    // initialize OpenGL when render mode
    // is OpenGL and not Vulkan
    if (l_RenderMode == M64P_RENDER_OPENGL)
    {
        if (!l_OpenGLInitialized && !VidExt_OglSetup())
        {
            return M64ERR_SYSTEM_FAIL;
        }

        // try to initialize the OSD
        // when opengl 3 is used
        if (l_SurfaceFormat.majorVersion() == 3 &&
            !l_OsdInitialized)
        {
            if (!OnScreenDisplayInit())
            {
                CoreAddCallbackMessage(CoreDebugMessageType::Error, "Failed to initialize OSD");
                return M64ERR_SYSTEM_FAIL;
            }

            OnScreenDisplayLoadSettings();
            l_OsdInitialized = true;
        }
    }
    else if (!l_OsdInitialized)
    {
        // Vulkan: the plugin draws the OSD into its own frames. A plugin
        // that can't simply goes without one.
        if (OnScreenDisplayInit(true))
        {
            OnScreenDisplayLoadSettings();
            l_OsdInitialized = true;
            CorePluginsSetGfxVulkanOverlay(OnScreenDisplayGetVulkanHooks());
        }
    }

    switch (ScreenMode)
    {
        default:
        case M64VIDEO_NONE:
            return M64ERR_INPUT_INVALID;
        case M64VIDEO_WINDOWED:
            l_EmuThread->on_VidExt_SetWindowedMode(Width, Height, BitsPerPixel, Flags);
            break;
        case M64VIDEO_FULLSCREEN:
            l_EmuThread->on_VidExt_SetFullscreenMode(Width, Height, BitsPerPixel, Flags);
            break;
    }

    OnScreenDisplaySetDisplaySize(Width, Height);
    return M64ERR_SUCCESS;
}

static m64p_error VidExt_SetModeWithRate(int Width, int Height, int RefreshRate, int BitsPerPixel, int ScreenMode, int Flags)
{
    return M64ERR_UNSUPPORTED;
}

static m64p_function VidExt_GLGetProc(const char *Proc)
{
    if (l_RenderMode != M64P_RENDER_OPENGL)
    {
        return nullptr;
    }

    return (*l_OGLWidget)->GetContext()->getProcAddress(Proc);
}

static m64p_error VidExt_GLSetAttr(m64p_GLattr Attr, int Value)
{
    if (l_RenderMode != M64P_RENDER_OPENGL)
    {
        return M64ERR_INVALID_STATE;
    }

    switch (Attr)
    {
    case M64P_GL_DOUBLEBUFFER:
        if (Value == 1)
            l_SurfaceFormat.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
        else if (Value == 0)
            l_SurfaceFormat.setSwapBehavior(QSurfaceFormat::SingleBuffer);
        break;
    case M64P_GL_BUFFER_SIZE:
        break;
    case M64P_GL_DEPTH_SIZE:
        l_SurfaceFormat.setDepthBufferSize(Value);
        break;
    case M64P_GL_RED_SIZE:
        l_SurfaceFormat.setRedBufferSize(Value);
        break;
    case M64P_GL_GREEN_SIZE:
        l_SurfaceFormat.setGreenBufferSize(Value);
        break;
    case M64P_GL_BLUE_SIZE:
        l_SurfaceFormat.setBlueBufferSize(Value);
        break;
    case M64P_GL_ALPHA_SIZE:
        l_SurfaceFormat.setAlphaBufferSize(Value);
        break;
    case M64P_GL_SWAP_CONTROL: // vsync should be disabled during netplay
        l_SurfaceFormat.setSwapInterval((!CoreHasInitNetplay() && Value) ? 1 : 0);
        break;
    case M64P_GL_MULTISAMPLEBUFFERS:
        break;
    case M64P_GL_MULTISAMPLESAMPLES:
        l_SurfaceFormat.setSamples(Value);
        break;
    case M64P_GL_CONTEXT_MAJOR_VERSION:
        l_SurfaceFormat.setMajorVersion(Value);
        break;
    case M64P_GL_CONTEXT_MINOR_VERSION:
        l_SurfaceFormat.setMinorVersion(Value);
        break;
    case M64P_GL_CONTEXT_PROFILE_MASK:
        switch (Value)
        {
        case M64P_GL_CONTEXT_PROFILE_CORE:
            l_SurfaceFormat.setProfile(QSurfaceFormat::CoreProfile);
            break;
        case M64P_GL_CONTEXT_PROFILE_COMPATIBILITY:
            l_SurfaceFormat.setProfile(QSurfaceFormat::CompatibilityProfile);
            break;
        case M64P_GL_CONTEXT_PROFILE_ES:
            l_SurfaceFormat.setRenderableType(QSurfaceFormat::OpenGLES);
            break;
        }

        break;
    }

    return M64ERR_SUCCESS;
}

static m64p_error VidExt_GLGetAttr(m64p_GLattr Attr, int *pValue)
{
    if (l_RenderMode != M64P_RENDER_OPENGL)
    {
        return M64ERR_INVALID_STATE;
    }

    QSurfaceFormat::SwapBehavior SB = l_SurfaceFormat.swapBehavior();
    switch (Attr)
    {
    case M64P_GL_DOUBLEBUFFER:
        if (SB == QSurfaceFormat::SingleBuffer)
            *pValue = 0;
        else
            *pValue = 1;
        break;
    case M64P_GL_BUFFER_SIZE:
        *pValue =
            l_SurfaceFormat.alphaBufferSize() + l_SurfaceFormat.redBufferSize() + l_SurfaceFormat.greenBufferSize() + l_SurfaceFormat.blueBufferSize();
        break;
    case M64P_GL_DEPTH_SIZE:
        *pValue = l_SurfaceFormat.depthBufferSize();
        break;
    case M64P_GL_RED_SIZE:
        *pValue = l_SurfaceFormat.redBufferSize();
        break;
    case M64P_GL_GREEN_SIZE:
        *pValue = l_SurfaceFormat.greenBufferSize();
        break;
    case M64P_GL_BLUE_SIZE:
        *pValue = l_SurfaceFormat.blueBufferSize();
        break;
    case M64P_GL_ALPHA_SIZE:
        *pValue = l_SurfaceFormat.alphaBufferSize();
        break;
    case M64P_GL_SWAP_CONTROL:
        *pValue = l_SurfaceFormat.swapInterval();
        break;
    case M64P_GL_MULTISAMPLEBUFFERS:
        break;
    case M64P_GL_MULTISAMPLESAMPLES:
        *pValue = l_SurfaceFormat.samples();
        break;
    case M64P_GL_CONTEXT_MAJOR_VERSION:
        *pValue = l_SurfaceFormat.majorVersion();
        break;
    case M64P_GL_CONTEXT_MINOR_VERSION:
        *pValue = l_SurfaceFormat.minorVersion();
        break;
    case M64P_GL_CONTEXT_PROFILE_MASK:
        switch (l_SurfaceFormat.profile())
        {
        case QSurfaceFormat::CoreProfile:
            *pValue = M64P_GL_CONTEXT_PROFILE_CORE;
            break;
        case QSurfaceFormat::CompatibilityProfile:
            *pValue = M64P_GL_CONTEXT_PROFILE_COMPATIBILITY;
            break;
        case QSurfaceFormat::NoProfile:
            *pValue = M64P_GL_CONTEXT_PROFILE_COMPATIBILITY;
            break;
        }
        break;
    }
    return M64ERR_SUCCESS;
}

static m64p_error VidExt_GLSwapBuf(void)
{
    if (l_RenderMode != M64P_RENDER_OPENGL)
    {
        return M64ERR_INVALID_STATE;
    }

    if (l_RenderThread != QThread::currentThread())
    {
        return M64ERR_UNSUPPORTED;
    }

    VidExt_UpdateOsdDisplaySize();
    OnScreenDisplayRender();

    const auto swapBegin =
        std::chrono::steady_clock::now();

#ifdef __APPLE__
    // CGL swap, and the context stays current (see OGLWidget.cpp)
    (*l_OGLWidget)->SwapBuffers();

    const auto swapEnd =
        std::chrono::steady_clock::now();
#else
    (*l_OGLWidget)->GetContext()->swapBuffers(
        (*l_OGLWidget));

    const auto swapEnd =
        std::chrono::steady_clock::now();

    (*l_OGLWidget)->GetContext()->makeCurrent(
        (*l_OGLWidget));
#endif // __APPLE__

    const auto makeCurrentEnd =
        std::chrono::steady_clock::now();

    const auto swapUs =
        std::chrono::duration_cast<std::chrono::microseconds>(
            swapEnd - swapBegin).count();

    const auto makeCurrentUs =
        std::chrono::duration_cast<std::chrono::microseconds>(
            makeCurrentEnd - swapEnd).count();

    rmgk_gekko::trace_swap_duration(
        swapUs,
        makeCurrentUs,
        2);
    rmgk_gekko::pace_after_present();

    return M64ERR_SUCCESS;
}

static m64p_error VidExt_SetCaption(const char *Title)
{
    l_EmuThread->on_VidExt_SetCaption(QString(Title));
    return M64ERR_SUCCESS;
}

static m64p_error VidExt_ToggleFS(void)
{
    CoreVideoMode videoMode;

    if (!CoreGetVideoMode(videoMode))
    {
        return M64ERR_SYSTEM_FAIL;
    }

    // a plugin that draws on a thread of its own asks on the emulation thread
    if (QThread::currentThread() == l_MainWindow->thread())
    {
        l_MainWindow->on_VidExt_ToggleFS((videoMode == CoreVideoMode::Windowed));
    }
    else
    {
        l_EmuThread->on_VidExt_ToggleFS((videoMode == CoreVideoMode::Windowed));
    }

    return M64ERR_SUCCESS;
}

static m64p_error VidExt_ResizeWindow(int Width, int Height)
{
    l_EmuThread->on_VidExt_ResizeWindow(Width, Height);
    OnScreenDisplaySetDisplaySize(Width, Height);
    return M64ERR_SUCCESS;
}

static uint32_t VidExt_GLGetDefaultFramebuffer(void)
{
    if (l_RenderMode != M64P_RENDER_OPENGL)
    {
        return 0;
    }

    return (*l_OGLWidget)->GetContext()->defaultFramebufferObject();
}

static m64p_error VidExt_VK_GetSurface(void** Surface, void* Instance)
{
    if (l_RenderMode != M64P_RENDER_VULKAN)
    {
        return M64ERR_INVALID_STATE;
    }

    // we don't support receiving a null handle
    // for the VkInstance
    if ((VkInstance)Instance == VK_NULL_HANDLE)
    {
        return M64ERR_UNSUPPORTED;
    }

    bool instanceCreated = true;
    bool instanceIsNew = false;
    VkSurfaceKHR vulkanSurface = VK_NULL_HANDLE;
    auto getSurface = [&]()
    {
        // use VkInstance from plugin
        // when we don't have a VkInstance yet
        if (l_VulkanInstance.vkInstance() == VK_NULL_HANDLE)
        {
            l_VulkanInstance.setVkInstance((VkInstance)Instance);
            if (!l_VulkanInstance.create())
            {
                instanceCreated = false;
                return;
            }
            (*l_VulkanWidget)->setVulkanInstance(&l_VulkanInstance);
            instanceIsNew = true;
        }

        // attempt to retrieve vulkan surface for window
        vulkanSurface = QVulkanInstance::surfaceForWindow((*l_VulkanWidget));
    };

#ifdef __APPLE__
    // on macOS creating the surface touches the window's
    // view and layer, which is only allowed on the main thread
    if (QThread::currentThread() != (*l_VulkanWidget)->thread())
    {
        QMetaObject::invokeMethod((*l_VulkanWidget), getSurface, Qt::BlockingQueuedConnection);
    }
    else
#endif // __APPLE__
    {
        getSurface();
    }

    if (!instanceCreated)
    {
        CoreAddCallbackMessage(CoreDebugMessageType::Error, "Failed to create vulkan instance");
        return M64ERR_SYSTEM_FAIL;
    }
    if (instanceIsNew)
    {
        VidExt_ReportVulkanInfo();
    }

    if (vulkanSurface == VK_NULL_HANDLE)
    {
        CoreAddCallbackMessage(CoreDebugMessageType::Error, "Failed to retrieve vulkan surface for window");
        return M64ERR_SYSTEM_FAIL;
    }

    *Surface = (void*)vulkanSurface;
    return M64ERR_SUCCESS;
}

static m64p_error VidExt_VK_GetInstanceExtensions(const char** Extensions[], uint32_t* NumExtensions)
{
    if (l_RenderMode != M64P_RENDER_VULKAN)
    {
        return M64ERR_INVALID_STATE;
    }

    l_VulkanExtensions = l_VulkanInstance.supportedExtensions();
    l_VulkanExtensionList.clear();

    // only add surface extensions
    for (int i = 0; i < l_VulkanExtensions.size(); i++)
    {
        if ((l_VulkanExtensions[i].name.startsWith("VK_KHR_") &&
             l_VulkanExtensions[i].name.endsWith("surface"))
#ifdef __APPLE__
            // Qt creates surfaces on macOS with VK_EXT_metal_surface
            || l_VulkanExtensions[i].name == "VK_EXT_metal_surface"
#endif // __APPLE__
           )
        {
            l_VulkanExtensionList.append(l_VulkanExtensions[i].name.data());
        }
    }

    *Extensions    = l_VulkanExtensionList.data();
    *NumExtensions = l_VulkanExtensionList.size();
    return M64ERR_SUCCESS;
}

//
// Exported Functions
//

bool SetupVidExt(Thread::EmulationThread* emuThread, UserInterface::MainWindow* mainWindow, 
    UserInterface::Widget::OGLWidget** oglWidget, UserInterface::Widget::VKWidget** vulkanWidget)
{
    l_EmuThread    = emuThread;
    l_MainWindow   = mainWindow;
    l_OGLWidget    = oglWidget;
    l_VulkanWidget = vulkanWidget;

    m64p_video_extension_functions vidext_funcs;

    vidext_funcs.Functions = 17;
    vidext_funcs.VidExtFuncInit = &VidExt_Init;
    vidext_funcs.VidExtFuncInitWithRenderMode = &VidExt_InitWithRenderMode;
    vidext_funcs.VidExtFuncQuit = &VidExt_Quit;
    vidext_funcs.VidExtFuncListModes = &VidExt_ListModes;
    vidext_funcs.VidExtFuncListRates = &VidExt_ListRates;
    vidext_funcs.VidExtFuncSetMode = &VidExt_SetMode;
    vidext_funcs.VidExtFuncSetModeWithRate = &VidExt_SetModeWithRate;
    vidext_funcs.VidExtFuncGLGetProc = &VidExt_GLGetProc;
    vidext_funcs.VidExtFuncGLSetAttr = &VidExt_GLSetAttr;
    vidext_funcs.VidExtFuncGLGetAttr = &VidExt_GLGetAttr;
    vidext_funcs.VidExtFuncGLSwapBuf = &VidExt_GLSwapBuf;
    vidext_funcs.VidExtFuncSetCaption = &VidExt_SetCaption;
    vidext_funcs.VidExtFuncToggleFS = &VidExt_ToggleFS;
    vidext_funcs.VidExtFuncResizeWindow = &VidExt_ResizeWindow;
    vidext_funcs.VidExtFuncGLGetDefaultFramebuffer = &VidExt_GLGetDefaultFramebuffer;
    vidext_funcs.VidExtFuncVKGetSurface = &VidExt_VK_GetSurface;
    vidext_funcs.VidExtFuncVKGetInstanceExtensions = &VidExt_VK_GetInstanceExtensions;

    return CoreSetupVidExt(vidext_funcs);
}
