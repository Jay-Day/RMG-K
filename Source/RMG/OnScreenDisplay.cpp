/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "OnScreenDisplay.hpp"

#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Callback.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/RomHeader.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/VulkanOverlay.h>

#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_vulkan.h>
#include <imgui.h>
#include <QFile>
#include <QLocale>
#ifdef _WIN32
#include <dwrite.h>
#include <wrl/client.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreText/CoreText.h>
#include <climits>
#else
#include <fontconfig/fontconfig.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <string>
#include <vector>

//
// Local Variables
//

static bool l_Initialized     = false;
static std::atomic<bool> l_Enabled = false;
static bool l_RenderingPaused = false;

// With a Vulkan graphics plugin (Parallel) there is no OpenGL context. The plugin
// owns the device, so the Vulkan side is set up from the first frame it offers
// (see VulkanOverlay.h) and the draws go into the plugin's own render pass.
static bool l_VulkanMode   = false;
static bool l_VulkanReady  = false;
static bool l_VulkanFailed = false;
static RmgkVulkanOverlayFrame l_VulkanFrame = {};
static VkRenderPass l_VulkanRenderPass = VK_NULL_HANDLE;
static PFN_vkDestroyRenderPass l_VulkanDestroyRenderPass = nullptr;

enum class OnScreenDisplayMessageType
{
    System,
    Chat
};

struct OnScreenDisplayMessageEntry
{
    std::string message;
    std::chrono::time_point<std::chrono::high_resolution_clock> time;
    OnScreenDisplayMessageType type;
    bool skipSlideIn = false;
    bool overflowEvicting = false;
    std::chrono::time_point<std::chrono::high_resolution_clock> overflowEvictStart{};
    float lastWindowHeight = 0.0f;
};

static std::deque<OnScreenDisplayMessageEntry> l_MessageQueue;
// RMG-K: the UI thread adds and removes messages (and the chat prompt) while the emulation thread lays the OSD
// out from them every present; both hold this
static std::mutex  l_MessageQueueMutex;
static int         l_MessagePosition = 1;
static float       l_MessagePaddingX = 20.0f;
static float       l_MessagePaddingY = 20.0f;
static float       l_BackgroundRed   = 1.0f;
static float       l_BackgroundGreen = 1.0f;
static float       l_BackgroundBlue  = 1.0f;
static float       l_BackgroundAlpha = 1.0f;
static float       l_TextRed         = 1.0f;
static float       l_TextGreen       = 1.0f;
static float       l_TextBlue        = 1.0f;
static float       l_TextAlpha       = 1.0f;
static int         l_MessageDuration = 7;
static float       l_MessageScale    = 1.25f;
static size_t      l_KailleraChatMaxMessages = 5;
static bool        l_KailleraChatEnabled = true;
static bool        l_FontsDirty      = true;
static const float l_BaseFontSize    = 13.0f;
// Keep messages, chat and port labels on the game picture rather than the
// window's edges, where the graphics plugin's picture is known (see
// CorePluginsGetGfxPictureAspect: its width over height, 0 when it fills the
// window, -1 when unknown). Both are written by the UI thread.
static std::atomic<bool>  l_AlignToPicture = false;
static std::atomic<float> l_PictureAspect  = -1.0f;
static std::atomic<bool>  l_SmashBorder = false;
// The overlay's fonts, read when it starts: the messages' and chat's, and the
// labels'. ImGui uses this memory without owning it.
static std::vector<char> l_BundledFontData;
static std::vector<char> l_TextFontData;
static std::vector<char> l_LabelFontData;
static ImFont* l_TextFont  = nullptr;
static ImFont* l_LabelFont = nullptr; // the text font when there's no other
// How far down the label font's glyphs are moved, in pixels at l_BaseFontSize.
static float l_LabelFontDrop = 0.0f;
// font.ttf covers Latin, Greek and Cyrillic. Japanese, Chinese, Korean and emoji
// come from fonts already on the system. Those are 13-20 MB each, so they're only
// read once such a character shows up, and off the emulation thread so it can't
// stall a running match. Until then the character draws as a placeholder.
struct OnScreenDisplayFallbackFont
{
    std::vector<char> data;
    int index = 0;
};
static std::atomic<bool> l_FallbackFontsWanted = false;
static bool l_FallbackFontsAdded = false;
static std::future<std::vector<OnScreenDisplayFallbackFont>> l_FallbackFontLoad;
static std::vector<OnScreenDisplayFallbackFont> l_FallbackFonts;
static const float l_MessageFadeoutDurationSeconds = 0.26f;
static const float l_MessageSlideInDurationSeconds = 0.31f;
static bool        l_InputPromptActive = false;
static std::string l_InputPrompt;
static std::atomic<bool> l_KailleraPortLabelsEnabled = false;
static int         l_KailleraPortLabelPlayerCount = 0;
static std::array<std::string, 4> l_KailleraPortLabelPlayerNames;
static bool        l_KailleraPortLabelsNamed = false; // a port of this game has had a name
static constexpr std::array<float, 4> l_KailleraPortLabelCenterOffset720p = { 19.0f, 0.0f, -19.0f, -70.0f };
// Big centered banner (e.g. "Stream is buffering...") drawn over everything while
// a spectator fast-forwards toward a broadcast's live edge. Empty = hidden.
static std::string l_CenterMessage;
// The live replay's viewer count, for its players and viewers; -1 = hidden.
static std::atomic<bool> l_LiveReplayStatusEnabled = false;
static std::atomic<int> l_ViewerCount = -1;
// Port labels and the center message change on the UI thread during a match
// while the emulation thread draws them.
static std::mutex l_KailleraOverlayMutex;
// The /lagstat panel, shown until l_LagReportUntil. Guarded by
// l_KailleraOverlayMutex like the other match overlays.
static std::string l_LagReportHeadline;
static std::string l_LagReportDetail;
static std::vector<std::vector<std::string>> l_LagReportTable;
static std::chrono::time_point<std::chrono::steady_clock> l_LagReportUntil;

static float OnScreenDisplayEaseOutCubic(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    const float inv = 1.0f - t;
    return 1.0f - (inv * inv * inv);
}

static float OnScreenDisplayEaseInFadeOutAlpha(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return 1.0f - (t * t);
}

static float OnScreenDisplayGetOverflowEvictProgress(const OnScreenDisplayMessageEntry& entry,
    const std::chrono::time_point<std::chrono::high_resolution_clock>& currentTime)
{
    if (!entry.overflowEvicting)
    {
        return 0.0f;
    }

    if (l_MessageSlideInDurationSeconds <= 0.0f)
    {
        return 1.0f;
    }

    const float elapsed = std::chrono::duration<float>(currentTime - entry.overflowEvictStart).count();
    return std::clamp(elapsed / l_MessageSlideInDurationSeconds, 0.0f, 1.0f);
}

static void OnScreenDisplayPruneCompletedOverflowEvictions(const std::chrono::time_point<std::chrono::high_resolution_clock>& currentTime)
{
    while (!l_MessageQueue.empty())
    {
        const OnScreenDisplayMessageEntry& entry = l_MessageQueue.front();
        if (!entry.overflowEvicting || OnScreenDisplayGetOverflowEvictProgress(entry, currentTime) < 1.0f)
        {
            break;
        }
        l_MessageQueue.pop_front();
    }
}

static void OnScreenDisplayEnforceQueueLimitWithFade(const std::chrono::time_point<std::chrono::high_resolution_clock>& currentTime)
{
    OnScreenDisplayPruneCompletedOverflowEvictions(currentTime);

    size_t activeMessageCount = std::count_if(l_MessageQueue.begin(), l_MessageQueue.end(),
        [](const OnScreenDisplayMessageEntry& entry) {
            return !entry.overflowEvicting;
        });

    while (activeMessageCount > l_KailleraChatMaxMessages)
    {
        auto oldestActive = std::find_if(l_MessageQueue.begin(), l_MessageQueue.end(),
            [](const OnScreenDisplayMessageEntry& entry) {
                return !entry.overflowEvicting;
            });
        if (oldestActive == l_MessageQueue.end())
        {
            break;
        }

        // If chat input is open, one message slot is reserved for the prompt.
        // Messages outside that prompt-visible window should not re-appear during overflow handling.
        size_t promptVisibleLimit = l_KailleraChatMaxMessages;
        if (l_InputPromptActive && promptVisibleLimit > 0)
        {
            promptVisibleLimit -= 1;
        }
        const bool oldestWouldBeHiddenByPrompt = l_InputPromptActive && (activeMessageCount > promptVisibleLimit);
        if (oldestWouldBeHiddenByPrompt)
        {
            l_MessageQueue.erase(oldestActive);
            activeMessageCount--;
            continue;
        }

        oldestActive->overflowEvicting = true;
        oldestActive->overflowEvictStart = currentTime;
        activeMessageCount--;
    }
}

// Notes when text needs a font beyond font.ttf: from Hangul Jamo up, leaving out
// the punctuation and Latin extensions in between.
static void OnScreenDisplayCheckFallbackFonts(const std::string& text)
{
    if (l_FallbackFontsWanted.load(std::memory_order_relaxed))
    {
        return;
    }

    for (size_t i = 0; i < text.size(); ++i)
    {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        const bool hangulJamo = lead == 0xE1 && i + 1 < text.size() &&
            static_cast<unsigned char>(text[i + 1]) >= 0x84 && static_cast<unsigned char>(text[i + 1]) <= 0x87;
        const bool symbols = lead == 0xE2 && i + 1 < text.size() &&
            static_cast<unsigned char>(text[i + 1]) >= 0x98; // U+2600 and up
        if (lead >= 0xE3 || hangulJamo || symbols)
        {
            l_FallbackFontsWanted.store(true, std::memory_order_relaxed);
            return;
        }
    }
}

