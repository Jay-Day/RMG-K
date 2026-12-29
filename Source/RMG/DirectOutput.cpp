/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "DirectOutput.hpp"

#include <RMG-Core/Callback.hpp>
#include <RMG-Core/Core.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Emulation.hpp>

#include <QOpenGLContext>
#include <QWindow>
#include <QEvent>

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#include <GL/glext.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

using Microsoft::WRL::ComPtr;

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

//
// Local Structs
//

namespace
{

// The window the pictures are shown in. It covers the plugin's window and leaves
// mouse and focus to it. Belongs to the GUI thread.
class OutputWindow : public QObject
{
  public:
    explicit OutputWindow(QWindow* parent) : QObject(parent), parentWindow(reinterpret_cast<HWND>(parent->winId()))
    {
        WNDCLASSW windowClass     = {};
        windowClass.lpfnWndProc   = DefWindowProcW;
        windowClass.hInstance     = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"RMG-K Direct Output";
        RegisterClassW(&windowClass);

        // goes with its parent
        this->Handle = CreateWindowExW(WS_EX_NOPARENTNOTIFY, windowClass.lpszClassName, L"", WS_CHILD | WS_DISABLED,
                                       0, 0, 1, 1, this->parentWindow, nullptr, windowClass.hInstance, nullptr);
        this->fit();
        parent->installEventFilter(this);
    }

    HWND Handle = nullptr;

  protected:
    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::Resize)
        {
            this->fit();
        }
        return false;
    }

  private:
    void fit(void)
    {
        RECT rect = {};
        GetClientRect(this->parentWindow, &rect);
        SetWindowPos(this->Handle, HWND_TOP, 0, 0, rect.right, rect.bottom, SWP_NOACTIVATE);
    }

    HWND parentWindow = nullptr;
};

// The functions that name the object they work on and don't care what is bound or
// enabled. Asking OpenGL about the plugin's state, to put it back later, isn't an
// option: every question waits for the driver's own thread, and after a few of
// them some drivers stop using one.
struct OpenGLFunctions
{
    PFNGLCREATEFRAMEBUFFERSPROC CreateFramebuffers                     = nullptr;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers                     = nullptr;
    PFNGLNAMEDFRAMEBUFFERRENDERBUFFERPROC NamedFramebufferRenderbuffer = nullptr;
    PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC CheckNamedFramebufferStatus   = nullptr;
    PFNGLBLITNAMEDFRAMEBUFFERPROC BlitNamedFramebuffer                 = nullptr;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer                           = nullptr;
    PFNGLCREATERENDERBUFFERSPROC CreateRenderbuffers                   = nullptr;
    PFNGLDELETERENDERBUFFERSPROC DeleteRenderbuffers                   = nullptr;
    PFNGLNAMEDRENDERBUFFERSTORAGEPROC NamedRenderbufferStorage         = nullptr;
    PFNGLCREATETEXTURESPROC CreateTextures                             = nullptr;
    PFNGLCLEARTEXSUBIMAGEPROC ClearTexSubImage                         = nullptr;
    PFNGLCOPYIMAGESUBDATAPROC CopyImageSubData                         = nullptr;
    PFNGLCREATEBUFFERSPROC CreateBuffers                               = nullptr;
    PFNGLDELETEBUFFERSPROC DeleteBuffers                               = nullptr;
    PFNGLNAMEDBUFFERSTORAGEPROC NamedBufferStorage                     = nullptr;
    PFNGLMAPNAMEDBUFFERRANGEPROC MapNamedBufferRange                   = nullptr;
    PFNGLCREATEQUERIESPROC CreateQueries                               = nullptr;
    PFNGLDELETEQUERIESPROC DeleteQueries                               = nullptr;
    PFNGLQUERYCOUNTERPROC QueryCounter                                 = nullptr;
    PFNGLGETQUERYBUFFEROBJECTUI64VPROC GetQueryBufferObjectui64v       = nullptr;
    PFNGLGETUNSIGNEDBYTEVEXTPROC GetUnsignedBytev                      = nullptr;
    PFNGLCREATEMEMORYOBJECTSEXTPROC CreateMemoryObjects                = nullptr;
    PFNGLDELETEMEMORYOBJECTSEXTPROC DeleteMemoryObjects                = nullptr;
    PFNGLMEMORYOBJECTPARAMETERIVEXTPROC MemoryObjectParameteriv        = nullptr;
    PFNGLIMPORTMEMORYWIN32HANDLEEXTPROC ImportMemoryWin32Handle        = nullptr;
    PFNGLTEXTURESTORAGEMEM2DEXTPROC TextureStorageMem2D                = nullptr;
};

// A picture that OpenGL and Direct3D share, on its way from the plugin's thread
// to the presenter. Only the thread that holds it touches it.
struct Slot
{
    ComPtr<ID3D11Texture2D> Picture; // bottom row first
    ComPtr<ID3D11ShaderResourceView> View;
    GLuint Memory    = 0;
    GLuint Texture   = 0;
    int StoredWidth  = 0;
    int StoredHeight = 0;
    int Width        = 0; // of the part in use
    int Height       = 0;
    uint32_t Number  = 0;
    bool Test        = false; // a test picture, not to be shown
};

enum class PresenterState
{
    Starting,
    Testing, // no picture has been shown yet
    Showing,
    Failed
};

