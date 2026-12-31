// One background thread for a page's slow work.
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#include "Gui/Win32.h"

namespace sim36::gui {

// Posted to the worker's window, which then calls Worker::finish(lParam).
constexpr UINT WM_APP_WORKED = WM_APP + 20;

class Worker {
public:
    using Function = std::function<void()>;

    // The window must live until the worker is destroyed.
    explicit Worker(HWND window);
    // Finishes the work that is running and drops the rest.
    ~Worker();
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;

    // `work` runs on the thread, in the order posted; then `done` runs on
    // the window's thread.
    void post(Function work, Function done);
    static void finish(LPARAM lp);

private:
    struct Item {
        Function work;
        Function done;
    };
    void loop();

    HWND window_;
    std::mutex gate_;
    std::condition_variable wake_;
    std::deque<Item> queue_;
    bool stopping_ = false;
    std::thread thread_;
};

}  // namespace sim36::gui