// Variation selectors ask for a presentation the OSD can't do anyway, and the emoji
// font gives them a wide blank glyph, which leaves a gap after the emoji.
static void OnScreenDisplayDropVariationSelectors(std::string& text)
{
    for (const char* selector : {"ï¸", "ï¸"})
    {
        for (size_t at = text.find(selector); at != std::string::npos; at = text.find(selector, at))
        {
            text.erase(at, 3);
        }
    }
}

static std::vector<OnScreenDisplayFallbackFont> OnScreenDisplayReadFallbackFonts(void)
{
    struct Candidate
    {
        const char* path;
        int index;
    };
    using Candidates = std::vector<Candidate>;

#ifdef _WIN32
    const char* windowsDirectory = std::getenv("WINDIR");
    const std::filesystem::path directory =
        std::filesystem::path(windowsDirectory != nullptr ? windowsDirectory : "C:\\Windows") / "Fonts";
    const Candidates japanese = {{"YuGothM.ttc", 0}, {"meiryo.ttc", 0}, {"msgothic.ttc", 0}};
    const Candidates chinese = {{"msyh.ttc", 0}, {"msyh.ttf", 0}, {"msjh.ttc", 0}, {"simsun.ttc", 0}};
    const Candidates korean = {{"malgun.ttf", 0}};
    const Candidates emoji = {{"seguiemj.ttf", 0}, {"seguisym.ttf", 0}};
#elif defined(__APPLE__)
    const std::filesystem::path directory = "/System/Library/Fonts";
    // Arial Unicode has every language in one face; it goes last for each.
    const Candidates japanese = {{"\u30d2\u30e9\u30ae\u30ce\u89d2\u30b4\u30b7\u30c3\u30af W3.ttc", 0},
                                 {"Hiragino Sans GB.ttc", 0}, {"Supplemental/Arial Unicode.ttf", 0}};
    const Candidates chinese = {{"PingFang.ttc", 0}, {"STHeiti Medium.ttc", 0}, {"Hiragino Sans GB.ttc", 0},
                                {"Supplemental/Arial Unicode.ttf", 0}};
    const Candidates korean = {{"AppleSDGothicNeo.ttc", 0}, {"Supplemental/AppleGothic.ttf", 0},
                               {"Supplemental/Arial Unicode.ttf", 0}};
    // Apple Color Emoji is a bitmap font, which the OSD can't draw.
    const Candidates emoji = {{"Apple Symbols.ttf", 0}};
#else
    const std::filesystem::path directory = "/usr/share/fonts";
    // Noto Sans CJK puts every language in one file; the index picks which one wins.
    const char* notoPaths[] = {"opentype/noto/NotoSansCJK-Regular.ttc", "noto-cjk/NotoSansCJK-Regular.ttc",
                               "google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc",
                               "OTF/NotoSansCJK-Regular.ttc", "noto/NotoSansCJK-Regular.ttc"};
    const auto noto = [&notoPaths](int index) {
        Candidates candidates;
        for (const char* path : notoPaths)
        {
            candidates.push_back({path, index});
        }
        return candidates;
    };
    Candidates japanese = noto(0);
    japanese.push_back({"truetype/fonts-japanese-gothic.ttf", 0});
    Candidates chinese = noto(2);
    chinese.push_back({"truetype/wqy/wqy-microhei.ttc", 0});
    chinese.push_back({"truetype/wqy/wqy-zenhei.ttc", 0});
    Candidates korean = noto(1);
    korean.push_back({"truetype/nanum/NanumGothic.ttf", 0});
    const Candidates emoji = {{"truetype/noto/NotoEmoji-Regular.ttf", 0}, {"noto/NotoEmoji-Regular.ttf", 0},
                              {"truetype/dejavu/DejaVuSans.ttf", 0}};
#endif

    // The same Han character is drawn differently per language, so the player's
    // own language goes first. Everyone else gets Japanese first, the likeliest
    // non-Latin names in this community.
    const QLocale::Language language = QLocale::system().language();
    std::vector<const Candidates*> order = {&japanese, &chinese, &korean};
    if (language == QLocale::Chinese)
    {
        order = {&chinese, &japanese, &korean};
    }
    else if (language == QLocale::Korean)
    {
        order = {&korean, &japanese, &chinese};
    }
    order.push_back(&emoji);

    std::vector<OnScreenDisplayFallbackFont> fonts;
    for (const Candidates* candidates : order)
    {
        for (const Candidate& candidate : *candidates)
        {
            std::ifstream file(directory / candidate.path, std::ios::binary);
            if (!file)
            {
                continue;
            }
            OnScreenDisplayFallbackFont font;
            font.data.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
            font.index = candidate.index;
            fonts.push_back(std::move(font));
            break;
        }
    }
    return fonts;
}

// ImGui sizes a font by its line height, and how much of that a font's glyphs fill
// varies a lot: Noto Sans CJK draws a quarter smaller than Yu Gothic at the same size.
// This reads a font's line height in ems from its header, so they can all be evened out.
static float OnScreenDisplayFontLineHeightInEms(const std::vector<char>& data, int index)
{
    const auto read16 = [&data](size_t at) -> int {
        if (at + 2 > data.size())
        {
            return 0;
        }
        return (static_cast<unsigned char>(data[at]) << 8) | static_cast<unsigned char>(data[at + 1]);
    };
    const auto read32 = [&read16](size_t at) -> size_t {
        return (static_cast<size_t>(read16(at)) << 16) | static_cast<size_t>(read16(at + 2));
    };

    size_t offset = 0;
    if (data.size() >= 4 && std::memcmp(data.data(), "ttcf", 4) == 0)
    {
        offset = read32(12 + 4 * static_cast<size_t>(index));
    }

    int unitsPerEm = 0;
    int ascent = 0;
    int descent = 0;
    const int tableCount = read16(offset + 4);
    for (int i = 0; i < tableCount; ++i)
    {
        const size_t record = offset + 12 + 16 * static_cast<size_t>(i);
        if (record + 16 > data.size())
        {
            break;
        }
        const size_t table = read32(record + 8);
        if (std::memcmp(data.data() + record, "head", 4) == 0)
        {
            unitsPerEm = read16(table + 18);
        }
        else if (std::memcmp(data.data() + record, "hhea", 4) == 0)
        {
            ascent = static_cast<int16_t>(read16(table + 4));
            descent = static_cast<int16_t>(read16(table + 6));
        }
    }

    if (unitsPerEm <= 0 || ascent <= descent)
    {
        return 1.0f;
    }
    return static_cast<float>(ascent - descent) / static_cast<float>(unitsPerEm);
}

#ifdef _WIN32
// The settings list fonts under any of a font's family names, while DirectWrite
// groups a family's weights under one.
static Microsoft::WRL::ComPtr<IDWriteFont> findInstalledFont(IDWriteFontCollection* fonts, const std::wstring& family)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDWriteFontFamily> group;
    ComPtr<IDWriteFont> best;
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(fonts->FindFamilyName(family.c_str(), &index, &exists)) && exists &&
        SUCCEEDED(fonts->GetFontFamily(index, &group)) &&
        SUCCEEDED(group->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                              DWRITE_FONT_STYLE_NORMAL, &best)))
        return best;

    best.Reset();
    int bestScore = 0;
    std::wstring name;
    for (const auto names : {DWRITE_INFORMATIONAL_STRING_WIN32_FAMILY_NAMES, DWRITE_INFORMATIONAL_STRING_PREFERRED_FAMILY_NAMES})
    {
        for (UINT32 i = 0; i < fonts->GetFontFamilyCount(); ++i)
        {
            if (FAILED(fonts->GetFontFamily(i, &group)))
                continue;
            for (UINT32 j = 0; j < group->GetFontCount(); ++j)
            {
                ComPtr<IDWriteFont> font;
                ComPtr<IDWriteLocalizedStrings> strings;
                if (FAILED(group->GetFont(j, &font)) ||
                    FAILED(font->GetInformationalStrings(names, &strings, &exists)) || !exists)
                    continue;
                // upright first, then the closest to a normal width and weight
                const int score = (font->GetStyle() == DWRITE_FONT_STYLE_NORMAL ? 0 : 100000) +
                                  std::abs(font->GetStretch() - DWRITE_FONT_STRETCH_NORMAL) * 1000 +
                                  std::abs(font->GetWeight() - DWRITE_FONT_WEIGHT_NORMAL);
                if (best && score >= bestScore)
                    continue;
                for (UINT32 k = 0; k < strings->GetCount(); ++k)
                {
                    UINT32 length = 0;
                    if (FAILED(strings->GetStringLength(k, &length)))
                        continue;
                    name.resize(length + 1);
                    if (SUCCEEDED(strings->GetString(k, name.data(), length + 1)) &&
                        CompareStringOrdinal(name.c_str(), static_cast<int>(length), family.c_str(),
                                             static_cast<int>(family.size()), TRUE) == CSTR_EQUAL)
                    {
                        best = font;
                        bestScore = score;
                        break;
                    }
                }
            }
        }
        if (best)
            break;
    }
    return best;
}
#endif

