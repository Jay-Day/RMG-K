/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define CORE_INTERNAL
#include "rmgk_matchreport.hpp"
#include "rmgk_logwriter.hpp"

#include "Config.hpp"
#include "Directories.hpp"
#include "GameFixes.hpp"
#include "GameOptions.hpp"
#include "Library.hpp"
#include "NetplaySave.hpp"
#include "Plugins.hpp"
#include "RomHeader.hpp"
#include "RomSettings.hpp"
#include "Settings.hpp"
#include "Version.hpp"

#ifdef RMGK_HAVE_P2P_TRANSPORT
#include "n02_client.h"
extern char recording_player_names[4][32];
#endif

#if defined(__has_include) && __has_include(<minizip/zip.h>)
#include <minizip/zip.h>
#ifdef _WIN32
#include <minizip/iowin32.h>
#endif
#else
#include <zip.h>
#ifdef _WIN32
#include <iowin32.h>
#endif
#endif
#ifndef ZNGLIB_H_
// older minizip versions don't include it themselves (see Archive.cpp)
#include <zlib.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <share.h>
#include <windows.h>
#else
#include <sys/file.h>
#include <sys/utsname.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace
{
constexpr size_t kReportsKept = 50;
// A match's replay waits in memory until its session starts, this much at most.
// Room for a late joiner's state.
constexpr size_t kMaxReplayWaiting = 32u << 20;

// The files that only exist for the report.
constexpr const char* kStatesFile = "states.bin";
constexpr const char* kReplayFile = "replay.krec";
constexpr const char* kEventsFile = "events.txt";

std::atomic<bool> l_Wanted{false};

std::mutex l_MatchMutex; // guards everything up to the blank line
bool l_Running = false;
std::FILE* l_Note = nullptr; // open, and so locked, until the match is finished
std::filesystem::path l_LogDirectory;
std::string l_LogPrefix;
std::string l_GraphicsCard, l_GraphicsDriver, l_Screen;

std::mutex l_ReplayMutex; // guards the next two
std::filesystem::path l_ReplayPath;
std::string l_ReplayWaiting;

std::mutex l_WorkMutex; // guards the next four
std::thread* l_Worker = nullptr;
bool l_WorkerRunning = false;
std::vector<std::FILE*> l_FinishedNotes;
std::vector<std::filesystem::path> l_WorkDirectories;
std::condition_variable l_WorkDone; // the worker has nothing left

// How long closing RMG-K waits for reports. The next start makes the rest.
constexpr auto kShutdownWait = std::chrono::seconds(3);
std::atomic<bool> l_GiveUp{false};

std::string now_text(const char* format)
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char text[64];
    std::strftime(text, sizeof(text), format, &local);
    return text;
}

std::string to_utf8(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::filesystem::path from_utf8(const std::string& text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string one_line(std::string text)
{
    std::replace(text.begin(), text.end(), '\n', ' ');
    std::replace(text.begin(), text.end(), '\r', ' ');
    return text;
}

// Opens the note so that no other process can write it, or open it this way,
// until it is closed. The lock also goes when the process ends.
std::FILE* open_locked(const std::filesystem::path& path, const char* mode)
{
#ifdef _WIN32
    const std::wstring wideMode(mode, mode + std::strlen(mode));
    return _wfsopen(path.wstring().c_str(), wideMode.c_str(), _SH_DENYWR);
#else
    std::FILE* file = std::fopen(path.c_str(), mode);
    if (file != nullptr && flock(fileno(file), LOCK_EX | LOCK_NB) != 0)
    {
        std::fclose(file);
        return nullptr;
    }
    return file;
#endif
}

// "Mario Tennis (U) [!]" -> "MarioTennis"
std::string file_safe_game(std::string name)
{
    const size_t cut = name.find_first_of("([");
    if (cut != std::string::npos)
    {
        name.erase(cut);
    }
    std::string out;
    for (const char c : name)
    {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
        {
            out += c;
        }
    }
    if (out.size() > 40)
    {
        out.resize(40);
    }
    return out;
}


//
// This PC
//

#ifdef _WIN32
std::string registry_text(const wchar_t* key, const wchar_t* name)
{
    wchar_t text[256] = {};
    DWORD size = sizeof(text) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS)
    {
        return std::string();
    }
    return to_utf8(std::filesystem::path(text));
}

unsigned long registry_number(const wchar_t* key, const wchar_t* name)
{
    DWORD value = 0, size = sizeof(value);
    RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value;
}
#else
// The value of the first "name : value" line.
std::string proc_value(const char* path, const char* name)
{
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line))
    {
        const size_t colon = line.find(':');
        if (line.rfind(name, 0) == 0 && colon != std::string::npos)
        {
            const size_t start = line.find_first_not_of(" \t", colon + 1);
            return start == std::string::npos ? std::string() : line.substr(start);
        }
    }
    return std::string();
}
#endif

std::string processor_text()
{
#ifdef _WIN32
    std::string name = registry_text(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
#elif defined(__APPLE__)
    char brand[128] = {0};
    size_t brandSize = sizeof(brand) - 1;
    std::string name = sysctlbyname("machdep.cpu.brand_string", brand, &brandSize, nullptr, 0) == 0 ? brand : "";
#else
    std::string name = proc_value("/proc/cpuinfo", "model name");
#endif
    while (!name.empty() && name.back() == ' ')
    {
        name.pop_back();
    }
    return (name.empty() ? "unknown" : name) + ", " + std::to_string(std::thread::hardware_concurrency()) + " threads";
}

std::string memory_text()
{
    char text[96];
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status))
    {
        return "unknown";
    }
    std::snprintf(text, sizeof(text), "%.1f GB, %.1f GB free when the match started",
        static_cast<double>(status.ullTotalPhys) / 1073741824.0, static_cast<double>(status.ullAvailPhys) / 1073741824.0);
#elif defined(__APPLE__)
    uint64_t total = 0;
    size_t totalSize = sizeof(total);
    if (sysctlbyname("hw.memsize", &total, &totalSize, nullptr, 0) != 0)
    {
        return "unknown";
    }
    // free and inactive pages, the closest to Linux's MemAvailable
    vm_statistics64_data_t vm{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    vm_size_t pageSize = 0;
    double available = 0.0;
    if (host_page_size(mach_host_self(), &pageSize) == KERN_SUCCESS &&
        host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS)
    {
        available = (static_cast<double>(vm.free_count) + static_cast<double>(vm.inactive_count)) *
            static_cast<double>(pageSize);
    }
    std::snprintf(text, sizeof(text), "%.1f GB, %.1f GB free when the match started",
        static_cast<double>(total) / 1073741824.0, available / 1073741824.0);
#else
    std::snprintf(text, sizeof(text), "%.1f GB, %.1f GB free when the match started",
        std::atof(proc_value("/proc/meminfo", "MemTotal").c_str()) / 1048576.0,
        std::atof(proc_value("/proc/meminfo", "MemAvailable").c_str()) / 1048576.0);
#endif
    return text;
}