constexpr int NewPicture    = 4;
constexpr int StampCount    = 8;
constexpr int TrialPictures = 10;
constexpr DWORD TrialIdleMs = 500;

struct Presenter
{
    std::thread Thread;
    HWND Window       = nullptr;
    LUID Adapter      = {};
    bool VerticalSync = false;
    ComPtr<ID3D11Device> Device;    // the presenter's, valid once State is Testing

    Slot Slots[3];
    int WriteSlot = 0;              // the plugin's thread holds this one
    std::atomic<int> Mailbox = 1;   // the slot in between, with NewPicture when it's unseen
    HANDLE Wake     = nullptr;      // a new picture, or Stop
    HANDLE Progress = nullptr;      // Drawing, Shown or State has changed

    // The graphics chip writes the time here when it has finished a picture, 0
    // means not yet. Waiting for a fence would take a second OpenGL context that
    // shares objects with the plugin's, and with one of those some drivers stop
    // using a thread of their own, which costs the plugin's thread a lot of time.
    GLuint StampBuffer = 0;
    GLuint StampQueries[StampCount] = {};
    volatile uint64_t* Stamps       = nullptr;
    bool HasStamps                  = true; // false: the plugin's thread waits for each picture itself

    std::atomic<bool> Stop            = false;
    std::atomic<PresenterState> State = PresenterState::Starting;
    std::string Error;                         // valid once State is Failed
    std::atomic<uint32_t> Handed      = 0;     // the newest picture of the plugin's thread
    std::atomic<uint32_t> Drawing     = 0;     // the picture the graphics chip has to finish first, or 0
    std::atomic<uint32_t> Shown       = 0;     // the newest picture that was shown, or compared
    std::atomic<int> CompositionMode  = -1;

    // The plugin's thread
    uint32_t TestNumber = 0; // the newest test picture
    int TestedWidth     = 0;
    int TestedHeight    = 0;
};

} // namespace

//
// Local Variables
//

static OpenGLFunctions l_GL;
static OutputWindow* l_Window              = nullptr;
static HWND l_PluginWindow                 = nullptr;
static Presenter* l_Presenter              = nullptr;
static GLuint l_Framebuffer                = 0;
static GLuint l_Color                      = 0;
static GLuint l_Depth                      = 0;
static int l_Width                         = 0;
static int l_Height                        = 0;
static bool l_VerticalSync                 = false;
static bool l_FirstPicture                 = false;
static std::atomic<uint32_t> l_GivenOut    = 0; // the framebuffer the plugin gets when it asks
static std::atomic<bool> l_PluginAsked     = false;
static bool l_LoggedStart                  = false;
static int l_LoggedMode                    = -1;
static int l_LoggedModes                   = 0;
static std::mutex l_TrialMutex;
static HANDLE l_TrialFile                  = INVALID_HANDLE_VALUE; // guarded by l_TrialMutex
static std::atomic<bool> l_PluginBusy      = false; // the plugin's thread is in here, and maybe in the driver
static uint32_t l_TrialEnd                 = 0; // the trial ends once this picture was shown

//
// Local Functions
//

static bool load_functions(void)
{
    bool found = true;
    const auto load = [&found](auto& function, const char* name)
    {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
            reinterpret_cast<void*>(wglGetProcAddress(name)));
        found = found && function != nullptr;
    };

    load(l_GL.CreateFramebuffers, "glCreateFramebuffers");
    load(l_GL.DeleteFramebuffers, "glDeleteFramebuffers");
    load(l_GL.NamedFramebufferRenderbuffer, "glNamedFramebufferRenderbuffer");
    load(l_GL.CheckNamedFramebufferStatus, "glCheckNamedFramebufferStatus");
    load(l_GL.BlitNamedFramebuffer, "glBlitNamedFramebuffer");
    load(l_GL.BindFramebuffer, "glBindFramebuffer");
    load(l_GL.CreateRenderbuffers, "glCreateRenderbuffers");
    load(l_GL.DeleteRenderbuffers, "glDeleteRenderbuffers");
    load(l_GL.NamedRenderbufferStorage, "glNamedRenderbufferStorage");
    load(l_GL.CreateTextures, "glCreateTextures");
    load(l_GL.ClearTexSubImage, "glClearTexSubImage");
    load(l_GL.CopyImageSubData, "glCopyImageSubData");
    load(l_GL.CreateBuffers, "glCreateBuffers");
    load(l_GL.DeleteBuffers, "glDeleteBuffers");
    load(l_GL.NamedBufferStorage, "glNamedBufferStorage");
    load(l_GL.MapNamedBufferRange, "glMapNamedBufferRange");
    load(l_GL.CreateQueries, "glCreateQueries");
    load(l_GL.DeleteQueries, "glDeleteQueries");
    load(l_GL.QueryCounter, "glQueryCounter");
    load(l_GL.GetQueryBufferObjectui64v, "glGetQueryBufferObjectui64v");
    load(l_GL.GetUnsignedBytev, "glGetUnsignedBytevEXT");
    load(l_GL.CreateMemoryObjects, "glCreateMemoryObjectsEXT");
    load(l_GL.DeleteMemoryObjects, "glDeleteMemoryObjectsEXT");
    load(l_GL.MemoryObjectParameteriv, "glMemoryObjectParameterivEXT");
    load(l_GL.ImportMemoryWin32Handle, "glImportMemoryWin32HandleEXT");
    load(l_GL.TextureStorageMem2D, "glTextureStorageMem2DEXT");

    // some drivers have the functions without supporting them
    const QOpenGLContext* context = QOpenGLContext::currentContext();
    for (const char* extension : { "GL_EXT_memory_object", "GL_EXT_memory_object_win32", "GL_ARB_direct_state_access",
                                   "GL_ARB_copy_image", "GL_ARB_clear_texture", "GL_ARB_buffer_storage",
                                   "GL_ARB_query_buffer_object" })
    {
        found = found && context->hasExtension(extension);
    }
    return found;
}

