#include "Gui/Worker.h"

#include <memory>
#include <utility>

namespace sim36::gui {

Worker::Worker(HWND window) : window_(window), thread_([this] { loop(); }) {}

Worker::~Worker()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        stopping_ = true;
    }
    wake_.notify_one();
    thread_.join();
    MSG m{};
    while (PeekMessageW(&m, window_, WM_APP_WORKED, WM_APP_WORKED, PM_REMOVE)) delete reinterpret_cast<Function*>(m.lParam);
}

void Worker::post(Function work, Function done)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        queue_.push_back({std::move(work), std::move(done)});
    }
    wake_.notify_one();
}

void Worker::finish(LPARAM lp)
{
    const std::unique_ptr<Function> done(reinterpret_cast<Function*>(lp));
    if (*done) (*done)();
}

void Worker::loop()
{
    for (;;) {
        Item item;
        {
            std::unique_lock<std::mutex> lock(gate_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            item = std::move(queue_.front());
            queue_.pop_front();
        }
        item.work();
        auto done = std::make_unique<Function>(std::move(item.done));
        if (PostMessageW(window_, WM_APP_WORKED, 0, reinterpret_cast<LPARAM>(done.get())) != 0) done.release();
    }
}

}  // namespace sim36::gui