std::string system_text()
{
#ifdef _WIN32
    const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    const std::string build = registry_text(key, L"CurrentBuildNumber");
    // Windows 11 still calls itself Windows 10 in the registry.
    return std::string(std::atoi(build.c_str()) >= 22000 ? "Windows 11 " : "Windows 10 or older ") +
        registry_text(key, L"DisplayVersion") + ", build " + build + "." + std::to_string(registry_number(key, L"UBR"));
#elif defined(__APPLE__)
    char version[64] = {0};
    size_t versionSize = sizeof(version) - 1;
    utsname name{};
    const std::string machine = uname(&name) == 0 ? std::string(" (") + name.machine + ")" : std::string();
    return sysctlbyname("kern.osproductversion", version, &versionSize, nullptr, 0) == 0
        ? "macOS " + std::string(version) + machine : "macOS" + machine;
#else
    utsname name{};
    return uname(&name) == 0 ? std::string(name.sysname) + " " + name.release : "unknown";
#endif
}

std::string power_text()
{
#ifdef _WIN32
    SYSTEM_POWER_STATUS status{};
    if (!GetSystemPowerStatus(&status) || status.ACLineStatus > 1)
    {
        return "unknown";
    }
    return status.ACLineStatus == 0 ? "on battery" : "plugged in";
#else
    return "unknown";
#endif
}

//
// Settings
//

// Folders can have the player's name in them, so a path keeps only its last part.
std::string without_folders(const std::string& line)
{
    const size_t value = line.find_first_not_of(" \"", line.find('=') + 1);
    const size_t slash = line.find_last_of("/\\");
    return value == std::string::npos || slash == std::string::npos || slash < value
        ? line : line.substr(0, value) + line.substr(slash + 1);
}

// The settings of these sections, one "section: key = value" line each.
// Paths, input and network settings are left out.
void list_settings(const std::filesystem::path& path, const std::vector<std::pair<std::string, std::string>>& sections,
    std::vector<std::string>& out)
{
    std::ifstream file(path);
    std::string line, section;
    while (std::getline(file, line))
    {
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#' || line[0] == ';')
        {
            continue;
        }
        if (line[0] == '[')
        {
            section.clear();
            for (const auto& [name, label] : sections)
            {
                if (line == "[" + name + "]")
                {
                    section = label;
                }
            }
            continue;
        }
        if (section.empty() || line.find('=') == std::string::npos || line.find("Path") != std::string::npos ||
            line.find("deviceName") != std::string::npos || line.rfind("hotkeys", 0) == 0 || line.rfind("font", 0) == 0)
        {
            continue;
        }
        out.push_back(section + ": " + without_folders(line));
    }
}

std::vector<std::string> settings_lines()
{
    std::vector<std::string> out;
#if defined(_WIN32) && defined(NETPLAY)
    // As it is in this run: a change of the setting takes a restart (CoreInit).
    const char* enhancedFrameBuffer = std::getenv("RMGK_FBSPLIT");
    out.push_back(std::string("Enhanced frame buffer: ") +
        (enhancedFrameBuffer != nullptr && enhancedFrameBuffer[0] == '1' ? "on" : "off"));
#endif
    const std::filesystem::path directory = CoreGetUserConfigDirectory();
    list_settings(directory / "mupen64plus.cfg",
        {{"Core", "Core"}, {"Rosalie's Mupen GUI Rollback", "Rollback"}, {"Rosalie's Mupen GUI Core Overlay", "Overlay"},
         {"Rosalie's Mupen GUI - Audio Plugin", "Audio"}, {"Rsp-HLE", "RSP HLE"}, {"Video-Parallel", "ParaLLEl"},
         {"Video-AngrylionPlus", "Angrylion"}}, out);
    CorePlugin plugin;
    if (CorePluginsGetCurrent(CorePluginType::Gfx, plugin) && plugin.File.find("GLideN64") != std::string::npos)
    {
        std::ifstream file(directory / "GLideN64.ini");
        std::string line, profile = "User";
        while (std::getline(file, line))
        {
            if (line.rfind("profile=", 0) == 0)
            {
                profile = line.substr(8);
                break;
            }
        }
        if (!profile.empty() && profile.back() == '\r')
        {
            profile.pop_back();
        }
        list_settings(directory / "GLideN64.ini", {{profile, "GLideN64"}}, out);
    }
    return out;
}

//
// Masking
//

// IPv4 and IPv6 addresses become ip1, ip2, ... (the same address the same
// token in every file of one zip; loopback and unspecified ones stay), the
// user's profile folder becomes %USERPROFILE% and any other
// "Users/<name>" or "home/<name>" folder name becomes <user>.
class Masker
{
public:
    Masker()
    {
        for (const char* name : {"USERPROFILE", "HOME"})
        {
            const char* value = std::getenv(name);
            if (value == nullptr || std::strlen(value) < 4)
            {
                continue;
            }
            std::string path = value;
            while (!path.empty() && (path.back() == '\\' || path.back() == '/'))
            {
                path.pop_back();
            }
            std::string slashes = path, backslashes = path;
            std::replace(slashes.begin(), slashes.end(), '\\', '/');
            std::replace(backslashes.begin(), backslashes.end(), '/', '\\');
            m_Profiles.push_back(lower(backslashes));
            m_Profiles.push_back(lower(slashes));
        }
    }

    std::string mask(const std::string& in)
    {
        return mask_users(mask_profiles(mask_ips(in)));
    }

private:
    static std::string lower(std::string text)
    {
        for (char& c : text)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return text;
    }

    static bool is_digit(char c)
    {
        return c >= '0' && c <= '9';
    }