static void get_window_size(int& width, int& height)
{
    RECT rect = {};
    GetClientRect(l_PluginWindow, &rect);
    // a minimized window has none, the last size stays
    if (rect.right > 0 && rect.bottom > 0)
    {
        width  = rect.right;
        height = rect.bottom;
    }
}

static void set_framebuffer_size(int width, int height)
{
    l_GL.NamedRenderbufferStorage(l_Color, GL_RGBA8, width, height);
    l_GL.NamedRenderbufferStorage(l_Depth, GL_DEPTH24_STENCIL8, width, height);
    l_Width  = width;
    l_Height = height;
}

static void clear_errors(void)
{
    for (int i = 0; i < 100 && glGetError() != GL_NO_ERROR; i++) {}
}

static void log_message(CoreDebugMessageType type, const std::string& message)
{
    CoreAddCallbackMessage(type, "Low-latency display: " + message);
}

// A graphics driver can crash or hang over what it has to do here. So a file lies in
// the cache folder while it does something for the first time, and while everything
// is taken down. If it's still there when RMG-K starts, it didn't get past that.
// A viewer window writes no files, and the main window would take the blame for it.
static std::filesystem::path get_trial_file(void)
{
    return CoreGetUserCacheDirectory() / "low-latency-display.trial";
}

static void start_trial(void)
{
    const std::lock_guard<std::mutex> lock(l_TrialMutex);
    if (l_TrialFile == INVALID_HANDLE_VALUE && !CoreUserFilesReadOnly())
    {
        l_TrialFile = CreateFileW(get_trial_file().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    }
}

static void close_trial_file(void)
{
    if (l_TrialFile != INVALID_HANDLE_VALUE)
    {
        CloseHandle(l_TrialFile);
        DeleteFileW(get_trial_file().c_str());
        l_TrialFile = INVALID_HANDLE_VALUE;
    }
}

static void end_trial(void)
{
    const std::lock_guard<std::mutex> lock(l_TrialMutex);
    close_trial_file();
}

// For the presenter, when no picture came for a while: the game is paused or loads
// something. If the graphics chip has finished everything it was given, the driver
// got past it, and whatever happens now has nothing to do with this.
static void end_idle_trial(const Presenter& presenter)
{
    const std::lock_guard<std::mutex> lock(l_TrialMutex);
    if (!l_PluginBusy && presenter.Handed == presenter.Shown)
    {
        close_trial_file();
    }
}

// While the plugin's thread is in one of the exported functions
struct PluginCall
{
    PluginCall(void) { l_PluginBusy = true; }
    ~PluginCall(void) { l_PluginBusy = false; }
};

// The test picture has a colour of its own in every tile
constexpr int TileSize = 64;

static void get_test_color(int column, int row, uint8_t* color)
{
    color[0] = static_cast<uint8_t>(17 + column * 37);
    color[1] = static_cast<uint8_t>(80 + row * 53);
    color[2] = static_cast<uint8_t>(200 - column * 11 - row * 7);
}

// Draws a picture as it is, only the other way up
static const char l_Shaders[] = R"(
    Texture2D<float4> picture : register(t0);
    cbuffer Constants : register(b0) { int lastRow; };

    float4 vertex_main(uint id : SV_VertexID) : SV_Position
    {
        return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0);
    }

    float4 pixel_main(float4 position : SV_Position) : SV_Target
    {
        return picture.Load(int3(position.x, lastRow - int(position.y), 0));
    }
)";

