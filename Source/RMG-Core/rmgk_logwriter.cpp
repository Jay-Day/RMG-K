/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "rmgk_logwriter.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace
{
constexpr auto kWriteInterval = std::chrono::seconds(1);
// The thread wakes early past this much waiting data, and past the limit new
// data is dropped (the disk hangs), so memory stays bounded.
constexpr size_t kWakeBytes = 1u << 20;
constexpr size_t kMaxBytes = 256u << 20;
// Data for files that can't be opened is given up past this much.
constexpr size_t kMaxHeldBytes = 64u << 20;
// How often flush() tries again when another program holds a file.
constexpr auto kRetryInterval = std::chrono::milliseconds(100);
constexpr int kFlushRetries = 20;

enum class Action
{
    Create,
    Append,
    Close,
    Discard
};

struct Job
{
    Action action;
    std::filesystem::path path;
    std::string data;
    bool text;
};

struct Writer
{
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable written;
    std::vector<Job> jobs;
    size_t bytes = 0;
    size_t heldBytes = 0; // for files that couldn't be opened yet
    unsigned long long queued = 0; // jobs, ever
    unsigned long long done = 0;
    unsigned long long flushRequests = 0;
    unsigned long long flushesDone = 0;
    std::vector<std::filesystem::path> flushPaths; // tried again until they open
    bool started = false;
};

// Never freed: the thread may still run while the process exits.
Writer& writer()
{
    static Writer* instance = new Writer();
    return *instance;
}

// Returns false when the file can't be opened.
bool run_job(const Job& job, std::map<std::filesystem::path, std::ofstream>& files)
{
    if (job.action == Action::Close)
    {
        files.erase(job.path);
        return true;
    }
    if (job.action == Action::Discard)
    {
        files.erase(job.path);
        std::error_code error;
        std::filesystem::remove(job.path, error);
        return true;
    }
    std::ofstream& file = files[job.path];
    if (job.action == Action::Create && file.is_open())
    {
        file.close();
    }
    if (!file.is_open())
    {
        file.clear();
        file.open(job.path, (job.action == Action::Create ? std::ios::trunc : std::ios::app) |
            std::ios::out | (job.text ? std::ios::openmode{} : std::ios::binary));
        if (!file.is_open())
        {
            return false;
        }
    }
    file.write(job.data.data(), static_cast<std::streamsize>(job.data.size()));
    file.flush();
    return true;
}

// Leaves the jobs whose file can't be opened, and those after them for the
// same file, for the next try.
void run_jobs(std::vector<Job>& jobs, std::map<std::filesystem::path, std::ofstream>& files)
{
    std::vector<Job> held;
    for (Job& job : jobs)
    {
        const bool waits = std::any_of(held.begin(), held.end(),
            [&job](const Job& other) { return other.path == job.path; });
        if (waits || !run_job(job, files))
        {
            held.push_back(std::move(job));
        }
    }
    jobs.swap(held);
}

void writer_thread()
{
    Writer& w = writer();
    std::map<std::filesystem::path, std::ofstream> files;
    std::vector<Job> jobs;
    std::unique_lock<std::mutex> lock(w.mutex);
    for (;;)
    {
        w.wake.wait_for(lock, kWriteInterval, [&w] { return w.flushRequests != w.flushesDone || w.bytes >= kWakeBytes; });
        const unsigned long long flushRequests = w.flushRequests;
        const std::vector<std::filesystem::path> flushPaths = std::exchange(w.flushPaths, {});
        jobs.insert(jobs.end(), std::make_move_iterator(w.jobs.begin()), std::make_move_iterator(w.jobs.end()));
        w.jobs.clear();
        w.bytes = 0;
        const unsigned long long queued = w.queued;
        lock.unlock();
        run_jobs(jobs, files);
        const auto flushPathHeld = [&jobs, &flushPaths]
        {
            return std::any_of(jobs.begin(), jobs.end(), [&flushPaths](const Job& job)
                { return std::find(flushPaths.begin(), flushPaths.end(), job.path) != flushPaths.end(); });
        };
        for (int i = 0; i < kFlushRetries && flushPathHeld(); i++)
        {
            std::this_thread::sleep_for(kRetryInterval);
            run_jobs(jobs, files);
        }
        size_t heldBytes = 0;
        for (const Job& job : jobs)
        {
            heldBytes += job.data.size();
        }
        if (heldBytes > kMaxHeldBytes)
        {
            jobs.clear();
            heldBytes = 0;
        }
        lock.lock();
        w.heldBytes = heldBytes;
        w.done = queued;
        w.flushesDone = flushRequests;
        w.written.notify_all();
    }
}

void queue(Action action, const std::filesystem::path& path, std::string data, bool text)
{
    Writer& w = writer();
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(w.mutex);
        if (!w.started)
        {
            w.started = true;
            std::thread(writer_thread).detach();
        }
        if (w.heldBytes + w.bytes + data.size() > kMaxBytes)
        {
            return;
        }
        w.bytes += data.size();
        wake = w.bytes >= kWakeBytes;
        if (action == Action::Append && !w.jobs.empty() && w.jobs.back().path == path &&
            (w.jobs.back().action == Action::Create || w.jobs.back().action == Action::Append))
        {
            w.jobs.back().data += data;
        }
        else
        {
            w.jobs.push_back({action, path, std::move(data), text});
            w.queued++;
        }
    }
    if (wake)
    {
        w.wake.notify_one();
    }
}
} // namespace

void rmgk_logwriter::create(const std::filesystem::path& path, bool text)
{
    queue(Action::Create, path, std::string(), text);
}

void rmgk_logwriter::append(const std::filesystem::path& path, std::string data, bool text)
{
    queue(Action::Append, path, std::move(data), text);
}

void rmgk_logwriter::close(const std::filesystem::path& path)
{
    queue(Action::Close, path, std::string(), true);
}

void rmgk_logwriter::discard(const std::filesystem::path& path)
{
    queue(Action::Discard, path, std::string(), true);
}

void rmgk_logwriter::flush(const std::filesystem::path& path)
{
    Writer& w = writer();
    std::unique_lock<std::mutex> lock(w.mutex);
    if (w.done >= w.queued && w.heldBytes == 0)
    {
        return;
    }
    if (!path.empty())
    {
        w.flushPaths.push_back(path);
    }
    const unsigned long long request = ++w.flushRequests;
    w.wake.notify_one();
    w.written.wait(lock, [&w, request] { return w.flushesDone >= request; });
}
