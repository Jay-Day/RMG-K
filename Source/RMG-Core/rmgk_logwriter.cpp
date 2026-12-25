/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "rmgk_logwriter.hpp"

#include <chrono>
#include <condition_variable>
#include <fstream>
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

enum class Action
{
    Create,
    Append,
    Close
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
    unsigned long long queued = 0; // jobs, ever
    unsigned long long done = 0;
    bool flushing = false;
    bool started = false;
};

// Never freed: the thread may still run while the process exits.
Writer& writer()
{
    static Writer* instance = new Writer();
    return *instance;
}

void run_job(const Job& job, std::map<std::filesystem::path, std::ofstream>& files)
{
    if (job.action == Action::Close)
    {
        files.erase(job.path);
        return;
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
    }
    file.write(job.data.data(), static_cast<std::streamsize>(job.data.size()));
    file.flush();
}

void writer_thread()
{
    Writer& w = writer();
    std::map<std::filesystem::path, std::ofstream> files;
    std::vector<Job> jobs;
    std::unique_lock<std::mutex> lock(w.mutex);
    for (;;)
    {
        w.wake.wait_for(lock, kWriteInterval, [&w] { return w.flushing || w.bytes >= kWakeBytes; });
        w.flushing = false;
        jobs.swap(w.jobs);
        w.bytes = 0;
        const unsigned long long queued = w.queued;
        lock.unlock();
        for (const Job& job : jobs)
        {
            run_job(job, files);
        }
        jobs.clear();
        lock.lock();
        w.done = queued;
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
        if (w.bytes + data.size() > kMaxBytes)
        {
            return;
        }
        w.bytes += data.size();
        wake = w.bytes >= kWakeBytes;
        if (action == Action::Append && !w.jobs.empty() && w.jobs.back().action != Action::Close &&
            w.jobs.back().path == path)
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

void rmgk_logwriter::flush()
{
    Writer& w = writer();
    std::unique_lock<std::mutex> lock(w.mutex);
    const unsigned long long target = w.queued;
    if (w.done >= target)
    {
        return;
    }
    w.flushing = true;
    w.wake.notify_one();
    w.written.wait(lock, [&w, target] { return w.done >= target; });
}