    static bool is_hex(char c)
    {
        return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    static bool is_word(char c)
    {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    }

    std::string token(const std::string& address)
    {
        auto it = m_Ips.find(address);
        if (it == m_Ips.end())
        {
            it = m_Ips.emplace(address, "ip" + std::to_string(m_Ips.size() + 1)).first;
        }
        return it->second;
    }

    // a.b.c.d at i (not part of a longer dotted number); its length or 0
    static size_t ipv4_at(const std::string& s, size_t i)
    {
        if (i > 0 && (is_word(s[i - 1]) || s[i - 1] == '.'))
        {
            return 0;
        }
        size_t at = i;
        for (int part = 0; part < 4; part++)
        {
            size_t digits = 0;
            int value = 0;
            while (at < s.size() && is_digit(s[at]) && digits < 4)
            {
                value = value * 10 + (s[at] - '0');
                at++;
                digits++;
            }
            if (digits == 0 || digits > 3 || value > 255)
            {
                return 0;
            }
            if (part < 3)
            {
                if (at >= s.size() || s[at] != '.')
                {
                    return 0;
                }
                at++;
            }
        }
        if (at < s.size() && (is_word(s[at]) || (s[at] == '.' && at + 1 < s.size() && is_digit(s[at + 1]))))
        {
            return 0;
        }
        return at - i;
    }

    std::string mask_ips(const std::string& s)
    {
        std::string out;
        out.reserve(s.size());
        size_t i = 0;
        while (i < s.size())
        {
            const char c = s[i];
            if (is_digit(c))
            {
                const size_t n = ipv4_at(s, i);
                if (n > 0)
                {
                    const std::string address = s.substr(i, n);
                    const bool keep = address.rfind("127.", 0) == 0 || address == "0.0.0.0" || address == "255.255.255.255";
                    out += keep ? address : token(address);
                    i += n;
                    continue;
                }
            }
            if ((is_hex(c) || c == ':') && (i == 0 || !is_word(s[i - 1])))
            {
                // an IPv6 address: hex digits and colons, at least three colons
                // or a "::", one hex digit at least (a time has two colons)
                size_t end = i;
                int colons = 0;
                bool hex = false;
                while (end < s.size() && (is_hex(s[end]) || s[end] == ':' || (s[end] == '.' && colons >= 2)))
                {
                    colons += s[end] == ':' ? 1 : 0;
                    hex = hex || is_hex(s[end]);
                    end++;
                }
                // a colon after it belongs to the text ("0:58:12: player 2...")
                if (end - i >= 2 && s[end - 1] == ':' && s[end - 2] != ':')
                {
                    end--;
                    colons--;
                }
                const std::string run = s.substr(i, end - i);
                const bool wordAfter = end < s.size() && is_word(s[end]);
                if (!wordAfter && hex && run.size() >= 3 &&
                    (colons >= 3 || run.find("::") != std::string::npos) && run != "::1" && run != "::")
                {
                    out += token(run);
                    i = end;
                    continue;
                }
                if (end > i)
                {
                    out += run;
                    i = end;
                    continue;
                }
            }
            out += c;
            i++;
        }
        return out;
    }

    std::string mask_profiles(const std::string& s)
    {
        if (m_Profiles.empty())
        {
            return s;
        }
        const std::string low = lower(s);
        std::string out;
        out.reserve(s.size());
        size_t i = 0;
        while (i < s.size())
        {
            bool hit = false;
            for (const std::string& profile : m_Profiles)
            {
                if (low.compare(i, profile.size(), profile) == 0)
                {
                    out += "%USERPROFILE%";
                    i += profile.size();
                                hit = true;
                    break;
                }
            }
            if (!hit)
            {
                out += s[i++];
            }
        }
        return out;
    }

    std::string mask_users(const std::string& s)
    {
        const std::string low = lower(s);
        std::string out;
        out.reserve(s.size());
        size_t i = 0;
        while (i < s.size())
        {
            size_t skip = 0;
            for (const char* folder : {"\\users\\", "/users/", "/home/"})
            {
                const size_t n = std::strlen(folder);
                if (low.compare(i, n, folder) == 0)
                {
                    skip = n;
                    break;
                }
            }
            if (skip == 0)
            {
                out += s[i++];
                continue;
            }
            out.append(s, i, skip);
            i += skip;
            size_t end = i;
            while (end < s.size() && s[end] != '\\' && s[end] != '/' && s[end] != '"' && s[end] != '\'' &&
                   s[end] != '\n' && s[end] != '\r' && s[end] != '\t')
            {
                end++;
            }
            const std::string name = low.substr(i, end - i);
            if (end > i && name != "public" && name != "default" && name != "<user>")
            {
                out += "<user>";
                    }
            else
            {
                out.append(s, i, end - i);
            }
            i = end;
        }
        return out;
    }

    std::vector<std::string> m_Profiles;
    std::map<std::string, std::string> m_Ips;
};

bool is_text_file(const std::filesystem::path& path)
{
    std::string ext = path.extension().string();
    for (char& c : ext)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext == ".log" || ext == ".txt" || ext == ".csv" || ext == ".ini" || ext == ".json";
}

bool read_file(const std::filesystem::path& path, std::string& out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open())
    {
        return false;
    }
    std::ostringstream data;
    data << file.rdbuf();
    out = data.str();
    return true;
}

// masker: for a text file, else null.
bool add_to_zip(zipFile zip, const std::string& name, const std::string& data, Masker* masker = nullptr)
{
    zip_fileinfo info{};
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    info.tmz_date.tm_sec = static_cast<unsigned>(local.tm_sec);
    info.tmz_date.tm_min = static_cast<unsigned>(local.tm_min);
    info.tmz_date.tm_hour = static_cast<unsigned>(local.tm_hour);
    info.tmz_date.tm_mday = static_cast<unsigned>(local.tm_mday);
    info.tmz_date.tm_mon = static_cast<unsigned>(local.tm_mon);
    info.tmz_date.tm_year = static_cast<unsigned>(local.tm_year + 1900);
    if (zipOpenNewFileInZip64(zip, name.c_str(), &info, nullptr, 0, nullptr, 0, nullptr, Z_DEFLATED,
                              Z_DEFAULT_COMPRESSION, data.size() >= 0xffffffffu ? 1 : 0) != ZIP_OK)
    {
        return false;
    }
    bool ok = true;
    for (size_t at = 0; ok && at < data.size();)
    {
        size_t end = std::min<size_t>(data.size(), at + (1u << 20));
        if (masker != nullptr)
        {
            // whole lines, so that no address is cut in two
            end = std::min(data.size(), data.find('\n', end - 1));
            end += end < data.size() ? 1 : 0;
        }
        const std::string part = masker != nullptr ? masker->mask(data.substr(at, end - at)) : data.substr(at, end - at);
        ok = !l_GiveUp && zipWriteInFileInZip(zip, part.data(), static_cast<unsigned int>(part.size())) == ZIP_OK;
        at = end;
    }
    return zipCloseFileInZip(zip) == ZIP_OK && ok;
}

zipFile open_zip(const std::filesystem::path& path)
{
#ifdef _WIN32
    zlib_filefunc64_def functions;
    fill_win32_filefunc64W(&functions);
    return zipOpen2_64(path.wstring().c_str(), APPEND_STATUS_CREATE, nullptr, &functions);
#else
    return zipOpen64(path.c_str(), APPEND_STATUS_CREATE);
#endif
}

