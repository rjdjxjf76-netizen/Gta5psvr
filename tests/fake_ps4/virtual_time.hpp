// Time for the fake console. Nothing really sleeps: when every plugin thread is asleep, the clock jumps to the next
// wake-up. Minutes of console time pass in milliseconds, and always in the same way.
#pragma once

#include <stdint.h>

#include <condition_variable>
#include <map>
#include <mutex>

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
        Sleeper self;
        sleepers_.emplace(now_ + us, &self);
        --running_;
        Advance();
        self.wake.wait(lock, [&] { return self.awake; });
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
    struct Sleeper {
        std::condition_variable wake;
        bool awake = false;
    };

    // Only the threads whose time has come are woken, so that thousands of short sleeps stay cheap.
    void Advance() {
        if (running_ > 0 || over_) {
            if (alive_ == 0) changed_.notify_all();
            return;
        }
        if (sleepers_.empty() || sleepers_.begin()->first > limit_) {
            over_ = true;
            changed_.notify_all();
            return;
        }
        if (sleepers_.begin()->first > now_) now_ = sleepers_.begin()->first;
        while (!sleepers_.empty() && sleepers_.begin()->first <= now_) {
            Sleeper* const sleeper = sleepers_.begin()->second;
            sleepers_.erase(sleepers_.begin());
            sleeper->awake = true;
            ++running_;
            sleeper->wake.notify_one();
        }
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::multimap<uint64_t, Sleeper*> sleepers_;
    uint64_t now_ = 1'000'000;
    uint64_t limit_ = UINT64_MAX;
    int alive_ = 0;
    int running_ = 1;  // the thread that calls plugin_load and then RunUntil
    bool over_ = false;
};