// The Direct3D side of the presenter. Everything here belongs to its thread.
class SwapChain
{
  public:
    // The error is empty when it worked
    std::string Create(HWND window, const LUID& adapterLuid, bool verticalSync)
    {
        this->window       = window;
        this->verticalSync = verticalSync;

        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumAdapterByLuid(adapterLuid, IID_PPV_ARGS(&adapter))))
        {
            return "no Direct3D device for the graphics chip that OpenGL uses";
        }

        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &this->device, nullptr, &this->context)))
        {
            return "couldn't create a Direct3D 11 device";
        }

        const D3D11_QUERY_DESC queryDesc     = { D3D11_QUERY_EVENT, 0 };
        const D3D11_BUFFER_DESC constantDesc = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        ComPtr<ID3DBlob> vertexCode;
        ComPtr<ID3DBlob> pixelCode;
        if (FAILED(this->device->CreateQuery(&queryDesc, &this->drawn)) ||
            FAILED(this->device->CreateBuffer(&constantDesc, nullptr, &this->constants)) ||
            FAILED(D3DCompile(l_Shaders, sizeof(l_Shaders) - 1, nullptr, nullptr, nullptr, "vertex_main", "vs_4_0", 0, 0,
                              &vertexCode, nullptr)) ||
            FAILED(D3DCompile(l_Shaders, sizeof(l_Shaders) - 1, nullptr, nullptr, nullptr, "pixel_main", "ps_4_0", 0, 0,
                              &pixelCode, nullptr)) ||
            FAILED(this->device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr,
                                                    &this->vertexShader)) ||
            FAILED(this->device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr,
                                                   &this->pixelShader)))
        {
            return "couldn't create the Direct3D shaders";
        }
        this->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        this->context->VSSetShader(this->vertexShader.Get(), nullptr, 0);
        this->context->PSSetShader(this->pixelShader.Get(), nullptr, 0);
        this->context->PSSetConstantBuffers(0, 1, this->constants.GetAddressOf());

        // Without vertical sync a new picture replaces a waiting one. With it,
        // no more than one may wait.
        ComPtr<IDXGIDevice1> dxgiDevice;
        if (verticalSync && SUCCEEDED(this->device.As(&dxgiDevice)))
        {
            dxgiDevice->SetMaximumFrameLatency(1);
        }

        ComPtr<IDXGIFactory5> factory5;
        BOOL tearing = FALSE;
        if (SUCCEEDED(factory.As(&factory5)) &&
            SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) &&
            tearing)
        {
            this->flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        }

        DXGI_SWAP_CHAIN_DESC1 desc = {};
        desc.Width                 = 16;
        desc.Height                = 16;
        desc.Format                = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count      = 1;
        desc.BufferUsage           = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount           = 3;
        desc.Scaling               = DXGI_SCALING_STRETCH;
        desc.SwapEffect            = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode             = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags                 = this->flags;
        if (FAILED(factory->CreateSwapChainForHwnd(this->device.Get(), window, &desc, nullptr, nullptr, &this->swapChain)))
        {
            return "couldn't create a swap chain";
        }
        factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        this->swapChain.As(&this->media);
        return "";
    }

    ~SwapChain(void)
    {
        // Direct3D keeps what is released until the next flush
        this->backBuffer.Reset();
        this->media.Reset();
        this->swapChain.Reset();
        if (this->context != nullptr)
        {
            this->context->ClearState();
            this->context->Flush();
        }
    }

    ID3D11Device* GetDevice(void)
    {
        return this->device.Get();
    }

    bool Show(const Slot& slot)
    {
        if (slot.Width != this->width || slot.Height != this->height)
        {
            this->backBuffer.Reset();
            ComPtr<ID3D11Texture2D> buffer;
            if (FAILED(this->swapChain->ResizeBuffers(0, slot.Width, slot.Height, DXGI_FORMAT_UNKNOWN, this->flags)) ||
                FAILED(this->swapChain->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
                FAILED(this->device->CreateRenderTargetView(buffer.Get(), nullptr, &this->backBuffer)))
            {
                return false;
            }
            this->width  = slot.Width;
            this->height = slot.Height;
            this->fitWindow();

            const D3D11_VIEWPORT viewport = { 0.0f, 0.0f, static_cast<FLOAT>(slot.Width), static_cast<FLOAT>(slot.Height), 0.0f, 1.0f };
            const int lastRow[4]          = { slot.Height - 1 };
            this->context->RSSetViewports(1, &viewport);
            this->context->UpdateSubresource(this->constants.Get(), 0, nullptr, lastRow, 0, 0);
        }

        ID3D11ShaderResourceView* noPicture = nullptr;
        this->context->OMSetRenderTargets(1, this->backBuffer.GetAddressOf(), nullptr);
        this->context->PSSetShaderResources(0, 1, slot.View.GetAddressOf());
        this->context->Draw(3, 0);
        this->context->PSSetShaderResources(0, 1, &noPicture);
        this->context->End(this->drawn.Get());

        // A window never tears, a desktop screen in fullscreen does without vertical sync, as with SwapBuffers
        const bool tearing = !this->verticalSync && this->flags != 0 && this->coversScreen();
        return SUCCEEDED(this->swapChain->Present(this->verticalSync ? 1 : 0, tearing ? DXGI_PRESENT_ALLOW_TEARING : 0));
    }

    // Whether the graphics chip is done with the slot that was shown last
    bool HasDrawn(void)
    {
        return this->context->GetData(this->drawn.Get(), nullptr, 0, 0) != S_FALSE;
    }

    // Better to find out with this than by a wrong picture
    bool IsTestPicture(const Slot& slot)
    {
        D3D11_TEXTURE2D_DESC desc = {};
        slot.Picture->GetDesc(&desc);
        desc.Usage          = D3D11_USAGE_STAGING;
        desc.BindFlags      = 0;
        desc.MiscFlags      = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> copy;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(this->device->CreateTexture2D(&desc, nullptr, &copy)))
        {
            return false;
        }
        this->context->CopyResource(copy.Get(), slot.Picture.Get());
        if (FAILED(this->context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            return false;
        }

        bool same = true;
        for (int y = 0; y < slot.StoredHeight && same; y++)
        {
            const auto* pixel = static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
            for (int x = 0; x < slot.StoredWidth && same; x++, pixel += 4)
            {
                uint8_t color[3];
                get_test_color(x / TileSize, y / TileSize, color);
                same = std::abs(pixel[0] - color[0]) <= 2 && std::abs(pixel[1] - color[1]) <= 2 &&
                       std::abs(pixel[2] - color[2]) <= 2;
            }
        }
        this->context->Unmap(copy.Get(), 0);
        return same;
    }

    // How Windows shows the pictures, -1 when it doesn't say
    int GetCompositionMode(void)
    {
        DXGI_FRAME_STATISTICS_MEDIA statistics = {};
        if (this->media == nullptr || FAILED(this->media->GetFrameStatisticsMedia(&statistics)))
        {
            return -1;
        }
        return statistics.CompositionMode;
    }

  private:
    bool coversScreen(void)
    {
        RECT rect = {};
        MONITORINFO monitor = {};
        monitor.cbSize = sizeof(monitor);
        return GetWindowRect(this->window, &rect) &&
               GetMonitorInfoW(MonitorFromWindow(this->window, MONITOR_DEFAULTTONEAREST), &monitor) &&
               EqualRect(&rect, &monitor.rcMonitor);
    }

    // The window follows Qt's resize events, but Qt doesn't send one for every new
    // size, for example when only the scale of the screen changes.
    void fitWindow(void)
    {
        RECT outer = {};
        RECT inner = {};
        GetClientRect(GetParent(this->window), &outer);
        GetClientRect(this->window, &inner);
        if (outer.right > 0 && outer.bottom > 0 && !EqualRect(&outer, &inner))
        {
            SetWindowPos(this->window, nullptr, 0, 0, outer.right, outer.bottom,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
    }

    HWND window       = nullptr;
    bool verticalSync = false;
    UINT flags        = 0;
    int width         = 0;
    int height        = 0;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vertexShader;
    ComPtr<ID3D11PixelShader> pixelShader;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Query> drawn;
    ComPtr<ID3D11RenderTargetView> backBuffer;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<IDXGISwapChainMedia> media;
};

// Sleeps for a quarter of a millisecond where Windows can, for one or two where it can't
class ShortSleep
{
  public:
    ShortSleep(void)
    {
        this->timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }

    ~ShortSleep(void)
    {
        if (this->timer != nullptr)
        {
            CloseHandle(this->timer);
        }
    }

    void operator()(void)
    {
        LARGE_INTEGER due = {};
        due.QuadPart = -2500;
        if (this->timer != nullptr && SetWaitableTimer(this->timer, &due, 0, nullptr, nullptr, FALSE))
        {
            WaitForSingleObject(this->timer, 10);
        }
        else
        {
            Sleep(1);
        }
    }

  private:
    HANDLE timer = nullptr;
};

static std::string present_pictures(Presenter& presenter)
{
    SwapChain swapChain;
    std::string error = swapChain.Create(presenter.Window, presenter.Adapter, presenter.VerticalSync);
    if (!error.empty())
    {
        return error;
    }
    presenter.Device = swapChain.GetDevice();
    presenter.State  = PresenterState::Testing;

    ShortSleep shortSleep;
    int slotIndex  = 2;
    int mode       = -1;
    int modeCount  = 0;
    int shownCount = 0;
    while (true)
    {
        if (WaitForSingleObject(presenter.Wake, TrialIdleMs) == WAIT_TIMEOUT)
        {
            end_idle_trial(presenter);
            continue;
        }
        if (presenter.Stop)
        {
            return "";
        }
        if ((presenter.Mailbox & NewPicture) == 0)
        {
            continue;
        }

        // the plugin's thread may draw into the slot as soon as it's given back
        while (shownCount > 0 && !swapChain.HasDrawn() && !presenter.Stop)
        {
            shortSleep();
        }
        slotIndex        = presenter.Mailbox.exchange(slotIndex) & ~NewPicture;
        const Slot& slot = presenter.Slots[slotIndex];

        presenter.Drawing = slot.Number;
        const ULONGLONG start = GetTickCount64();
        while (presenter.Stamps[slot.Number % StampCount] == 0 && !presenter.Stop)
        {
            if (GetTickCount64() - start > 5000)
            {
                return "the graphics driver doesn't say when a picture is finished";
            }
            shortSleep();
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        presenter.Drawing = 0;
        SetEvent(presenter.Progress);

        if (slot.Test)
        {
            if (!presenter.Stop && !swapChain.IsTestPicture(slot))
            {
                return "a picture shared by OpenGL and Direct3D comes out wrong";
            }
            presenter.Shown = slot.Number;
            SetEvent(presenter.Progress);
            continue;
        }

        if (!swapChain.Show(slot))
        {
            return "the graphics driver stopped showing pictures";
        }
        presenter.Shown = slot.Number;
        SetEvent(presenter.Progress);

        // The window appears with the first picture in it. Until it has shown
        // one, the plugin's thread keeps on using its own.
        shownCount++;
        if (shownCount == 1)
        {
            ShowWindowAsync(presenter.Window, SW_SHOWNA);
        }
        else if (presenter.State == PresenterState::Testing && IsWindowVisible(presenter.Window))
        {
            presenter.State = PresenterState::Showing;
        }

        const int newMode = swapChain.GetCompositionMode();
        modeCount = newMode == mode ? modeCount + 1 : 0;
        mode      = newMode;
        if (modeCount == 30)
        {
            presenter.CompositionMode = mode;
        }
    }
}

static void presenter_main(Presenter* presenter)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    presenter->Error = present_pictures(*presenter);
    if (!presenter->Error.empty())
    {
        presenter->State = PresenterState::Failed;
        SetEvent(presenter->Progress);
    }
}

// With other sizes the drivers may not agree on how the rows lie in memory, or on
// how much of it a picture takes.
static int get_stored_width(int width)
{
    return (width + 255) & ~255;
}

static int get_stored_height(int height)
{
    return (height + 127) & ~127;
}

static void delete_picture(Slot& slot)
{
    glDeleteTextures(1, &slot.Texture);
    l_GL.DeleteMemoryObjects(1, &slot.Memory);
    slot = Slot();
}

// Makes a picture both can use, big enough for the given size.
static bool create_picture(Slot& slot, ID3D11Device* device, int width, int height)
{
    delete_picture(slot);

    width  = get_stored_width(width);
    height = get_stored_height(height);

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width            = width;
    desc.Height           = height;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags        = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    ComPtr<IDXGIResource1> resource;
    HANDLE handle = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &slot.Picture)) || FAILED(slot.Picture.As(&resource)) ||
        FAILED(device->CreateShaderResourceView(slot.Picture.Get(), nullptr, &slot.View)) ||
        FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)))
    {
        return false;
    }

    // Direct3D doesn't say how much memory the picture has. A driver that needs more
    // than its pixels takes the second size.
    // Intel's driver doesn't know the first type, but takes the same memory as the second.
    const GLuint64 size = static_cast<GLuint64>(width) * height * 4;
    bool shared = false;
    for (const GLenum type : { GL_HANDLE_TYPE_D3D11_IMAGE_EXT, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT })
    {
        for (const GLuint64 bytes : { size, size * 2 })
        {
            if (shared)
            {
                break;
            }
            clear_errors();
            const GLint dedicated = GL_TRUE;
            l_GL.CreateMemoryObjects(1, &slot.Memory);
            l_GL.MemoryObjectParameteriv(slot.Memory, GL_DEDICATED_MEMORY_OBJECT_EXT, &dedicated);
            l_GL.ImportMemoryWin32Handle(slot.Memory, bytes, type, handle);
            // AMD's driver answers glGetError before its own thread has done the import.
            // The handle is closed below, and the driver crashed over an import that
            // came after that.
            glFinish();
            // Intel's driver crashes over a texture whose memory couldn't be imported
            if (glGetError() == GL_NO_ERROR)
            {
                l_GL.CreateTextures(GL_TEXTURE_2D, 1, &slot.Texture);
                l_GL.TextureStorageMem2D(slot.Texture, 1, GL_RGBA8, width, height, slot.Memory, 0);
                glFinish();
                shared = glGetError() == GL_NO_ERROR;
            }
            if (!shared)
            {
                glDeleteTextures(1, &slot.Texture);
                l_GL.DeleteMemoryObjects(1, &slot.Memory);
                slot.Texture = 0;
                slot.Memory  = 0;
            }
        }
    }
    CloseHandle(handle);
    clear_errors();

    slot.StoredWidth  = width;
    slot.StoredHeight = height;
    return shared;
}

