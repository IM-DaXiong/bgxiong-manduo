#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <vector>

namespace manduo::media {
// Only allocated by the explicit real-window test. Publish each slot once,
// including from background workers that may outlive a cancelled play request.
struct PlaybackTrace {
    using Time=std::int64_t;
    static Time now() {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    struct Row {
        Time time;
        const char* kind;
        Time position, available, duration, value, extra;
    };
    struct Lane {
        struct Entry { Row row{}; std::atomic_bool ready{}; };
        std::vector<Entry> entries;
        std::atomic_size_t count{0};
        explicit Lane(size_t capacity=16384):entries(capacity) {}
        void put(Row row) noexcept {
            const auto index=count.fetch_add(1,std::memory_order_relaxed);
            if (index>=entries.size()) return;
            entries[index].row=row;
            entries[index].ready.store(true,std::memory_order_release);
        }
    };
    Lane mixes,callbacks,wakes,closes;
    // The test owns this storage through process exit. A live stream captures
    // the pointer once before the decoder and the device are started.
    static inline std::atomic<PlaybackTrace*> capture{};
};
}
