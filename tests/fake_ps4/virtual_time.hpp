// Time for the fake console. Nothing really sleeps: when every plugin thread is asleep, the clock jumps to the next
// wake-up. Minutes of console time pass in milliseconds, and always in the same way.
#pragma once

#include <stdint.h>

#include <condition_variable>
#include <mutex>
#include <set>

class VirtualTime {
public:
    uint64_t Now() {
        std::lock_guard lock(mutex_);
        return now_;
    }

    void ThreadStarted() {
        std::lock_guard lock(mutex_);
        ++alive_;
        ++running_;
    }

    void ThreadEnded() {
        std::lock_guard lock(mutex_);
        --alive_;
        --running_;
        Advance();
    }

    void Sleep(uint64_t us) {
        std::unique_lock lock(mutex_);
        const auto wake = wakes_.insert(now_ + us);
        --running_;
        Advance();
        changed_.wait(lock, [&] { return now_ >= *wake && !over_; });
        wakes_.erase(wake);
        ++running_;
    }

    // A system call that never comes back.
    [[noreturn]] void BlockForever() {
        std::unique_lock lock(mutex_);
        --running_;
        Advance();
        for (;;) changed_.wait(lock);
    }

    // Runs the plugin's threads until they have all ended or `limitUs` is reached. true = they all ended.
    bool RunUntil(uint64_t limitUs) {
        std::unique_lock lock(mutex_);
        limit_ = limitUs;
        --running_;  // the caller counted as running until now, so that nothing ran ahead of it
        Advance();
        changed_.wait(lock, [&] { return alive_ == 0 || over_; });
        return alive_ == 0;
    }

private:
    void Advance() {
        if (running_ > 0 || over_) return;
        if (wakes_.empty() || *wakes_.begin() > limit_) {
            over_ = true;
        } else if (*wakes_.begin() > now_) {
            now_ = *wakes_.begin();
        }
        changed_.notify_all();
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::multiset<uint64_t> wakes_;
    uint64_t now_ = 1'000'000;
    uint64_t limit_ = UINT64_MAX;
    int alive_ = 0;
    int running_ = 1;  // the thread that calls plugin_load and then RunUntil
    bool over_ = false;
};