static std::filesystem::path installedFontFile(const std::string& family, int& faceIndex)
{
#ifdef _WIN32
    using Microsoft::WRL::ComPtr;
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteFontCollection> fonts;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
        FAILED(factory->GetSystemFontCollection(&fonts)))
        return {};

    const ComPtr<IDWriteFont> font = findInstalledFont(fonts.Get(), QString::fromStdString(family).toStdWString());
    ComPtr<IDWriteFontFace> face;
    if (!font || FAILED(font->CreateFontFace(&face)))
        return {};

    UINT32 count = 0;
    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontFileLoader> loader;
    ComPtr<IDWriteLocalFontFileLoader> local;
    const void* key = nullptr;
    UINT32 keySize = 0, length = 0;
    if (FAILED(face->GetFiles(&count, nullptr)) || count != 1 || FAILED(face->GetFiles(&count, file.GetAddressOf())) ||
        FAILED(file->GetLoader(&loader)) || FAILED(loader.As(&local)) ||
        FAILED(file->GetReferenceKey(&key, &keySize)) || FAILED(local->GetFilePathLengthFromKey(key, keySize, &length)))
        return {};
    std::wstring path(length + 1, L'\0');
    if (FAILED(local->GetFilePathFromKey(key, keySize, path.data(), length + 1)))
        return {};
    path.resize(length);
    faceIndex = static_cast<int>(face->GetIndex());
    return path;
#elif defined(__APPLE__)
    std::filesystem::path path;
    CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, family.c_str(), kCFStringEncodingUTF8);
    if (name == nullptr)
        return {};
    const void* keys[] = {kCTFontFamilyNameAttribute};
    const void* values[] = {name};
    CFDictionaryRef attributes = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef query = CTFontDescriptorCreateWithAttributes(attributes);
    // the family is mandatory: no match rather than a substitute font
    CFSetRef mandatory = CFSetCreate(kCFAllocatorDefault, keys, 1, &kCFTypeSetCallBacks);
    CTFontDescriptorRef match = CTFontDescriptorCreateMatchingFontDescriptor(query, mandatory);
    if (match != nullptr)
    {
        CFURLRef url = static_cast<CFURLRef>(CTFontDescriptorCopyAttribute(match, kCTFontURLAttribute));
        CFStringRef faceName = static_cast<CFStringRef>(CTFontDescriptorCopyAttribute(match, kCTFontNameAttribute));
        char buffer[PATH_MAX] = {0};
        if (url != nullptr &&
            CFURLGetFileSystemRepresentation(url, true, reinterpret_cast<UInt8*>(buffer), sizeof(buffer)))
        {
            path = buffer;
            // a collection lists its faces in file order, which is the face index
            CFArrayRef faces = CTFontManagerCreateFontDescriptorsFromURL(url);
            const CFIndex count = faces != nullptr ? CFArrayGetCount(faces) : 0;
            for (CFIndex i = 0; i < count && faceName != nullptr; i++)
            {
                CTFontDescriptorRef face = static_cast<CTFontDescriptorRef>(CFArrayGetValueAtIndex(faces, i));
                CFStringRef otherName = static_cast<CFStringRef>(CTFontDescriptorCopyAttribute(face, kCTFontNameAttribute));
                const bool same = otherName != nullptr && CFEqual(otherName, faceName);
                if (otherName != nullptr)
                    CFRelease(otherName);
                if (same)
                {
                    faceIndex = static_cast<int>(i);
                    break;
                }
            }
            if (faces != nullptr)
                CFRelease(faces);
        }
        if (faceName != nullptr)
            CFRelease(faceName);
        if (url != nullptr)
            CFRelease(url);
        CFRelease(match);
    }
    CFRelease(mandatory);
    CFRelease(query);
    CFRelease(attributes);
    CFRelease(name);
    return path;
#else
    FcPattern* query = FcPatternCreate();
    if (!query)
        return {};
    FcPatternAddString(query, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
    FcPatternAddInteger(query, FC_WEIGHT, FC_WEIGHT_REGULAR);
    FcConfigSubstitute(nullptr, query, FcMatchPattern);
    FcDefaultSubstitute(query);
    FcResult result;
    FcPattern* match = FcFontMatch(nullptr, query, &result);
    FcPatternDestroy(query);
    if (!match)
        return {};
    FcChar8* file = nullptr;
    std::filesystem::path path;
    if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch)
    {
        path = reinterpret_cast<const char*>(file);
        FcPatternGetInteger(match, FC_INDEX, 0, &faceIndex);
        faceIndex &= 0xffff; // The upper bits identify a named variation instance.
    }
    FcPatternDestroy(match);
    return path;
#endif
}

static std::vector<char> OnScreenDisplayReadFile(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return {};
    }
    return std::vector<char>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// Adds a font, its letters sized to match the bundled font's and moved down by
// drop pixels (at l_BaseFontSize). Null, with the data dropped, when it isn't a font.
static ImFont* OnScreenDisplayAddFont(std::vector<char>& data, int faceIndex, float drop)
{
    // TrueType, OpenType and collections (the first face) start with one of these
    bool isFont = false;
    for (const char* signature : {"\x00\x01\x00\x00", "OTTO", "true", "ttcf"})
    {
        isFont = isFont || (data.size() > 12 && std::memcmp(data.data(), signature, 4) == 0);
    }

    ImFont* font = nullptr;
    if (isFont)
    {
        ImFontConfig config;
        config.FontDataOwnedByAtlas = false;
        config.Flags |= ImFontFlags_NoLoadError;
        config.FontNo = faceIndex;
        config.GlyphOffset.y = drop;
        if (!l_BundledFontData.empty())
        {
            config.ExtraSizeScale = std::clamp(OnScreenDisplayFontLineHeightInEms(data, faceIndex) /
                                               OnScreenDisplayFontLineHeightInEms(l_BundledFontData, 0), 0.85f, 1.25f);
        }
        font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data.data(), static_cast<int>(data.size()), l_BaseFontSize, &config);
    }
    if (font == nullptr)
    {
        data.clear();
    }
    return font;
}

// Merges a font behind another, for the characters that one lacks.
static void OnScreenDisplayMergeFont(ImFont* target, std::vector<char>& data, int faceIndex, float size, ImFontFlags flags)
{
    ImFontConfig config;
    config.MergeMode = true;
    config.DstFont = target;
    config.FontDataOwnedByAtlas = false;
    config.FontNo = faceIndex;
    config.Flags |= flags;
    config.GlyphOffset.y = target == l_LabelFont ? l_LabelFontDrop : 0.0f;
    ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data.data(), static_cast<int>(data.size()), size, &config);
}

// Adds the font picked in the settings. Null when none is picked, or, with a
// log line, when it can't be read or isn't a font.
static ImFont* OnScreenDisplayAddCustomFont(const std::string& path, std::vector<char>& data)
{
    if (path.empty())
    {
        return nullptr;
    }

    int faceIndex = 0;
    const auto fontFile = path.rfind("family:", 0) == 0 ? installedFontFile(path.substr(7), faceIndex)
                                                        : std::filesystem::path(QString::fromStdString(path).toStdU32String());
    data = OnScreenDisplayReadFile(fontFile);
    ImFont* font = OnScreenDisplayAddFont(data, faceIndex, 0.0f);
    if (font == nullptr)
    {
        CoreAddCallbackMessage(CoreDebugMessageType::Warning,
                               "On-screen display: couldn't load the font \"" + path + "\", using the default font");
    }
    return font;
}

// The UI's heading font, the labels' default.
static ImFont* OnScreenDisplayAddHeadingFont(void)
{
    QFile file(QStringLiteral(":/lobby/fonts/JosefinSans-Bold.ttf"));
    if (!file.open(QIODevice::ReadOnly))
    {
        return nullptr;
    }
    const QByteArray bytes = file.readAll();
    l_LabelFontData.assign(bytes.begin(), bytes.end());
    // Its capitals are centered above the middle of its line; this evens it out.
    l_LabelFontDrop = l_BaseFontSize * 0.085f;
    ImFont* font = OnScreenDisplayAddFont(l_LabelFontData, 0, l_LabelFontDrop);
    if (font == nullptr)
    {
        l_LabelFontDrop = 0.0f;
    }
    return font;
}

// Each font has font.ttf merged behind it for what it lacks, drawn at
// font.ttf's size. The system fonts for Japanese and the rest merge behind
// both once they're needed.
static void OnScreenDisplayAddFonts(void)
{
    ImGuiIO& io = ImGui::GetIO();
    const std::string textPath  = CoreSettingsGetStringValue(SettingsID::GUI_OnScreenDisplayFont);
    const std::string labelPath = CoreSettingsGetStringValue(SettingsID::GUI_OnScreenDisplayLabelFont);
    l_BundledFontData = OnScreenDisplayReadFile(CoreGetSharedDataDirectory() / "font.ttf");

    // the text font goes first: that makes it ImGui's default
    l_LabelFontDrop = 0.0f;
    l_TextFont = OnScreenDisplayAddCustomFont(textPath, l_TextFontData);
    const bool customText = l_TextFont != nullptr;
    if (customText && !l_BundledFontData.empty())
    {
        OnScreenDisplayMergeFont(l_TextFont, l_BundledFontData, 0, l_BaseFontSize, ImFontFlags_NoLoadError);
    }
    if (l_TextFont == nullptr)
    {
        l_TextFont = OnScreenDisplayAddFont(l_BundledFontData, 0, 0.0f);
    }
    if (l_TextFont == nullptr)
    {
        l_TextFont = io.Fonts->AddFontDefault();
    }

    if (customText && labelPath == textPath)
    {
        l_LabelFont = l_TextFont;
        return;
    }
    l_LabelFont = OnScreenDisplayAddCustomFont(labelPath, l_LabelFontData);
    if (l_LabelFont == nullptr)
    {
        l_LabelFont = OnScreenDisplayAddHeadingFont();
    }
    if (l_LabelFont == nullptr)
    {
        l_LabelFont = l_TextFont;
    }
    else if (!l_BundledFontData.empty())
    {
        OnScreenDisplayMergeFont(l_LabelFont, l_BundledFontData, 0, l_BaseFontSize, ImFontFlags_NoLoadError);
    }
}

