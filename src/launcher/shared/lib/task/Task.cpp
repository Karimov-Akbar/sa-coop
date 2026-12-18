#include "shared/lib/task/Task.h"

#include <mutex>
#include <thread>
#include <vector>

namespace coop::launcher::task {

namespace {
std::mutex g_lock;
std::vector<std::function<void()>> g_posted;
void (*g_wake)() = nullptr;
}  // namespace

void Async(std::function<void()> work) { std::thread(std::move(work)).detach(); }

void Post(std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> lock(g_lock);
        g_posted.push_back(std::move(fn));
    }
    if (g_wake) g_wake();
}

void SetWake(void (*wake)()) { g_wake = wake; }

void RunPosted() {
    std::vector<std::function<void()>> run;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        run.swap(g_posted);
    }
    for (auto& fn : run) fn();
}

}  // namespace coop::launcher::task