static void draw_test_picture(const Slot& slot)
{
    for (int y = 0; y < slot.StoredHeight; y += TileSize)
    {
        for (int x = 0; x < slot.StoredWidth; x += TileSize)
        {
            uint8_t color[4] = { 0, 0, 0, 255 };
            get_test_color(x / TileSize, y / TileSize, color);
            l_GL.ClearTexSubImage(slot.Texture, 0, x, y, 0, TileSize, TileSize, 1, GL_RGBA, GL_UNSIGNED_BYTE, color);
        }
    }
}

static bool create_stamps(Presenter& presenter)
{
    clear_errors();
    const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    uint64_t stamps[StampCount];
    std::fill(std::begin(stamps), std::end(stamps), 1);
    l_GL.CreateBuffers(1, &presenter.StampBuffer);
    l_GL.NamedBufferStorage(presenter.StampBuffer, sizeof(stamps), stamps, flags);
    presenter.Stamps = static_cast<uint64_t*>(l_GL.MapNamedBufferRange(presenter.StampBuffer, 0, sizeof(stamps), flags));
    l_GL.CreateQueries(GL_TIMESTAMP, StampCount, presenter.StampQueries);
    if (glGetError() != GL_NO_ERROR || presenter.Stamps == nullptr)
    {
        return false;
    }

    // Not every driver writes the stamps: AMD's (25.9.1) never does. So one is tried
    // here, with everything finished before the driver is asked for it and after.
    // Without stamps the plugin's thread waits for each picture itself.
    presenter.Stamps[0] = 0;
    l_GL.QueryCounter(presenter.StampQueries[0], GL_TIMESTAMP);
    glFinish();
    l_GL.GetQueryBufferObjectui64v(presenter.StampQueries[0], presenter.StampBuffer, GL_QUERY_RESULT, 0);
    glFinish();
    for (int i = 0; i < 100 && presenter.Stamps[0] == 0; i++)
    {
        Sleep(1);
    }
    presenter.HasStamps = presenter.Stamps[0] != 0;
    presenter.Stamps[0] = 1;
    clear_errors();
    return true;
}