// Renames without replacing a file already there.
bool rename_no_replace(const std::filesystem::path& from, const std::filesystem::path& to)
{
#ifdef _WIN32
    return MoveFileW(from.wstring().c_str(), to.wstring().c_str()) != 0;
#else
    if (link(from.c_str(), to.c_str()) == 0)
    {
        unlink(from.c_str());
        return true;
    }
    // exFAT and FAT have no hard links. The caller has looked for a file there.
    return errno != EEXIST && rename(from.c_str(), to.c_str()) == 0;
#endif
}


//
// The zip
//

struct Notes
{
    std::map<std::string, std::string> values; // the last one of each key
    std::vector<std::pair<std::string, std::string>> lines;

    void add(const std::string& text)
    {
        std::istringstream stream(text);
        std::string line;
        while (std::getline(stream, line))
        {
            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }
            const size_t equals = line.find('=');
            if (equals != std::string::npos)
            {
                lines.emplace_back(line.substr(0, equals), line.substr(equals + 1));
                values[lines.back().first] = lines.back().second;
            }
        }
    }

    std::string get(const std::string& key) const
    {
        const auto it = values.find(key);
        return it != values.end() ? it->second : std::string();
    }

    // The value's numbers.
    static std::vector<long long> numbers(const std::string& value)
    {
        std::vector<long long> out;
        std::istringstream stream(value);
        long long number = 0;
        while (stream >> number)
        {
            out.push_back(number);
        }
        return out;
    }
};

std::string match_time(long long frame, double hz)
{
    const long long seconds = static_cast<long long>(static_cast<double>(frame) / (hz > 1.0 ? hz : 60.0));
    char text[32];
    std::snprintf(text, sizeof(text), "%lld:%02lld", seconds / 60, seconds % 60);
    return text;
}

std::string seconds_text(long long us)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f s", static_cast<double>(us) / 1000000.0);
    return text;
}

std::string ms_text(long long us)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f ms", static_cast<double>(us) / 1000.0);
    return text;
}

// The word at this place in an event's value.
std::string word_at(const std::string& value, int index)
{
    std::istringstream stream(value);
    std::string word;
    for (int i = 0; i <= index; i++)
    {
        if (!(stream >> word))
        {
            return std::string();
        }
    }
    return word;
}

// The rest of an event's value after `count` words.
std::string rest_after(const std::string& value, int count)
{
    size_t at = 0;
    for (int i = 0; i < count && at != std::string::npos; i++)
    {
        at = value.find(' ', at);
        at = at == std::string::npos ? at : at + 1;
    }
    return at == std::string::npos ? std::string() : value.substr(at);
}

// Whoever had this port in session `epoch`.
std::string player_text(const Notes& notes, long long epoch, long long port)
{
    std::string name = notes.get("player" + std::to_string(port));
    for (const auto& [key, value] : notes.lines)
    {
        const std::vector<long long> n = Notes::numbers(value);
        if (key == "seat" && n.size() >= 2 && n[0] <= epoch && n[1] == port)
        {
            name = rest_after(value, 3);
        }
    }
    return "player " + std::to_string(port) + (name.empty() ? std::string() : " (" + name + ")");
}

// When session `epoch` started, empty for the first one.
std::string session_start(const Notes& notes, long long epoch)
{
    for (const auto& [key, value] : notes.lines)
    {
        if (key == "session" && std::atoll(value.c_str()) == epoch)
        {
            return word_at(value, 2);
        }
    }
    return std::string();
}

std::string memory_kinds_text(long long kinds)
{
    static const char* const kNames[] = {"RDRAM", "RSP and RDP", "devices", "saves and paks"};
    std::string text;
    for (int i = 0; i < 4; i++)
    {
        if ((kinds & (1ll << i)) != 0)
        {
            text += (text.empty() ? "" : ", ") + std::string(kNames[i]);
        }
    }
    return text;
}

// Differences from one player that were too short for a desync.
struct ShortDifferences
{
    long long epoch = 0, port = 0;
    int count = 0;
    long long first = 0, last = 0;
    std::string seen;
    bool open = false; // the player left or the match ended with the last one
};

// Leaves out players there was a desync with: that has its own lines.
std::vector<ShortDifferences> short_differences(const Notes& notes)
{
    std::vector<ShortDifferences> all;
    for (const auto& [key, value] : notes.lines)
    {
        const std::vector<long long> n = Notes::numbers(value);
        if ((key != "difference" && key != "difference_over" && key != "desync") || n.size() < 3)
        {
            continue;
        }
        auto it = std::find_if(all.begin(), all.end(),
            [&n](const ShortDifferences& other) { return other.epoch == n[0] && other.port == n[1]; });
        if (key == "difference")
        {
            if (it == all.end())
            {
                it = all.insert(all.end(), ShortDifferences{n[0], n[1], 0, n[2]});
            }
            it->count++;
            it->last = n[2];
            it->seen = word_at(value, 3);
            it->open = true;
        }
        else if (it != all.end() && key == "difference_over")
        {
            it->open = false;
        }
        else if (it != all.end())
        {
            all.erase(it);
        }
    }
    return all;
}

