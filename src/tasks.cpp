#include "tasks.h"
#include "util.h"

#include <windows.h>
#include <objbase.h>

#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
class Pool
{
public:
    void Start(int n)
    {
        for (int i = 0; i < n; i++)
            threads.emplace_back([this] {
                CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // WIC + shell property APIs
                for (;;)
                {
                    std::function<void()> job;
                    {
                        std::unique_lock lock(m);
                        cv.wait(lock, [&] { return stop || !jobs.empty(); });
                        if (stop && jobs.empty()) break;
                        job = std::move(jobs.front());
                        jobs.pop_front();
                    }
                    try { job(); }
                    catch (const std::exception& e) { Log(std::string("Unhandled task error: ") + e.what()); }
                    catch (...) { Log("Unhandled task error"); }
                }
                CoUninitialize();
            });
    }
    void Push(std::function<void()> job)
    {
        { std::lock_guard lock(m); jobs.push_back(std::move(job)); }
        cv.notify_one();
    }
    void Stop()
    {
        { std::lock_guard lock(m); stop = true; jobs.clear(); }
        cv.notify_all();
        for (auto& t : threads) t.detach();  // a job might be blocked on the network; don't hang exit
        threads.clear();
    }

private:
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::function<void()>> jobs;
    std::vector<std::thread> threads;
    bool stop = false;
};

Pool g_work, g_images, g_prefetch;
std::mutex g_uiMutex;
std::vector<std::function<void()>> g_ui;
}

void Tasks::Init()
{
    g_work.Start(4);
    g_images.Start(2);
    g_prefetch.Start(2);
}

void Tasks::Shutdown()
{
    g_work.Stop();
    g_images.Stop();
    g_prefetch.Stop();
}

void Tasks::Run(std::function<void()> job) { g_work.Push(std::move(job)); }
void Tasks::RunImage(std::function<void()> job) { g_images.Push(std::move(job)); }
void Tasks::RunPrefetch(std::function<void()> job) { g_prefetch.Push(std::move(job)); }

void Ui::Post(std::function<void()> fn)
{
    std::lock_guard lock(g_uiMutex);
    g_ui.push_back(std::move(fn));
}

void Ui::Drain()
{
    std::vector<std::function<void()>> batch;
    {
        std::lock_guard lock(g_uiMutex);
        batch.swap(g_ui);
    }
    for (auto& fn : batch)
    {
        try { fn(); }
        catch (const std::exception& e) { Log(std::string("UI callback error: ") + e.what()); }
    }
}