static void stop_presenter(void)
{
    start_trial();
    l_Presenter->Stop = true;
    SetEvent(l_Presenter->Wake);
    if (l_Presenter->Thread.joinable())
    {
        l_Presenter->Thread.join();
    }
    ShowWindowAsync(l_Presenter->Window, SW_HIDE);

    for (Slot& slot : l_Presenter->Slots)
    {
        delete_picture(slot);
    }
    l_GL.DeleteQueries(StampCount, l_Presenter->StampQueries);
    l_GL.DeleteBuffers(1, &l_Presenter->StampBuffer);
    CloseHandle(l_Presenter->Wake);
    CloseHandle(l_Presenter->Progress);
    delete l_Presenter;
    l_Presenter = nullptr;
    end_trial();
}

static void start_presenter(void)
{
    start_trial();
    l_TrialEnd                = TrialPictures;
    l_Presenter               = new Presenter;
    l_Presenter->Window       = l_Window->Handle;
    l_Presenter->VerticalSync = l_VerticalSync;
    l_Presenter->Wake         = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    l_Presenter->Progress     = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    l_GL.GetUnsignedBytev(GL_DEVICE_LUID_EXT, reinterpret_cast<GLubyte*>(&l_Presenter->Adapter));
    if (!create_stamps(*l_Presenter))
    {
        log_message(CoreDebugMessageType::Info, "off, the graphics driver can't say when a picture is finished");
        stop_presenter();
        return;
    }
    if (!l_Presenter->HasStamps)
    {
        log_message(CoreDebugMessageType::Info, "the graphics driver writes no time stamps, the game waits for each picture instead");
    }
    l_Presenter->Thread = std::thread(presenter_main, l_Presenter);
}