std::string make_report_text(const Notes& notes, const std::string& fileList, bool haveReplay)
{
    const double hz = std::atof(notes.get("frame_rate").c_str());
    std::ostringstream out;
    out << "RMG-K match report\n\n";

    // What happened, in plain words
    out << "RESULT\n";
    bool desync = false;
    const auto writeDesync = [&](const char* what, long long epoch, long long port, long long frame, const std::string& seen,
                                 const char* more)
    {
        desync = true;
        out << what << " with " << player_text(notes, epoch, port) << " from frame " << frame << ", "
            << match_time(frame, hz) << " into the match, seen at " << seen << "." << more;
        const std::string since = session_start(notes, epoch);
        if (!since.empty())
        {
            out << " Frame and time count from the late join or port swap at " << since << ".";
        }
        out << "\n";
    };
    for (const auto& [key, value] : notes.lines)
    {
        const std::vector<long long> n = Notes::numbers(value);
        if (key == "desync" && n.size() >= 3)
        {
            writeDesync("Desync", n[0], n[1], n[2], word_at(value, 3), "");
        }
    }
    const std::vector<ShortDifferences> differences = short_differences(notes);
    for (const ShortDifferences& difference : differences)
    {
        if (difference.open)
        {
            writeDesync("Possible desync", difference.epoch, difference.port, difference.last, difference.seen,
                " The player left or the match ended before it was clear whether the difference stays.");
        }
    }
    std::vector<std::string> unchecked;
    for (const auto& [key, value] : notes.lines)
    {
        const std::vector<long long> n = Notes::numbers(value);
        if (key == "unchecked" && n.size() >= 2)
        {
            const std::string text = player_text(notes, n[0], n[1]);
            if (std::find(unchecked.begin(), unchecked.end(), text) == unchecked.end())
            {
                unchecked.push_back(text);
            }
        }
    }
    const std::vector<long long> checks = Notes::numbers(notes.get("state_checks"));
    const bool ended = !notes.get("end").empty();
    // A PC checks for all of its players at once.
    const long long otherPcs = std::atoll(notes.get("other_pcs").c_str());
    if (!desync)
    {
        if (notes.get("states") == "0")
        {
            out << "Desyncs couldn't be checked.\n";
        }
        else if (notes.get("session").empty() && !unchecked.empty() && static_cast<long long>(unchecked.size()) >= otherPcs)
        {
            out << "Desyncs weren't checked: no other player had match reports on.\n";
        }
        else if (otherPcs <= 0 && !ended)
        {
            out << "No desync noted.\n";
        }
        else
        {
            out << "No desync" << (unchecked.empty() ? "" : " with the players that were checked")
                << (ended ? "" : " up to the last line written") << ".\n";
        }
    }
    for (std::string text : unchecked)
    {
        text[0] = 'P';
        out << text << " had match reports off, so there was no desync check with them.\n";
    }
    for (const ShortDifferences& difference : differences)
    {
        const int healed = difference.count - (difference.open ? 1 : 0);
        if (healed > 0)
        {
            out << "Differed from " << player_text(notes, difference.epoch, difference.port) << " for a moment"
                << (healed == 1 ? " at frame " : ", " + std::to_string(healed) + " times, first at frame ") << difference.first
                << ", " << match_time(difference.first, hz)
                << " into the match. It was the same again afterwards, so this isn't counted as a desync.\n";
        }
    }
    for (const auto& [key, value] : notes.lines)
    {
        const std::vector<long long> n = Notes::numbers(value);
        if (key == "memory_difference" && n.size() >= 6)
        {
            out << "Memory differed from " << player_text(notes, n[0], n[1]) << " in " << n[4] << " checks, from frame " << n[2]
                << " to " << n[3] << ": " << memory_kinds_text(n[5])
                << ". This can be picture data or come from different plugins or operating systems, and isn't counted as a "
                   "desync by itself.\n";
        }
        else if (key == "desync_first" && n.size() >= 3)
        {
            out << "A shorter difference from " << player_text(notes, n[0], n[1]) << " came before that, first at frame " << n[2]
                << ", " << match_time(n[2], hz) << " into the match. The desync may have begun there.\n";
        }
        else if (key == "desync_last" && n.size() >= 3)
        {
            out << "Last frame that differed from " << player_text(notes, n[0], n[1]) << ": " << n[2] << ".\n";
        }
    }
    if (!ended)
    {
        out << "The program didn't close normally during this match (crash, killed or power loss).\n";
    }
    const std::vector<long long> t = Notes::numbers(notes.get("totals"));
    if (t.size() >= 15)
    {
        out << "Frames: " << t[1] << " in " << t[0] / 60 << ":" << (t[0] % 60 < 10 ? "0" : "") << t[0] % 60 << ". Slow ones: "
            << t[3] << " (this PC needed longer than one frame), " << t[4] << " shown much too late, " << t[5]
            << " of those because of this PC.\n";
        out << "Work per frame: " << (t[2] > 0 ? ms_text(t[6] / t[2]) : "unknown") << " on average, " << ms_text(t[7])
            << " at most.\n";
        out << "Stalls (waiting for other players' input): " << seconds_text(t[8]) << " in total, " << ms_text(t[9])
            << " the longest.\n";
        out << "Rollbacks: " << t[10] << ", " << t[11] << " frames redone, " << t[12] << " at most at once.\n";
        if (t[13] > 0)
        {
            out << "Freezes of this PC (0.1 s or more): " << t[13] << ", " << ms_text(t[14]) << " the longest.\n";
        }
    }
    for (const auto& [key, value] : notes.lines)
    {
        const std::vector<long long> n = Notes::numbers(value);
        if (key == "waited_for" && n.size() >= 4)
        {
            out << "Waited " << seconds_text(n[2]) << " for " << player_text(notes, n[0], n[1]) << ", " << seconds_text(n[3])
                << " of it with nothing arriving from them.\n";
        }
    }

    out << "\nMATCH\n";
    out << "Version: " << notes.get("version") << "\n";
    out << "Commit: " << notes.get("commit") << "\n";
    out << "Game: " << notes.get("game") << "\n";
    out << "ROM name: " << notes.get("rom_name") << "\n";
    out << "ROM MD5: " << notes.get("rom_md5") << "\n";
    out << "Started: " << notes.get("start") << "\n";
    out << "Ended: " << (ended ? notes.get("end") : "unknown") << "\n";
    out << "Connection: " << notes.get("connection") << "\n";
    for (int player = 1; player <= 4; player++)
    {
        const std::string name = notes.get("player" + std::to_string(player));
        const bool local = notes.get("local_player") == std::to_string(player);
        if (!name.empty() || local)
        {
            out << "Player " << player << ": " << (name.empty() ? "unnamed" : name) << (local ? " (this PC)" : "") << "\n";
        }
    }
    for (const auto& [key, value] : notes.lines)
    {
        const std::vector<long long> n = Notes::numbers(value);
        if (n.size() < 2)
        {
            continue;
        }
        if (key == "session")
        {
            out << word_at(value, 2) << ": late join or port swap. This PC is player " << n[1] << " from here on.\n";
        }
        else if (key == "seat")
        {
            const std::string name = rest_after(value, 3);
            out << word_at(value, 2) << ": player " << n[1] << " is now " << (name.empty() ? "empty" : name) << ".\n";
        }
        else if (key == "left" || key == "lost")
        {
            const std::string name = rest_after(value, 3);
            out << word_at(value, 2) << ": player " << n[1] << (name.empty() ? "" : " (" + name + ")")
                << (key == "left" ? " left.\n" : " lost the connection to the match.\n");
        }
    }
    out << "Input delay at the start: " << notes.get("input_delay") << "\n";
    out << "Prediction window: " << notes.get("prediction_window") << "\n";
    out << "Starting save: " << notes.get("start_save") << "\n";
    out << "Game options: " << notes.get("game_options") << "\n";
    out << "Game fixes: " << notes.get("game_fixes") << "\n";

    out << "\nPC\n";
    for (const auto& [key, label] : std::vector<std::pair<const char*, const char*>>{{"processor", "Processor"},
             {"memory", "Memory"}, {"system", "System"}, {"graphics_card", "Graphics card"},
             {"graphics_driver", "Graphics driver"}, {"screen", "Screen"}, {"swap", "VSync"},
             {"power", "Power at the start"}, {"power_end", "Power at the end"}})
    {
        const std::string value = notes.get(key);
        if (!value.empty() || std::strcmp(key, "power_end") != 0)
        {
            out << label << ": " << (value.empty() ? "unknown" : value) << "\n";
        }
    }

    out << "\nPLUGINS AND SETTINGS\n";
    for (const char* key : {"graphics_plugin", "rsp_plugin", "audio_plugin", "input_plugin"})
    {
        out << key << ": " << notes.get(key) << "\n";
    }
    for (const auto& [key, value] : notes.lines)
    {
        if (key == "setting")
        {
            out << value << "\n";
        }
    }

    out << "\nFILES\n" << fileList;
    if (!haveReplay)
    {
        out << "No replay" << (notes.get("late_joiner") == "1" ? ": this player joined a running match.\n" : ".\n");
    }
    if (checks.size() >= 5)
    {
        out << "State checks: " << checks[0] << " frames, " << checks[2] << " us each on average, " << checks[3]
            << " us at most, " << checks[4] << " failed\n";
    }
    out << "IP addresses are replaced by ip1, ip2 and so on, Windows user names by <user> or %USERPROFILE%.\n";
    return out.str();
}