static void OnScreenDisplayUpdateFonts(void)
{
    if (ImGui::GetIO().Fonts->Fonts.empty())
    {
        OnScreenDisplayAddFonts();
    }

    if (l_FontsDirty)
    {
        // glyphs are drawn on demand at each size in use, so nothing needs rebuilding
        ImGui::GetStyle().FontSizeBase = l_BaseFontSize * l_MessageScale;
        l_FontsDirty = false;
    }

    if (l_FallbackFontsAdded)
    {
        return;
    }
    if (!l_FallbackFontLoad.valid())
    {
        if (l_FallbackFontsWanted.load(std::memory_order_relaxed))
        {
            l_FallbackFontLoad = std::async(std::launch::async, OnScreenDisplayReadFallbackFonts);
        }
        return;
    }
    if (l_FallbackFontLoad.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        return;
    }

    l_FallbackFonts = l_FallbackFontLoad.get();
    for (OnScreenDisplayFallbackFont& font : l_FallbackFonts)
    {
        // A merged font's size is relative to the base font's. 0.92 em sits well beside font.ttf.
        const float size = l_BaseFontSize * 0.92f * OnScreenDisplayFontLineHeightInEms(font.data, font.index);
        OnScreenDisplayMergeFont(l_TextFont, font.data, font.index, size, ImFontFlags_None);
        if (l_LabelFont != l_TextFont)
        {
            OnScreenDisplayMergeFont(l_LabelFont, font.data, font.index, size, ImFontFlags_None);
        }
    }
    l_FallbackFontsAdded = true;
}

static std::string OnScreenDisplayNormalizePortLabelName(const std::string& name, int playerIndex)
{
    std::string label = name.empty()
        ? ("P" + std::to_string(playerIndex + 1))
        : name;

    for (char& c : label)
    {
        if (static_cast<unsigned char>(c) < 32)
        {
            c = ' ';
        }
    }
    return label;
}

static std::string OnScreenDisplayTruncateToWidth(std::string label, float textScale, float maxTextWidth)
{
    if (maxTextWidth <= 0.0f)
    {
        return {};
    }

    while (!label.empty())
    {
        const float textWidth = ImGui::CalcTextSize(label.c_str()).x * textScale;
        if (textWidth <= maxTextWidth)
        {
            return label;
        }
        // drop one whole character: its continuation bytes, then its lead byte
        while (!label.empty() && (static_cast<unsigned char>(label.back()) & 0xC0) == 0x80)
        {
            label.pop_back();
        }
        if (!label.empty())
        {
            label.pop_back();
        }
    }

    return label;
}

