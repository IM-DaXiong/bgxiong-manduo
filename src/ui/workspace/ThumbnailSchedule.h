#pragma once
#include <condition_variable>
#include <memory>
#include <mutex>

// MLT closes avformat producers while holding its process-wide cache lock.
// Keep background video decoders, including their destructors, outside live
// monitoring. The UI only changes admission and checks for a safe point.
class ThumbnailSchedule {
    std::mutex mutex_;
    std::condition_variable resumed_;
    bool playing_=false, closing_=false;
    unsigned active_=0;
public:
    void setPlaying(bool playing) {
        std::lock_guard lock(mutex_);
        playing_=playing;
        if (!playing) resumed_.notify_all();
    }
    void close() {
        std::lock_guard lock(mutex_);
        closing_=true;
        playing_=false;
        resumed_.notify_all();
    }
    bool idle() {
        std::lock_guard lock(mutex_);
        return active_==0;
    }
    // Independent PCM never touches the MLT producer cache. A tile
    // already decoding can finish, but no new tiles are admitted.
    bool blocksPlayback(bool usesGraph) { return usesGraph && !idle(); }
    class Decode {
        std::shared_ptr<ThumbnailSchedule> state_;
    public:
        explicit Decode(std::shared_ptr<ThumbnailSchedule> state):state_(std::move(state)) {
            if (!state_) return; // synchronous foreground request
            std::unique_lock lock(state_->mutex_);
            state_->resumed_.wait(lock,[this]{return !state_->playing_;});
            ++state_->active_;
        }
        Decode(const Decode&)=delete;
        Decode& operator=(const Decode&)=delete;
        ~Decode() {
            if (!state_) return;
            std::lock_guard lock(state_->mutex_);
            --state_->active_;
        }
        bool continueWork() {
            if (!state_) return true;
            std::unique_lock lock(state_->mutex_);
            if (!state_->playing_) return !state_->closing_;
            --state_->active_;
            state_->resumed_.wait(lock,[this]{return !state_->playing_;});
            ++state_->active_;
            return !state_->closing_;
        }
    };
};