bool digits_at(const std::string& text, size_t at, const char* pattern)
{
    for (size_t i = 0; pattern[i] != '\0'; i++)
    {
        const char c = at + i < text.size() ? text[at + i] : '\0';
        if (pattern[i] == '0' ? !(c >= '0' && c <= '9') : c != pattern[i])
        {
            return false;
        }
    }
    return true;
}

// Whether this is a name make_zip gives: <Game>_<date>_<time>_<role>[_n].zip.
// stamp: its date and time.
bool is_report_name(const std::string& name, std::string& stamp)
{
    constexpr const char* kStamp = "_0000-00-00_00-00-00_";
    const size_t game = name.find('_');
    if (game == std::string::npos || game == 0 || !digits_at(name, game, kStamp))
    {
        return false;
    }
    for (size_t i = 0; i < game; i++)
    {
        if (!std::isalnum(static_cast<unsigned char>(name[i])))
        {
            return false;
        }
    }
    size_t at = game + std::strlen(kStamp);
    if (name.compare(at, 4, "host") == 0)
    {
        at += 4;
    }
    else if (digits_at(name, at, "client-p0"))
    {
        at += 9;
    }
    else
    {
        return false;
    }
    if (at < name.size() && name[at] == '_')
    {
        const size_t start = ++at;
        while (at < name.size() && name[at] >= '0' && name[at] <= '9')
        {
            at++;
        }
        if (at == start)
        {
            return false;
        }
    }
    if (name.compare(at, std::string::npos, ".zip") != 0)
    {
        return false;
    }
    stamp = name.substr(game);
    return true;
}

void delete_old_reports(const std::filesystem::path& directory)
{
    std::error_code error;
    std::vector<std::pair<std::string, std::filesystem::path>> reports;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error))
    {
        std::string stamp;
        if (entry.is_regular_file(error) && is_report_name(to_utf8(entry.path().filename()), stamp))
        {
            reports.emplace_back(stamp, entry.path());
        }
    }
    std::sort(reports.begin(), reports.end());
    for (size_t i = 0; i + kReportsKept < reports.size(); i++)
    {
        std::filesystem::remove(reports[i].second, error);
    }
}

std::string read_note(std::FILE* note)
{
    std::string text;
    char buffer[4096];
    size_t size = 0;
    std::fseek(note, 0, SEEK_SET);
    while ((size = std::fread(buffer, 1, sizeof(buffer), note)) > 0)
    {
        text.append(buffer, size);
    }
    return text;
}

// Makes the zip of one match. rawFiles: what can be deleted once it is there.
bool make_zip(const std::filesystem::path& directory, const std::string& prefix, std::FILE* note,
    std::vector<std::filesystem::path>& rawFiles)
{
    std::error_code error;
    const std::filesystem::path logDirectory = directory.parent_path();
    Notes notes;
    notes.add(read_note(note));
    std::string data;
    const bool haveEvents = read_file(logDirectory / from_utf8(prefix + "_" + kEventsFile), data);
    if (haveEvents)
    {
        notes.add(data);
    }

    // The match's files are those in the log folder with its prefix.
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(logDirectory, error))
    {
        const std::string name = to_utf8(entry.path().filename());
        if (entry.is_regular_file(error) && name.rfind(prefix + "_", 0) == 0)
        {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());

    const std::filesystem::path partPath = directory / from_utf8(prefix + ".zip.part");
    std::filesystem::remove(partPath, error);
    zipFile zip = open_zip(partPath);
    if (zip == nullptr)
    {
        return false;
    }
    Masker masker;
    bool ok = true;
    bool haveReplay = false;
    std::ostringstream list;
    for (const std::filesystem::path& file : files)
    {
        const std::string name = to_utf8(file.filename()).substr(prefix.size() + 1);
        const bool netplayLog = name.rfind("gekko_", 0) == 0;
        const bool events = name == kEventsFile; // all of it is in report.txt
        if (events ? !haveEvents : !read_file(file, data))
        {
            list << name << ": couldn't be read, so it stays in the Logs folder\n";
            continue;
        }
        if (events || name == kStatesFile || name == kReplayFile || (netplayLog && notes.get("keep_log") != "1"))
        {
            rawFiles.push_back(file);
        }
        if (events)
        {
            continue;
        }
        haveReplay = haveReplay || name == kReplayFile;
        list << name << ": " << data.size() << " bytes\n";
        ok = add_to_zip(zip, name, data, is_text_file(file) ? &masker : nullptr) && ok;
    }
    ok = add_to_zip(zip, "report.txt", make_report_text(notes, list.str(), haveReplay), &masker) && ok;
    ok = zipClose(zip, nullptr) == ZIP_OK && ok;

    std::string game = file_safe_game(notes.get("game"));
    if (game.empty())
    {
        game = file_safe_game(notes.get("rom_name"));
    }
    const std::string stem = (game.empty() ? "Game" : game) + "_" + notes.get("stamp") + "_" + notes.get("role");
    for (int i = 1; ok && i < 1000; i++)
    {
        const std::filesystem::path zipPath = directory / from_utf8(stem + (i > 1 ? "_" + std::to_string(i) : "") + ".zip");
        if (!std::filesystem::exists(zipPath, error) && rename_no_replace(partPath, zipPath))
        {
            return true;
        }
    }
    std::filesystem::remove(partPath, error);
    return false;
}