// Hands the picture to the presenter, which drops all but the newest.
static bool hand_over_picture(void)
{
    Presenter& presenter = *l_Presenter;

    // SwapBuffers holds a game back when the graphics chip can't keep up, and for
    // vertical sync, so this has to as well. The presenter may hang on the GUI
    // thread, which may wait for this one: don't wait for it forever.
    while (presenter.State == PresenterState::Showing)
    {
        const uint32_t drawing = presenter.Drawing;
        const bool wait = l_VerticalSync ? presenter.Handed != presenter.Shown :
                                           drawing != 0 && presenter.Handed != drawing;
        if (!wait)
        {
            break;
        }
        if (WaitForSingleObject(presenter.Progress, 100) != WAIT_OBJECT_0)
        {
            break;
        }
    }

    Slot& slot = presenter.Slots[presenter.WriteSlot];
    if (slot.Texture == 0 || slot.StoredWidth != get_stored_width(l_Width) || slot.StoredHeight != get_stored_height(l_Height))
    {
        start_trial();
        l_TrialEnd = presenter.Handed + TrialPictures;
        if (!create_picture(slot, presenter.Device.Get(), l_Width, l_Height))
        {
            return false;
        }
    }
    slot.Width  = l_Width;
    slot.Height = l_Height;
    slot.Number = ++presenter.Handed;

    // The first picture of every size is a test picture
    slot.Test = slot.StoredWidth != presenter.TestedWidth || slot.StoredHeight != presenter.TestedHeight;
    if (slot.Test)
    {
        presenter.TestNumber   = slot.Number;
        presenter.TestedWidth  = slot.StoredWidth;
        presenter.TestedHeight = slot.StoredHeight;
        draw_test_picture(slot);
    }
    else
    {
        l_GL.CopyImageSubData(l_Color, GL_RENDERBUFFER, 0, 0, 0, 0, slot.Texture, GL_TEXTURE_2D, 0, 0, 0, 0, l_Width, l_Height, 1);
    }

    // a stamp of eight pictures ago that is still missing belongs to a driver in trouble
    const int stamp = slot.Number % StampCount;
    for (int i = 0; i < 1000 && presenter.Stamps[stamp] == 0; i++)
    {
        Sleep(1);
    }
    presenter.Stamps[stamp] = 0;
    if (presenter.HasStamps)
    {
        l_GL.QueryCounter(presenter.StampQueries[stamp], GL_TIMESTAMP);
        l_GL.GetQueryBufferObjectui64v(presenter.StampQueries[stamp], presenter.StampBuffer, GL_QUERY_RESULT,
                                       stamp * sizeof(uint64_t));
        glFlush();
    }
    else
    {
        glFinish();
        presenter.Stamps[stamp] = 1;
    }

    presenter.WriteSlot = presenter.Mailbox.exchange(presenter.WriteSlot | NewPicture) & ~NewPicture;
    SetEvent(presenter.Wake);
    return true;
}

// Says how the pictures are shown, a few times per game at most
static void log_changes(void)
{
    if (!l_LoggedStart && l_Presenter->State == PresenterState::Showing)
    {
        l_LoggedStart = true;
        log_message(CoreDebugMessageType::Info, "on");
    }

    const int mode = l_Presenter->CompositionMode;
    if (mode == l_LoggedMode || l_LoggedModes >= 5 ||
        (mode != DXGI_FRAME_PRESENTATION_MODE_COMPOSED && mode != DXGI_FRAME_PRESENTATION_MODE_OVERLAY))
    {
        return;
    }
    l_LoggedMode = mode;
    l_LoggedModes++;
    log_message(CoreDebugMessageType::Info, mode == DXGI_FRAME_PRESENTATION_MODE_COMPOSED ?
        "Windows puts the pictures on the desktop first" : "pictures go straight to the screen");
}