struct OnScreenDisplayArea
{
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

// The largest rectangle of the given width-over-height centered in the
// display, as the graphics plugins place their picture; the whole display for
// an aspect of 0 (or less).
static OnScreenDisplayArea OnScreenDisplayCenteredArea(float aspect)
{
    const ImGuiIO& io = ImGui::GetIO();
    OnScreenDisplayArea area{0.0f, 0.0f, io.DisplaySize.x, io.DisplaySize.y};
    if (aspect <= 0.0f || area.width <= 0.0f || area.height <= 0.0f)
    {
        return area;
    }
    if (area.width > area.height * aspect)
    {
        area.width = area.height * aspect;
        area.x = (io.DisplaySize.x - area.width) * 0.5f;
    }
    else
    {
        area.height = area.width / aspect;
        area.y = (io.DisplaySize.y - area.height) * 0.5f;
    }
    return area;
}

// Where messages and chat keep to: the game picture when the overlay is
// aligned with it and the plugin's picture is known, otherwise the window.
static OnScreenDisplayArea OnScreenDisplayMessageArea(void)
{
    const float aspect = l_PictureAspect.load(std::memory_order_relaxed);
    if (!l_AlignToPicture.load(std::memory_order_relaxed) || aspect < 0.0f)
        return OnScreenDisplayCenteredArea(0.0f);

    OnScreenDisplayArea area = OnScreenDisplayCenteredArea(aspect);
    if (l_SmashBorder.load(std::memory_order_relaxed))
    {
        // Smash draws a 300x220 picture inside its 320x240 frame. Apply chat
        // padding from the visible picture, after the plugin's letterboxing.
        const float insetX = area.width * (10.0f / 320.0f);
        const float insetY = area.height * (10.0f / 240.0f);
        area.x += insetX;
        area.y += insetY;
        area.width -= 2.0f * insetX;
        area.height -= 2.0f * insetY;
    }
    return area;
}

// In a game with names, a port without one is an empty seat: one a late join
// match keeps for a player who hasn't joined yet, a gap between seated players,
// or a player who dropped. It gets no label, as if the port weren't there,
// until someone takes it. Only a game that never had names (an old KRC0 replay,
// say) shows P1, P2... Needs l_KailleraOverlayMutex.
static bool OnScreenDisplayPortLabelShown(int port)
{
    return l_KailleraPortLabelsEnabled && port < l_KailleraPortLabelPlayerCount &&
           !(l_KailleraPortLabelsNamed && l_KailleraPortLabelPlayerNames[static_cast<size_t>(port)].empty());
}

// Needs l_KailleraOverlayMutex.
static bool OnScreenDisplayAnyPortLabelShown(void)
{
    for (int i = 0; i < static_cast<int>(l_KailleraPortLabelPlayerNames.size()); ++i)
    {
        if (OnScreenDisplayPortLabelShown(i))
        {
            return true;
        }
    }
    return false;
}

struct OnScreenDisplayPortLabelRow
{
    OnScreenDisplayArea content;
    float baseScale = 1.0f;
    float fontScale = 1.0f;
    ImVec2 padding;
    float top = 0.0f;
    float bottom = 0.0f;
};

static OnScreenDisplayPortLabelRow OnScreenDisplayGetPortLabelRow(void)
{
    OnScreenDisplayPortLabelRow row;
    // The labels sit over the game's own HUD: on the picture the plugin draws
    // when the overlay is aligned with it and that picture is known (filling
    // the window, say), otherwise on a centered 4:3 picture.
    const float pictureAspect = l_PictureAspect.load(std::memory_order_relaxed);
    row.content = OnScreenDisplayCenteredArea(
        l_AlignToPicture.load(std::memory_order_relaxed) && pictureAspect >= 0.0f ? pictureAspect : 4.0f / 3.0f);
    row.baseScale = std::max(1.0f, row.content.height / 240.0f);
    row.fontScale = (row.baseScale * 7.0f) / (l_BaseFontSize * std::max(l_MessageScale, 0.1f));
    row.padding = ImVec2(4.0f * row.baseScale, 2.0f * row.baseScale);
    const float height = (ImGui::GetTextLineHeight() * row.fontScale) + (row.padding.y * 2.0f);
    row.bottom = row.content.y + row.content.height - (4.0f * row.baseScale) - (height * 0.5f);
    row.top = row.bottom - height;
    return row;
}

static void OnScreenDisplayRenderKailleraPortLabels(void)
{
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    if (!OnScreenDisplayAnyPortLabelShown())
    {
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    const int playerCount = std::clamp(l_KailleraPortLabelPlayerCount, 1, 4);
    const OnScreenDisplayPortLabelRow row = OnScreenDisplayGetPortLabelRow();
    const float outputScale720p = row.content.height / 720.0f;
    const float baseScale = row.baseScale;
    const float fontScale = row.fontScale;
    const float compactFontScale = std::max(0.65f, fontScale * 0.82f);
    const float portWidth = row.content.width / 4.0f;

    ImGui::PushFont(l_LabelFont, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(l_BackgroundRed, l_BackgroundGreen, l_BackgroundBlue, l_BackgroundAlpha));
    ImGui::PushStyleColor(ImGuiCol_Text,     ImVec4(l_TextRed, l_TextGreen, l_TextBlue, l_TextAlpha));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, row.padding);

    for (int i = 0; i < playerCount; ++i)
    {
        if (!OnScreenDisplayPortLabelShown(i))
        {
            continue;
        }
        std::string label = OnScreenDisplayNormalizePortLabelName(l_KailleraPortLabelPlayerNames[static_cast<size_t>(i)], i);
        const float maxTextWidth = std::max(0.0f, portWidth - (8.0f * baseScale));
        float activeFontScale = fontScale;

        const float normalTextWidth = ImGui::CalcTextSize(label.c_str()).x * fontScale;
        if (normalTextWidth > maxTextWidth)
        {
            activeFontScale = compactFontScale;
            label = OnScreenDisplayTruncateToWidth(label, activeFontScale, maxTextWidth);
        }

        const float offsetX = l_KailleraPortLabelCenterOffset720p[static_cast<size_t>(i)] * outputScale720p;
        const float centerX = row.content.x + portWidth * static_cast<float>(i) + (portWidth / 2.0f) + offsetX;
        ImGui::SetNextWindowPos(ImVec2(centerX, row.bottom), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
        ImGui::SetNextWindowSizeConstraints(
            ImVec2(0.0f, 0.0f),
            ImVec2(std::max(1.0f, portWidth - (4.0f * baseScale)), io.DisplaySize.y));
        const std::string windowName = "Kaillera Port Label##" + std::to_string(i);
        ImGui::Begin(windowName.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::SetWindowFontScale(activeFontScale);
        const ImVec2 textPos = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(textPos.x + 1.0f, textPos.y));
        ImGui::Text("%s", label.c_str());
        ImGui::SetCursorPos(textPos);
        ImGui::Text("%s", label.c_str());
        ImGui::SetWindowFontScale(1.0f);
        ImGui::End();
    }

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::PopFont();
}

// The lobby's eye icon (eye-line.svg, on its 24-unit grid), drawn as lines.
static void OnScreenDisplayDrawEye(const ImVec2& center, float size)
{
    const float unit = size / 24.0f;
    const auto at = [&](float x, float y) {
        return ImVec2(center.x + (x - 12.0f) * unit, center.y + (y - 12.0f) * unit);
    };
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    drawList->PathLineTo(at(2.2f, 12.0f));
    drawList->PathBezierCubicCurveTo(at(3.13f, 7.41f), at(7.19f, 4.0f), at(12.0f, 4.0f), 12);
    drawList->PathBezierCubicCurveTo(at(16.81f, 4.0f), at(20.87f, 7.41f), at(21.8f, 12.0f), 12);
    drawList->PathBezierCubicCurveTo(at(20.87f, 16.59f), at(16.81f, 20.0f), at(12.0f, 20.0f), 12);
    drawList->PathBezierCubicCurveTo(at(7.19f, 20.0f), at(3.13f, 16.59f), at(2.2f, 12.0f), 12);
    drawList->_Path.pop_back(); // the first point again
    drawList->PathStroke(color, ImDrawFlags_Closed, 2.0f * unit);
    drawList->AddCircle(center, 3.5f * unit, color, 24, 2.0f * unit);
}

// The live replay's viewer count: the eye, and the number beside it.
static void OnScreenDisplayDrawViewerCount(int count)
{
    const float fontSize = ImGui::GetFontSize();
    const float iconSize = fontSize * 1.1f;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    // level with the digits, wherever the font puts them in its line
    const ImFontGlyph* digit = ImGui::GetFontBaked()->FindGlyph('0');
    const float centerY = pos.y + (digit->Y0 + digit->Y1) * 0.5f;
    OnScreenDisplayDrawEye(ImVec2(pos.x + iconSize * 0.5f, centerY), iconSize);
    ImGui::SetCursorScreenPos(ImVec2(pos.x + iconSize + fontSize * 0.35f, pos.y));
    ImGui::Text("%d", count);
}

// A large message box centered on screen, drawn over everything else. Used for
// the spectate "Stream is buffering..." banner during fast-forward catch-up.
static void OnScreenDisplayRenderCenterMessage(void)
{
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    if (l_CenterMessage.empty())
    {
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    // Size relative to the 4:3 content height, matching the port-label math so it
    // scales with the window. Larger multiplier than port labels — this is a hero
    // banner, not a per-port tag.
    float contentHeight = io.DisplaySize.y;
    if (io.DisplaySize.x <= io.DisplaySize.y * (4.0f / 3.0f))
        contentHeight = io.DisplaySize.x * (3.0f / 4.0f);
    const float baseScale = std::max(1.0f, contentHeight / 240.0f);
    const float fontScale = (baseScale * 9.0f) / (l_BaseFontSize * std::max(l_MessageScale, 0.1f));
    const ImVec2 padding(16.0f * baseScale, 11.0f * baseScale);

    ImGui::PushFont(l_LabelFont, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.66f));
    ImGui::PushStyleColor(ImGuiCol_Text,     ImVec4(l_TextRed, l_TextGreen, l_TextBlue, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * baseScale);

    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::Begin("Stream Buffering Banner", nullptr,
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(fontScale);
    ImGui::Text("%s", l_CenterMessage.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    ImGui::PopFont();
}

static bool OnScreenDisplayLagReportVisible(void)
{
    return !l_LagReportHeadline.empty() && std::chrono::steady_clock::now() < l_LagReportUntil;
}

// The /lagstat panel: a headline, a line of detail and one row per player,
// centered at the top so it stays clear of the message stack's corners.
static void OnScreenDisplayRenderLagReport(void)
{
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    if (!OnScreenDisplayLagReportVisible())
    {
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    float contentHeight = io.DisplaySize.y;
    if (io.DisplaySize.x <= io.DisplaySize.y * (4.0f / 3.0f))
        contentHeight = io.DisplaySize.x * (3.0f / 4.0f);
    const float baseScale = std::max(1.0f, contentHeight / 480.0f);
    const float fontScale = (baseScale * 12.0f) / (l_BaseFontSize * std::max(l_MessageScale, 0.1f));
    const ImVec2 padding(12.0f * baseScale, 9.0f * baseScale);

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.74f));
    ImGui::PushStyleColor(ImGuiCol_Text,     ImVec4(l_TextRed, l_TextGreen, l_TextBlue, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f * baseScale);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(7.0f * baseScale, 1.0f * baseScale));

    const OnScreenDisplayArea area = OnScreenDisplayMessageArea();
    ImGui::SetNextWindowPos(ImVec2(area.x + area.width * 0.5f, area.y + l_MessagePaddingY),
                            ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(area.width - l_MessagePaddingX * 2.0f, io.DisplaySize.y));
    ImGui::Begin("Lag Report", nullptr,
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(fontScale);
    // Sentences wrap at about the table's width rather than stretching the panel.
    const float wrapWidth = std::max(100.0f, std::min(area.width - (l_MessagePaddingX + padding.x) * 2.0f,
                                                      540.0f * baseScale));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrapWidth);
    ImGui::TextUnformatted(l_LagReportHeadline.c_str());
    if (!l_LagReportDetail.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(l_TextRed, l_TextGreen, l_TextBlue, 0.72f));
        ImGui::TextUnformatted(l_LagReportDetail.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    const int columns = l_LagReportTable.empty() ? 0 : static_cast<int>(l_LagReportTable.front().size());
    if (columns > 0 && ImGui::BeginTable("LagReportTable", columns, ImGuiTableFlags_SizingFixedFit))
    {
        for (size_t row = 0; row < l_LagReportTable.size(); row++)
        {
            ImGui::TableNextRow();
            for (int column = 0; column < columns; column++)
            {
                ImGui::TableSetColumnIndex(column);
                const std::vector<std::string>& cells = l_LagReportTable[row];
                const std::string cell = column < static_cast<int>(cells.size()) ? cells[static_cast<size_t>(column)] : std::string();
                if (row == 0)
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(l_TextRed, l_TextGreen, l_TextBlue, 0.6f));
                ImGui::TextUnformatted(cell.c_str());
                if (row == 0)
                    ImGui::PopStyleColor();
            }
        }
        ImGui::EndTable();
    }
    ImGui::SetWindowFontScale(1.0f);
    ImGui::End();

    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

static bool OnScreenDisplayBuildFrame(void);

// The plugin's swapchain render pass isn't handed over, and doesn't need to be:
// a pipeline works in any render pass with the same attachment formats.
static VkRenderPass OnScreenDisplayVulkanCreateRenderPass(const RmgkVulkanOverlayFrame& frame)
{
    const auto createRenderPass = reinterpret_cast<PFN_vkCreateRenderPass>(
        frame.getInstanceProcAddr(frame.instance, "vkCreateRenderPass"));
    l_VulkanDestroyRenderPass = reinterpret_cast<PFN_vkDestroyRenderPass>(
        frame.getInstanceProcAddr(frame.instance, "vkDestroyRenderPass"));
    if (createRenderPass == nullptr || l_VulkanDestroyRenderPass == nullptr)
    {
        return VK_NULL_HANDLE;
    }

    VkAttachmentDescription attachment = {};
    attachment.format = static_cast<VkFormat>(frame.format);
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference color = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    VkRenderPassCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;

    VkRenderPass renderPass = VK_NULL_HANDLE;
    if (createRenderPass(static_cast<VkDevice>(frame.device), &info, nullptr, &renderPass) != VK_SUCCESS)
    {
        return VK_NULL_HANDLE;
    }
    return renderPass;
}

static void OnScreenDisplayVulkanDestroyRenderPass(void)
{
    if (l_VulkanRenderPass != VK_NULL_HANDLE && l_VulkanDestroyRenderPass != nullptr)
    {
        l_VulkanDestroyRenderPass(static_cast<VkDevice>(l_VulkanFrame.device), l_VulkanRenderPass, nullptr);
    }
    l_VulkanRenderPass = VK_NULL_HANDLE;
}

static bool OnScreenDisplayVulkanCreate(const RmgkVulkanOverlayFrame& frame)
{
    if (frame.getInstanceProcAddr == nullptr || frame.instance == nullptr || frame.device == nullptr)
    {
        return false;
    }

    const bool loaded = ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_1,
        [](const char* name, void* userData) -> PFN_vkVoidFunction {
            const RmgkVulkanOverlayFrame* from = static_cast<const RmgkVulkanOverlayFrame*>(userData);
            return reinterpret_cast<PFN_vkVoidFunction>(from->getInstanceProcAddr(from->instance, name));
        }, const_cast<RmgkVulkanOverlayFrame*>(&frame));
    if (!loaded)
    {
        return false;
    }

    l_VulkanFrame = frame;
    l_VulkanRenderPass = OnScreenDisplayVulkanCreateRenderPass(frame);
    if (l_VulkanRenderPass == VK_NULL_HANDLE)
    {
        return false;
    }

    ImGui_ImplVulkan_InitInfo info = {};
    info.ApiVersion = VK_API_VERSION_1_1;
    info.Instance = static_cast<VkInstance>(frame.instance);
    info.PhysicalDevice = static_cast<VkPhysicalDevice>(frame.physicalDevice);
    info.Device = static_cast<VkDevice>(frame.device);
    info.QueueFamily = frame.queueFamily;
    info.Queue = static_cast<VkQueue>(frame.queue);
    // One per font texture alive at once. A texture is replaced whenever the atlas
    // grows (a resize bakes new sizes every frame) and the old one lingers a few frames.
    info.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE * 2;
    info.MinImageCount = 2;
    info.ImageCount = std::max<uint32_t>(2, frame.imageCount);
    info.PipelineInfoMain.RenderPass = l_VulkanRenderPass;
    info.PipelineInfoMain.Subpass = 0;
    info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    if (!ImGui_ImplVulkan_Init(&info))
    {
        OnScreenDisplayVulkanDestroyRenderPass();
        return false;
    }

    l_VulkanReady = true;
    return true;
}

static void OnScreenDisplayVulkanDestroy(void)
{
    if (!l_VulkanReady)
    {
        return;
    }
    ImGui_ImplVulkan_Shutdown();
    OnScreenDisplayVulkanDestroyRenderPass();
    l_VulkanReady = false;
}

static int OnScreenDisplayVulkanPrepare(const RmgkVulkanOverlayFrame* frame)
{
    if (!l_Initialized || !l_VulkanMode || l_VulkanFailed || frame == nullptr ||
        frame->width == 0 || frame->height == 0)
    {
        return 0;
    }

    if (l_VulkanReady && frame->device != l_VulkanFrame.device)
    {
        OnScreenDisplayVulkanDestroy();
    }
    if (!l_VulkanReady && !OnScreenDisplayVulkanCreate(*frame))
    {
        // not every frame: one failure is the answer for this device
        l_VulkanFailed = true;
        return 0;
    }
    if (frame->format != l_VulkanFrame.format)
    {
        // the swapchain came back in another format: same pipeline, new render pass
        const VkRenderPass renderPass = OnScreenDisplayVulkanCreateRenderPass(*frame);
        if (renderPass == VK_NULL_HANDLE)
        {
            return 0;
        }
        ImGui_ImplVulkan_PipelineInfo pipeline = {};
        pipeline.RenderPass = renderPass;
        pipeline.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        ImGui_ImplVulkan_CreateMainPipeline(&pipeline);
        OnScreenDisplayVulkanDestroyRenderPass();
        l_VulkanRenderPass = renderPass;
    }
    l_VulkanFrame = *frame;

    ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(frame->width), static_cast<float>(frame->height));
    if (!OnScreenDisplayBuildFrame())
    {
        return 0;
    }

    // Font glyphs new this frame. The upload goes to the plugin's queue, so it's
    // done here under the plugin's lock, not while the plugin has a render pass open.
    const ImDrawData* drawData = ImGui::GetDrawData();
    bool texturesPending = false;
    if (drawData->Textures != nullptr)
    {
        for (const ImTextureData* texture : *drawData->Textures)
        {
            texturesPending = texturesPending || texture->Status != ImTextureStatus_OK;
        }
    }
    if (texturesPending)
    {
        if (frame->queueLock != nullptr)
        {
            frame->queueLock(frame->userData);
        }
        for (ImTextureData* texture : *drawData->Textures)
        {
            if (texture->Status != ImTextureStatus_OK)
            {
                ImGui_ImplVulkan_UpdateTexture(texture);
            }
        }
        if (frame->queueUnlock != nullptr)
        {
            frame->queueUnlock(frame->userData);
        }
    }
    return 1;
}

static void OnScreenDisplayVulkanDraw(void* commandBuffer)
{
    if (!l_VulkanReady || commandBuffer == nullptr)
    {
        return;
    }
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), static_cast<VkCommandBuffer>(commandBuffer));
}

static void OnScreenDisplayVulkanShutdown(void)
{
    OnScreenDisplayVulkanDestroy();
    l_VulkanFailed = false;
}

//
// Exported Functions
//

bool OnScreenDisplayInit(bool vulkan)
{
    if (l_Initialized)
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();

    if (!vulkan && !ImGui_ImplOpenGL3_Init())
    {
        ImGui::DestroyContext();
        return false;
    }

    l_VulkanMode = vulkan;
    l_VulkanReady = false;
    l_VulkanFailed = false;
    l_FontsDirty = true;
    {
        std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
        l_Initialized = true;
    }
    return true;
}

void OnScreenDisplayShutdown(void)
{
    if (!l_Initialized)
    {
        return;
    }

    if (l_VulkanMode)
    {
        // The plugin asks for the Vulkan side to go before its device does. If it
        // didn't, the device is gone by now and there is nothing left to free.
        if (l_VulkanReady)
        {
            ImGuiIO& io = ImGui::GetIO();
            io.BackendRendererName = nullptr;
            io.BackendRendererUserData = nullptr;
            ImGui::GetPlatformIO().ClearRendererHandlers();
            l_VulkanReady = false;
        }
        l_VulkanRenderPass = VK_NULL_HANDLE;
        l_VulkanMode = false;
    }
    else
    {
        ImGui_ImplOpenGL3_Shutdown();
    }
    ImGui::DestroyContext();
    l_TextFont = nullptr;
    l_LabelFont = nullptr;
    l_BundledFontData.clear();
    l_TextFontData.clear();
    l_LabelFontData.clear();

    if (l_FallbackFontLoad.valid())
    {
        l_FallbackFontLoad.wait();
        l_FallbackFontLoad = {};
    }
    l_FallbackFonts.clear();
    l_FallbackFontsAdded = false;

    {
        // No message can come in from another thread after this.
        std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
        l_Initialized = false;
        l_FallbackFontsWanted.store(false, std::memory_order_relaxed);
        l_MessageQueue.clear();
        l_InputPromptActive = false;
        l_InputPrompt.clear();
    }
    l_KailleraChatEnabled = true;
    {
        std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
        l_KailleraPortLabelPlayerCount = 0;
        l_KailleraPortLabelPlayerNames = {};
        l_KailleraPortLabelsNamed = false;
        l_CenterMessage.clear();
    }
    l_ViewerCount = -1;
    l_RenderingPaused = false;
}

void OnScreenDisplayLoadOverlayVisibility(void)
{
    std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
    l_Enabled         = CoreSettingsGetBoolValue(SettingsID::GUI_OnScreenDisplayEnabled);
    l_KailleraPortLabelsEnabled = CoreSettingsGetBoolValue(SettingsID::GUI_OnScreenDisplayKailleraPortLabels);
    l_LiveReplayStatusEnabled = CoreSettingsGetBoolValue(SettingsID::GUI_OnScreenDisplayLiveReplayStatus);
}

void OnScreenDisplayLoadSettings(void)
{
    OnScreenDisplayLoadOverlayVisibility();
    l_KailleraChatEnabled = CoreSettingsGetBoolValue(SettingsID::GUI_OnScreenDisplayChatEnabled);
    l_MessagePosition = CoreSettingsGetIntValue(SettingsID::GUI_OnScreenDisplayLocation);
    l_MessagePaddingX = CoreSettingsGetIntValue(SettingsID::GUI_OnScreenDisplayPaddingX);
    l_MessagePaddingY = CoreSettingsGetIntValue(SettingsID::GUI_OnScreenDisplayPaddingY);
    l_MessageDuration = CoreSettingsGetIntValue(SettingsID::GUI_OnScreenDisplayDuration);
    // The picture's shape comes from the graphics plugin's own settings, so a
    // change there shows from the next game (or the next save of these settings).
    l_AlignToPicture = CoreSettingsGetBoolValue(SettingsID::GUI_OnScreenDisplayAlignToPicture);
    l_PictureAspect = CorePluginsGetGfxPictureAspect();
    CoreRomHeader rom{};
    l_SmashBorder = l_AlignToPicture && l_PictureAspect >= 0.0f && CoreGetCurrentRomHeader(rom) &&
                    (rom.GameID == "NALE" || rom.GameID == "NALJ" || rom.Name.rfind("SMASH REMIX", 0) == 0);
    float newMessageScale = CoreSettingsGetFloatValue(SettingsID::GUI_OnScreenDisplayScale);
    if (newMessageScale <= 0.1f)
    {
        newMessageScale = 1.0f;
    }
    if (std::abs(newMessageScale - l_MessageScale) > 0.001f)
    {
        l_MessageScale = newMessageScale;
        l_FontsDirty = true;
    }
    int maxChatMessages = CoreSettingsGetIntValue(SettingsID::GUI_OnScreenDisplayMaxMessages);
    if (maxChatMessages < 1)
    {
        maxChatMessages = 1;
    }
    l_KailleraChatMaxMessages = static_cast<size_t>(maxChatMessages);
    if (!l_KailleraChatEnabled)
    {
        l_InputPromptActive = false;
        l_InputPrompt.clear();
        for (auto it = l_MessageQueue.begin(); it != l_MessageQueue.end();)
        {
            if (it->type == OnScreenDisplayMessageType::Chat)
            {
                it = l_MessageQueue.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    std::vector<int> backgroundColor = CoreSettingsGetIntListValue(SettingsID::GUI_OnScreenDisplayBackgroundColor);
    std::vector<int> textColor       = CoreSettingsGetIntListValue(SettingsID::GUI_OnScreenDisplayTextColor);
    if (backgroundColor.size() == 4)
    {
        l_BackgroundRed   = backgroundColor.at(0) / 255.0f;
        l_BackgroundGreen = backgroundColor.at(1) / 255.0f;
        l_BackgroundBlue  = backgroundColor.at(2) / 255.0f;
        l_BackgroundAlpha = backgroundColor.at(3) / 255.0f;
    }
    if (textColor.size() == 4)
    {
        l_TextRed   = textColor.at(0) / 255.0f;
        l_TextGreen = textColor.at(1) / 255.0f;
        l_TextBlue  = textColor.at(2) / 255.0f;
        l_TextAlpha = textColor.at(3) / 255.0f;
    }

    OnScreenDisplayEnforceQueueLimitWithFade(std::chrono::high_resolution_clock::now());
}

bool OnScreenDisplaySetDisplaySize(int width, int height)
{
    if (!l_Initialized)
    {
        return false;
    }

    ImGuiIO& io    = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2((float)width, (float)height);
    return true;
}

void OnScreenDisplaySetMessage(std::string message)
{
    std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
    if (!l_Initialized)
    {
        return;
    }

    if (message.empty())
    {
        for (auto it = l_MessageQueue.begin(); it != l_MessageQueue.end();)
        {
            if (it->type == OnScreenDisplayMessageType::System)
            {
                it = l_MessageQueue.erase(it);
            }
            else
            {
                ++it;
            }
        }
        return;
    }

    OnScreenDisplayCheckFallbackFonts(message);
    l_MessageQueue.push_back({std::move(message), std::chrono::high_resolution_clock::now(), OnScreenDisplayMessageType::System});
    OnScreenDisplayEnforceQueueLimitWithFade(std::chrono::high_resolution_clock::now());
}

void OnScreenDisplaySetKailleraChatMessage(std::string message)
{
    std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
    if (!l_Initialized)
    {
        return;
    }

    if (message.empty())
    {
        for (auto it = l_MessageQueue.begin(); it != l_MessageQueue.end();)
        {
            if (it->type == OnScreenDisplayMessageType::Chat)
            {
                it = l_MessageQueue.erase(it);
            }
            else
            {
                ++it;
            }
        }
        return;
    }

    if (!l_KailleraChatEnabled)
    {
        return;
    }

    OnScreenDisplayDropVariationSelectors(message);
    OnScreenDisplayCheckFallbackFonts(message);
    l_MessageQueue.push_back({std::move(message), std::chrono::high_resolution_clock::now(), OnScreenDisplayMessageType::Chat});
    OnScreenDisplayEnforceQueueLimitWithFade(std::chrono::high_resolution_clock::now());
}

void OnScreenDisplaySetKailleraChatEnabled(bool enabled)
{
    std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
    l_KailleraChatEnabled = enabled;
    if (enabled)
    {
        return;
    }

    l_InputPromptActive = false;
    l_InputPrompt.clear();

    for (auto it = l_MessageQueue.begin(); it != l_MessageQueue.end();)
    {
        if (it->type == OnScreenDisplayMessageType::Chat)
        {
            it = l_MessageQueue.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void OnScreenDisplaySetKailleraChatMessageImmediate(std::string message)
{
    std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
    if (!l_Initialized)
    {
        return;
    }

    if (message.empty())
    {
        for (auto it = l_MessageQueue.begin(); it != l_MessageQueue.end();)
        {
            if (it->type == OnScreenDisplayMessageType::Chat)
            {
                it = l_MessageQueue.erase(it);
            }
            else
            {
                ++it;
            }
        }
        return;
    }

    if (!l_KailleraChatEnabled)
    {
        return;
    }

    OnScreenDisplayDropVariationSelectors(message);
    OnScreenDisplayCheckFallbackFonts(message);
    l_MessageQueue.push_back({std::move(message), std::chrono::high_resolution_clock::now(), OnScreenDisplayMessageType::Chat, true});
    OnScreenDisplayEnforceQueueLimitWithFade(std::chrono::high_resolution_clock::now());
}

void OnScreenDisplaySetInputPrompt(std::string message)
{
    std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);
    if (!l_Initialized)
    {
        return;
    }

    if (message.empty() || !l_KailleraChatEnabled)
    {
        l_InputPromptActive = false;
        l_InputPrompt.clear();
        return;
    }

    OnScreenDisplayDropVariationSelectors(message);
    OnScreenDisplayCheckFallbackFonts(message);
    l_InputPromptActive = true;
    l_InputPrompt = std::move(message);
}

static bool OnScreenDisplayAnyPortNamed(const std::array<std::string, 4>& playerNames)
{
    return std::any_of(playerNames.begin(), playerNames.end(),
                       [](const std::string& name) { return !name.empty(); });
}

void OnScreenDisplaySetKailleraPortLabels(int playerCount, const std::array<std::string, 4>& playerNames)
{
    for (const std::string& name : playerNames)
    {
        OnScreenDisplayCheckFallbackFonts(name);
    }
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    l_KailleraPortLabelPlayerCount = std::clamp(playerCount, 0, 4);
    l_KailleraPortLabelPlayerNames = playerNames;
    l_KailleraPortLabelsNamed = OnScreenDisplayAnyPortNamed(playerNames);
}

void OnScreenDisplaySetKailleraPortLabelNames(const std::array<std::string, 4>& playerNames)
{
    for (const std::string& name : playerNames)
    {
        OnScreenDisplayCheckFallbackFonts(name);
    }
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    l_KailleraPortLabelPlayerNames = playerNames;
    l_KailleraPortLabelsNamed = l_KailleraPortLabelsNamed || OnScreenDisplayAnyPortNamed(playerNames);
}

void OnScreenDisplayClearKailleraPortLabels(void)
{
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    l_KailleraPortLabelPlayerCount = 0;
    l_KailleraPortLabelPlayerNames = {};
    l_KailleraPortLabelsNamed = false;
}

void OnScreenDisplaySetCenterMessage(const std::string& message)
{
    OnScreenDisplayCheckFallbackFonts(message);
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    l_CenterMessage = message;
}

void OnScreenDisplaySetLagReport(const std::string& headline, const std::string& detail,
                                 const std::vector<std::vector<std::string>>& table, int seconds)
{
    // Japanese labels and non-Latin names need the system fonts.
    OnScreenDisplayCheckFallbackFonts(headline);
    OnScreenDisplayCheckFallbackFonts(detail);
    for (const std::vector<std::string>& row : table)
    {
        for (const std::string& cell : row)
        {
            OnScreenDisplayCheckFallbackFonts(cell);
        }
    }
    std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
    l_LagReportHeadline = seconds > 0 ? headline : std::string();
    l_LagReportDetail = detail;
    l_LagReportTable = table;
    l_LagReportUntil = std::chrono::steady_clock::now() + std::chrono::seconds(std::max(seconds, 0));
}

void OnScreenDisplaySetViewerCount(int count)
{
    // Kept even before the overlay starts: a spectator may receive the first
    // count before the streamed game has launched.
    l_ViewerCount = count;
}

const RmgkVulkanOverlayHooks* OnScreenDisplayGetVulkanHooks(void)
{
    static const RmgkVulkanOverlayHooks hooks = {
        &OnScreenDisplayVulkanPrepare, &OnScreenDisplayVulkanDraw, &OnScreenDisplayVulkanShutdown
    };
    return &hooks;
}

void OnScreenDisplayRender(void)
{
    if (l_VulkanMode)
    {
        return;
    }
    if (OnScreenDisplayBuildFrame())
    {
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }
}

// Lays this frame's OSD out. False when there is nothing to show, and then
// there is no frame to draw.
static bool OnScreenDisplayBuildFrame(void)
{
    if (!l_Initialized || l_RenderingPaused)
    {
        return false;
    }
    std::lock_guard<std::mutex> queueLock(l_MessageQueueMutex);

    const auto currentTime = std::chrono::high_resolution_clock::now();
    OnScreenDisplayPruneCompletedOverflowEvictions(currentTime);

    const float visibleDurationSeconds = static_cast<float>(std::max(l_MessageDuration, 0));

    auto getMessageAgeSeconds = [&currentTime](const OnScreenDisplayMessageEntry& entry) -> float
    {
        return std::chrono::duration<float>(currentTime - entry.time).count();
    };

    auto getMessageFadeAlpha = [&](float ageSeconds) -> float
    {
        if (l_InputPromptActive || ageSeconds <= visibleDurationSeconds)
        {
            return 1.0f;
        }

        const float fadeProgress = (ageSeconds - visibleDurationSeconds) / l_MessageFadeoutDurationSeconds;
        return OnScreenDisplayEaseInFadeOutAlpha(fadeProgress);
    };

    auto getMessageSlideProgress = [](float ageSeconds) -> float
    {
        const float slideProgress = ageSeconds / l_MessageSlideInDurationSeconds;
        return OnScreenDisplayEaseOutCubic(slideProgress);
    };

    auto getOverflowFadeAlpha = [&currentTime](const OnScreenDisplayMessageEntry& entry) -> float
    {
        const float evictProgress = OnScreenDisplayGetOverflowEvictProgress(entry, currentTime);
        return OnScreenDisplayEaseInFadeOutAlpha(evictProgress);
    };

    bool hasVisibleQueueMessage = false;
    for (const auto& messageEntry : l_MessageQueue)
    {
        const float alpha = getMessageFadeAlpha(getMessageAgeSeconds(messageEntry)) * getOverflowFadeAlpha(messageEntry);
        if (alpha > 0.0f &&
            (messageEntry.type != OnScreenDisplayMessageType::Chat || l_KailleraChatEnabled))
        {
            hasVisibleQueueMessage = true;
            break;
        }
    }

    const int viewerCount = l_ViewerCount;
    bool hasPortLabels = false;
    bool hasCenterMessage = false;
    bool hasLagReport = false;
    {
        std::lock_guard<std::mutex> lock(l_KailleraOverlayMutex);
        hasPortLabels = OnScreenDisplayAnyPortLabelShown();
        hasCenterMessage = !l_CenterMessage.empty();
        hasLagReport = OnScreenDisplayLagReportVisible();
    }
    const bool hasLiveReplayStatus = l_LiveReplayStatusEnabled && viewerCount >= 0;
    const bool hasMessages = l_Enabled && (hasVisibleQueueMessage || l_InputPromptActive ||
                                           hasPortLabels || hasCenterMessage || hasLiveReplayStatus ||
                                           hasLagReport);

    if (!hasMessages)
    {
        return false;
    }

    OnScreenDisplayUpdateFonts();
    if (l_VulkanMode)
    {
        ImGui_ImplVulkan_NewFrame();
    }
    else
    {
        ImGui_ImplOpenGL3_NewFrame();
    }
    ImGui::NewFrame();
    
    const OnScreenDisplayArea area = OnScreenDisplayMessageArea();
    float maxWrapWidth = area.width - (l_MessagePaddingX * 2.0f);
    if (maxWrapWidth < 0.0f)
    {
        maxWrapWidth = 0.0f;
    }

    size_t visibleQueueCount = l_KailleraChatMaxMessages;
    if (l_InputPromptActive && visibleQueueCount > 0)
    {
        visibleQueueCount -= 1;
    }
    const size_t overflowVisibleCount = std::count_if(l_MessageQueue.begin(), l_MessageQueue.end(),
        [&getOverflowFadeAlpha](const OnScreenDisplayMessageEntry& entry) {
            return entry.overflowEvicting && getOverflowFadeAlpha(entry) > 0.0f;
        });
    visibleQueueCount += overflowVisibleCount;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(l_BackgroundRed, l_BackgroundGreen, l_BackgroundBlue, l_BackgroundAlpha));
    ImGui::PushStyleColor(ImGuiCol_Text,     ImVec4(l_TextRed, l_TextGreen, l_TextBlue, l_TextAlpha));

    float baseX = 0.0f;
    float baseY = 0.0f;
    ImVec2 pivot(0.0f, 0.0f);
    switch (l_MessagePosition)
    {
    default:
    case 0: // left bottom
        baseX = area.x + l_MessagePaddingX;
        baseY = area.y + area.height - l_MessagePaddingY;
        pivot = ImVec2(0.0f, 1.0f);
        break;
    case 1: // left top
        baseX = area.x + l_MessagePaddingX;
        baseY = area.y + l_MessagePaddingY;
        pivot = ImVec2(0.0f, 0.0f);
        break;
    case 2: // right top
        baseX = area.x + area.width - l_MessagePaddingX;
        baseY = area.y + l_MessagePaddingY;
        pivot = ImVec2(1.0f, 0.0f);
        break;
    case 3: // right bottom
        baseX = area.x + area.width - l_MessagePaddingX;
        baseY = area.y + area.height - l_MessagePaddingY;
        pivot = ImVec2(1.0f, 1.0f);
        break;
    }

    // ImGui stacks windows by when each was first created, not by draw order, and
    // NoBringToFrontOnFocus creates a window behind all the others. Port labels
    // keep that flag and chat and the prompt don't, which puts chat on top however
    // the two came to be created.
    const ImGuiWindowFlags chatWindowFlags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;

    const bool anchorBottom = (l_MessagePosition == 0 || l_MessagePosition == 3);
    if (anchorBottom && hasPortLabels)
    {
        // clear of the port labels
        const OnScreenDisplayPortLabelRow row = OnScreenDisplayGetPortLabelRow();
        baseY = std::min(baseY, row.top - 2.0f * row.baseScale);
    }
    const float stackSpacingFactor = 1.5f;
    float offsetY = 0.0f;
    int messageIndex = 0;

    if (hasLiveReplayStatus)
    {
        // The live audience badge has a stable home independent of the user's
        // ordinary notification/chat anchor.
        ImGui::SetNextWindowPos(ImVec2(area.x + l_MessagePaddingX, area.y + l_MessagePaddingY),
                                ImGuiCond_Always, ImVec2(0.0f, 0.0f));
        ImGui::PushFont(l_LabelFont, 0.0f);
        ImGui::Begin("OSD Live Replay", nullptr,
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing);
        OnScreenDisplayDrawViewerCount(viewerCount);
        const ImVec2 windowSize = ImGui::GetWindowSize();
        ImGui::End();
        ImGui::PopFont();
        // Stack ordinary top-left messages beneath the persistent badge. Other
        // configured anchors have their own space and need no offset.
        if (l_MessagePosition == 1)
            offsetY += windowSize.y * stackSpacingFactor;
    }

    if (l_InputPromptActive)
    {
        const float posY = anchorBottom ? (baseY - offsetY) : (baseY + offsetY);
        ImGui::SetNextWindowPos(ImVec2(baseX, posY), ImGuiCond_Always, pivot);

        ImGui::Begin("OSD Input", nullptr, chatWindowFlags);
        if (maxWrapWidth > 0.0f)
        {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + maxWrapWidth);
        }
        ImGui::Text("%s", l_InputPrompt.c_str());
        if (maxWrapWidth > 0.0f)
        {
            ImGui::PopTextWrapPos();
        }
        const ImVec2 windowSize = ImGui::GetWindowSize();
        ImGui::End();

        offsetY += windowSize.y * stackSpacingFactor;
    }

    size_t renderedQueueCount = 0;
    for (auto messageIter = l_MessageQueue.rbegin(); messageIter != l_MessageQueue.rend(); ++messageIter, ++messageIndex)
    {
        if (renderedQueueCount >= visibleQueueCount)
        {
            break;
        }
        if (messageIter->type == OnScreenDisplayMessageType::Chat && !l_KailleraChatEnabled)
        {
            continue;
        }

        const float messageAgeSeconds = getMessageAgeSeconds(*messageIter);
        const float overflowFadeAlpha = getOverflowFadeAlpha(*messageIter);
        const float messageAlpha = getMessageFadeAlpha(messageAgeSeconds) * overflowFadeAlpha;
        if (messageAlpha <= 0.0f)
        {
            continue;
        }

        const float slideProgress = messageIter->skipSlideIn ? 1.0f : getMessageSlideProgress(messageAgeSeconds);
        float messageHeight = messageIter->lastWindowHeight;
        if (messageHeight <= 0.0f)
        {
            const ImGuiStyle& style = ImGui::GetStyle();
            messageHeight = ImGui::GetFontSize() + (style.WindowPadding.y * 2.0f);
        }
        const float slideOffsetY = (1.0f - slideProgress) * messageHeight;
        const float animatedOffsetY = offsetY - slideOffsetY;
        const float posY = anchorBottom ? (baseY - animatedOffsetY) : (baseY + animatedOffsetY);
        ImGui::SetNextWindowPos(ImVec2(baseX, posY), ImGuiCond_Always, pivot);

        const std::string windowName = "OSD Message##" + std::to_string(messageIndex);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, messageAlpha);
        ImGui::Begin(windowName.c_str(), nullptr, chatWindowFlags);
        if (maxWrapWidth > 0.0f)
        {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + maxWrapWidth);
        }
        ImGui::Text("%s", messageIter->message.c_str());
        if (maxWrapWidth > 0.0f)
        {
            ImGui::PopTextWrapPos();
        }
        const ImVec2 windowSize = ImGui::GetWindowSize();
        messageIter->lastWindowHeight = windowSize.y;
        ImGui::End();
        ImGui::PopStyleVar();

        const float stackContribution = windowSize.y * stackSpacingFactor * std::min(slideProgress, messageAlpha);
        offsetY += stackContribution;
        renderedQueueCount++;
    }

    ImGui::PopStyleColor(2);

    OnScreenDisplayRenderKailleraPortLabels();
    OnScreenDisplayRenderLagReport();
    OnScreenDisplayRenderCenterMessage();

    ImGui::Render();
    return true;
}

void OnScreenDisplayPause(void)
{
    l_RenderingPaused = true;
}

void OnScreenDisplayResume(void)
{
    l_RenderingPaused = false;
}