// A zip for every note no running match holds, this process's or another's.
void make_zips(const std::filesystem::path& directory)
{
    std::error_code error;
    std::vector<std::filesystem::path> notes;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error))
    {
        if (entry.path().extension() == ".pending")
        {
            notes.push_back(entry.path());
        }
    }
    std::sort(notes.begin(), notes.end());
    for (const std::filesystem::path& path : notes)
    {
        if (l_GiveUp)
        {
            return;
        }
        std::FILE* note = open_locked(path, "r+b");
        if (note == nullptr)
        {
            continue;
        }
        std::vector<std::filesystem::path> rawFiles;
        bool made = false;
        try
        {
            made = make_zip(directory, to_utf8(path.stem()), note, rawFiles);
        }
        catch (const std::exception&)
        {
            // Tried again at the next start.
        }
        std::fclose(note);
        if (made)
        {
            std::filesystem::remove(path, error);
            // Not even a late line may keep one open.
            for (const std::filesystem::path& file : rawFiles)
            {
                rmgk_logwriter::close(file);
            }
            rmgk_logwriter::flush();
            for (const std::filesystem::path& file : rawFiles)
            {
                std::filesystem::remove(file, error);
            }
        }
    }
    if (!notes.empty())
    {
        delete_old_reports(directory);
    }
}

void worker_thread()
{
    std::unique_lock<std::mutex> lock(l_WorkMutex);
    while (!l_WorkDirectories.empty() || !l_FinishedNotes.empty())
    {
        std::vector<std::FILE*> notes;
        std::vector<std::filesystem::path> directories;
        notes.swap(l_FinishedNotes);
        directories.swap(l_WorkDirectories);
        lock.unlock();
        rmgk_logwriter::flush();
        for (std::FILE* note : notes)
        {
            std::fclose(note);
        }
        for (const std::filesystem::path& directory : directories)
        {
            try
            {
                make_zips(directory);
            }
            catch (const std::exception&)
            {
            }
        }
        lock.lock();
    }
    l_WorkerRunning = false;
    l_WorkDone.notify_all();
}

// note: a finished match's, or none.
void start_work(const std::filesystem::path& directory, std::FILE* note)
{
    std::lock_guard<std::mutex> lock(l_WorkMutex);
    l_WorkDirectories.push_back(directory);
    if (note != nullptr)
    {
        l_FinishedNotes.push_back(note);
    }
    if (l_WorkerRunning)
    {
        return;
    }
    if (l_Worker != nullptr)
    {
        l_Worker->join();
        delete l_Worker;
    }
    l_WorkerRunning = true;
    l_Worker = new std::thread(worker_thread);
}

// The folders rmgk_gekko may write its logs to.
std::vector<std::filesystem::path> log_directories()
{
    return {CoreGetLibraryDirectory() / "Logs", std::filesystem::path("Logs")};
}

#ifdef RMGK_HAVE_P2P_TRANSPORT
void on_replay_data(const void* data, int size)
{
    std::string bytes(static_cast<const char*>(data), static_cast<size_t>(size));
    std::lock_guard<std::mutex> lock(l_ReplayMutex);
    if (!l_ReplayPath.empty())
    {
        rmgk_logwriter::append(l_ReplayPath, std::move(bytes), false);
    }
    else if (l_ReplayWaiting.size() + bytes.size() <= kMaxReplayWaiting)
    {
        l_ReplayWaiting += bytes;
    }
}
#endif

void reset_replay()
{
    std::lock_guard<std::mutex> lock(l_ReplayMutex);
    if (!l_ReplayPath.empty())
    {
        rmgk_logwriter::close(l_ReplayPath);
    }
    l_ReplayPath.clear();
    l_ReplayWaiting.clear();
}

std::string start_save_text()
{
    static const char* const kNames[CoreSaveDataKindCount] = {"EEPROM", "SRAM", "FlashRAM"};
    const CoreNetplaySaveData& save = CoreGetNetplaySaveData();
    std::string text;
    for (int kind = 0; kind < CoreSaveDataKindCount; kind++)
    {
        if (!save.Kinds[kind].empty())
        {
            text += (text.empty() ? "" : ", ") + std::string(kNames[kind]) + " " +
                std::to_string(save.Kinds[kind].size()) + " bytes";
        }
    }
    return text.empty() ? "blank" : text + " (in the replay)";
}

std::string game_options_text()
{
    std::string text;
    for (const CoreNetplayGameOption& option : CoreGetNetplayGameOptions().Options)
    {
        text += (text.empty() ? "" : ", ") + option.Id + (option.Param.empty() ? "" : " " + option.Param);
    }
    return text.empty() ? "none" : text;
}

void write_event(const std::string& key, const std::string& value)
{
    rmgk_logwriter::append(l_LogDirectory / from_utf8(l_LogPrefix + "_" + kEventsFile), key + "=" + one_line(value) + "\n");
}
} // namespace

//
// Netplay session
//

bool rmgk_matchreport::wanted()
{
    return l_Wanted.load();
}

bool rmgk_matchreport::running()
{
    std::lock_guard<std::mutex> lock(l_MatchMutex);
    return l_Running;
}

