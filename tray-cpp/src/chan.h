// A multi-producer queue with a timed receive: the threads' mailboxes.
#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>

template <class T>
class Chan {
public:
    void send(T v) {
        {
            std::lock_guard lk(mu_);
            q_.push_back(std::move(v));
        }
        cv_.notify_one();
    }

    std::optional<T> recv(std::chrono::milliseconds wait) {
        std::unique_lock lk(mu_);
        if (!cv_.wait_for(lk, wait, [&] { return !q_.empty(); })) return std::nullopt;
        T v = std::move(q_.front());
        q_.pop_front();
        return v;
    }

    std::optional<T> try_recv() { return recv(std::chrono::milliseconds(0)); }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<T> q_;
};