//
// Exported Functions
//

bool DirectOutputFailedLastTime(void)
{
    // another RMG-K that is in the middle of it keeps the file open
    if (!DeleteFileW(get_trial_file().c_str()))
    {
        return false;
    }
    log_message(CoreDebugMessageType::Warning, "turned off in the settings, because RMG-K crashed or hung over it last time");
    return true;
}

void DirectOutputInit(QWindow* window, bool verticalSync)
{
    if (l_Framebuffer != 0)
    {
        return;
    }

    GLint samples = 0;
    glGetIntegerv(GL_SAMPLES, &samples);
    if (samples > 1 || QOpenGLContext::currentContext()->isOpenGLES() || !load_functions())
    {
        log_message(CoreDebugMessageType::Info, "off, " + std::string(samples > 1 ?
            "it doesn't work with multisampling" : "the graphics driver doesn't support it"));
        return;
    }

    QMetaObject::invokeMethod(window, [window]() { l_Window = new OutputWindow(window); }, Qt::BlockingQueuedConnection);
    if (l_Window->Handle == nullptr)
    {
        log_message(CoreDebugMessageType::Info, "off, couldn't create its window");
        l_Window = nullptr;
        return;
    }

    l_PluginWindow = WindowFromDC(wglGetCurrentDC());
    l_VerticalSync = verticalSync;
    l_FirstPicture = true;
    l_LoggedStart  = false;
    l_LoggedMode   = -1;
    l_LoggedModes  = 0;

    int width  = 1;
    int height = 1;
    get_window_size(width, height);
    l_GL.CreateFramebuffers(1, &l_Framebuffer);
    l_GL.CreateRenderbuffers(1, &l_Color);
    l_GL.CreateRenderbuffers(1, &l_Depth);
    set_framebuffer_size(width, height);
    l_GL.NamedFramebufferRenderbuffer(l_Framebuffer, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, l_Color);
    l_GL.NamedFramebufferRenderbuffer(l_Framebuffer, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, l_Depth);
    if (l_GL.CheckNamedFramebufferStatus(l_Framebuffer, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        log_message(CoreDebugMessageType::Info, "off, couldn't create a framebuffer");
        DirectOutputShutdown();
        return;
    }

    l_PluginAsked = false;
    l_GivenOut    = l_Framebuffer;
}

void DirectOutputShutdown(void)
{
    const PluginCall call;

    l_GivenOut = 0;
    if (l_Presenter != nullptr)
    {
        stop_presenter();
    }
    if (l_Framebuffer != 0)
    {
        l_GL.DeleteFramebuffers(1, &l_Framebuffer);
        l_GL.DeleteRenderbuffers(1, &l_Color);
        l_GL.DeleteRenderbuffers(1, &l_Depth);
        l_Framebuffer = 0;
    }
    // goes with the plugin's window
    l_Window = nullptr;
}

uint32_t DirectOutputGetFramebuffer(void)
{
    l_PluginAsked = true;
    return l_GivenOut;
}

bool DirectOutputShowPicture(void)
{
    if (l_Framebuffer == 0)
    {
        return false;
    }

    const PluginCall call;

    if (l_FirstPicture)
    {
        l_FirstPicture = false;
        if (!l_PluginAsked)
        {
            // it draws into the window
            DirectOutputShutdown();
            return false;
        }
        start_presenter();
    }

    bool shown = false;
    if (l_Presenter != nullptr)
    {
        std::string error;
        if (l_Presenter->State == PresenterState::Failed)
        {
            error = l_Presenter->Error;
        }
        else if (l_Presenter->State != PresenterState::Starting)
        {
            // nothing may replace a test picture before it's compared
            if (l_Presenter->Shown < l_Presenter->TestNumber || hand_over_picture())
            {
                shown = l_Presenter->State == PresenterState::Showing;
            }
            else
            {
                error = "OpenGL and Direct3D can't share a picture";
            }
        }

        if (error.empty())
        {
            log_changes();
            if (l_Presenter->Shown >= l_TrialEnd)
            {
                end_trial();
            }
        }
        else
        {
            log_message(CoreDebugMessageType::Warning, "off, " + error);
            stop_presenter();
        }
    }
    if (!shown)
    {
        // The plugin turns the scissor test off and draws into our framebuffer when it shows
        // a picture. At a pause the core shows one by itself: the scissor test would cut it,
        // and Intel's driver loses it unless the window is what's drawn into.
        // Asking for the state takes long, so only then.
        const bool paused      = CoreIsEmulationPaused();
        const bool scissor     = paused && glIsEnabled(GL_SCISSOR_TEST);
        GLint      framebuffer = 0;
        if (scissor)
        {
            glDisable(GL_SCISSOR_TEST);
        }
        if (paused)
        {
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
            l_GL.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        }
        l_GL.BlitNamedFramebuffer(l_Framebuffer, 0, 0, 0, l_Width, l_Height, 0, 0, l_Width, l_Height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (paused)
        {
            l_GL.BindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(framebuffer));
        }
        if (scissor)
        {
            glEnable(GL_SCISSOR_TEST);
        }
    }

    // like the window's own buffers, ours have its size
    int width  = l_Width;
    int height = l_Height;
    get_window_size(width, height);
    if (width != l_Width || height != l_Height)
    {
        set_framebuffer_size(width, height);
    }
    return shown;
}