void rmgk_matchreport::begin(const Match& match)
{
    std::lock_guard<std::mutex> lock(l_MatchMutex);
    if (!wanted() || l_Note != nullptr)
    {
        return;
    }
    std::error_code error;
    const std::filesystem::path directory = match.logDirectory / "Reports";
    std::filesystem::create_directories(directory, error);
    l_Note = open_locked(directory / from_utf8(match.logPrefix + ".pending"), "wb");
    if (l_Note == nullptr)
    {
        return;
    }
    l_LogDirectory = match.logDirectory;
    l_LogPrefix = match.logPrefix;

    CoreRomSettings rom;
    CoreRomHeader header;
    const bool haveRom = CoreGetCurrentRomSettings(rom);
    const bool haveHeader = CoreGetCurrentRomHeader(header);
    const auto note = [](const std::string& key, const std::string& value) {
        const std::string line = key + "=" + one_line(value) + "\n";
        std::fwrite(line.data(), 1, line.size(), l_Note);
    };
    note("version", CoreGetVersion());
    note("commit", CORE_GIT_COMMIT);
    note("start", now_text("%Y-%m-%d %H:%M:%S"));
    note("stamp", now_text("%Y-%m-%d_%H-%M-%S"));
    note("role", match.localPlayer == 1 ? "host" : "client-p" + std::to_string(match.localPlayer));
    note("connection", match.direct ? "direct" : match.lateJoiner ? "lobby, joined late" : "lobby");
    note("late_joiner", match.lateJoiner ? "1" : "0");
    note("keep_log", match.keepLog ? "1" : "0");
    note("states", match.states ? "1" : "0");
    note("frame_rate", std::to_string(match.frameRate));
    note("local_player", std::to_string(match.localPlayer));
    note("local_players", std::to_string(match.localPlayers));
    note("players", std::to_string(match.players));
    note("other_pcs", std::to_string(match.otherPcs));
    note("input_delay", std::to_string(match.localDelay));
    note("prediction_window", std::to_string(match.predictionWindow));
    note("game", haveRom ? rom.GoodName : std::string());
    note("rom_name", haveHeader ? header.Name : std::string());
    note("rom_md5", haveRom ? rom.MD5 : std::string());
#ifdef RMGK_HAVE_P2P_TRANSPORT
    for (int i = 0; i < 4; i++)
    {
        const std::string name(recording_player_names[i], strnlen(recording_player_names[i], sizeof(recording_player_names[i])));
        if (!name.empty())
        {
            note("player" + std::to_string(i + 1), name);
        }
    }
#endif
    note("start_save", match.direct ? "each player's own" : start_save_text());
    note("game_options", game_options_text());
    note("game_fixes", std::to_string(CoreGetNetplayGameFixes()));
    note("processor", processor_text());
    note("memory", memory_text());
    note("system", system_text());
    note("power", power_text());
    for (const auto& [key, type] : std::vector<std::pair<const char*, CorePluginType>>{{"graphics_plugin", CorePluginType::Gfx},
             {"rsp_plugin", CorePluginType::Rsp}, {"audio_plugin", CorePluginType::Audio}, {"input_plugin", CorePluginType::Input}})
    {
        CorePlugin plugin;
        note(key, CorePluginsGetCurrent(type, plugin) ? plugin.Name + " (" + plugin.File + ")" : "unknown");
    }
    for (const std::string& line : settings_lines())
    {
        note("setting", line);
    }
    std::fflush(l_Note);
    l_Running = true;

    // From an earlier match when this one's window isn't up yet.
    write_event("graphics_card", l_GraphicsCard);
    write_event("graphics_driver", l_GraphicsDriver);
    write_event("screen", l_Screen);

    std::lock_guard<std::mutex> replayLock(l_ReplayMutex);
    // Set even if none of the replay is here yet: a late joiner's begins later.
    l_ReplayPath = l_LogDirectory / from_utf8(l_LogPrefix + "_" + kReplayFile);
    if (!l_ReplayWaiting.empty())
    {
        rmgk_logwriter::append(l_ReplayPath, std::move(l_ReplayWaiting), false);
        l_ReplayWaiting.clear();
    }
}

void rmgk_matchreport::end()
{
    std::lock_guard<std::mutex> lock(l_MatchMutex);
    if (!l_Running)
    {
        return;
    }
    write_event("power_end", power_text());
    write_event("end", now_text("%Y-%m-%d %H:%M:%S"));
    rmgk_logwriter::close(l_LogDirectory / from_utf8(l_LogPrefix + "_" + kEventsFile));
    l_Running = false;
}

std::filesystem::path rmgk_matchreport::states_file(const Match& match)
{
    return match.logDirectory / from_utf8(match.logPrefix + "_" + kStatesFile);
}

void rmgk_matchreport::event(const std::string& key, const std::string& value)
{
    std::lock_guard<std::mutex> lock(l_MatchMutex);
    if (l_Running)
    {
        write_event(key, value);
    }
}

std::string rmgk_matchreport::clock_text()
{
    return now_text("%H:%M:%S");
}

//
// Exported Functions
//

CORE_EXPORT void CoreMatchReportPrepare(void)
{
    reset_replay();
    l_Wanted = CoreSettingsGetBoolValue(SettingsID::Rollback_MatchReports);
#ifdef RMGK_HAVE_P2P_TRANSPORT
    n02::setRecordingReportSink(l_Wanted ? on_replay_data : std::function<void(const void*, int)>());
#endif
}

CORE_EXPORT void CoreMatchReportFinish(void)
{
#ifdef RMGK_HAVE_P2P_TRANSPORT
    n02::recordingCloseReport();
#endif
    reset_replay();
    l_Wanted = false;
    std::lock_guard<std::mutex> lock(l_MatchMutex);
    if (l_Note != nullptr)
    {
        l_Running = false;
        start_work(l_LogDirectory / "Reports", l_Note);
        l_Note = nullptr;
    }
}

CORE_EXPORT void CoreMatchReportRecover(void)
{
    for (const std::filesystem::path& logs : log_directories())
    {
        std::error_code error;
        if (std::filesystem::is_directory(logs / "Reports", error))
        {
            start_work(logs / "Reports", nullptr);
        }
    }
}

CORE_EXPORT void CoreMatchReportShutdown(void)
{
    CoreMatchReportFinish();
    std::thread* worker = nullptr;
    {
        std::unique_lock<std::mutex> lock(l_WorkMutex);
        l_GiveUp = !l_WorkDone.wait_for(lock, kShutdownWait, [] { return !l_WorkerRunning; });
        worker = l_Worker;
        l_Worker = nullptr;
    }
    if (worker != nullptr)
    {
        worker->join();
        delete worker;
    }
}

CORE_EXPORT std::filesystem::path CoreGetMatchReportsDirectory(void)
{
    std::error_code error;
    for (const std::filesystem::path& logs : log_directories())
    {
        if (std::filesystem::is_directory(logs, error))
        {
            return logs / "Reports";
        }
    }
    return log_directories().front() / "Reports";
}

CORE_EXPORT void CoreMatchReportSetGraphics(const std::string& card, const std::string& driver)
{
    std::lock_guard<std::mutex> lock(l_MatchMutex);
    l_GraphicsCard = card;
    l_GraphicsDriver = driver;
    if (l_Running)
    {
        write_event("graphics_card", card);
        write_event("graphics_driver", driver);
    }
}

CORE_EXPORT void CoreMatchReportSetScreen(const std::string& screen)
{
    std::lock_guard<std::mutex> lock(l_MatchMutex);
    if (l_Running && screen != l_Screen)
    {
        write_event("screen", screen);
    }
    l_Screen = screen;
}

CORE_EXPORT void CoreMatchReportSetPlayer(int epoch, int port, const std::string& name)
{
    rmgk_matchreport::event("seat", std::to_string(epoch) + " " + std::to_string(port) + " " +
        rmgk_matchreport::clock_text() + " " + name);
}

CORE_EXPORT void CoreMatchReportPlayerLeft(int epoch, int port, const std::string& name)
{
    rmgk_matchreport::event("left", std::to_string(epoch) + " " + std::to_string(port) + " " +
        rmgk_matchreport::clock_text() + " " + name);
}

CORE_EXPORT void CoreMatchReportPlayerLost(int epoch, int port, const std::string& name)
{
    rmgk_matchreport::event("lost", std::to_string(epoch) + " " + std::to_string(port) + " " +
        rmgk_matchreport::clock_text() + " " + name);
}
