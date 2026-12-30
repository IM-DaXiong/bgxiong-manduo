#pragma once

#include "media/MonitorReader.h"
#include "MonitorPictures.h"
#include <QCache>
#include <QtConcurrentRun>
#include <atomic>
#include <condition_variable>
#include <mutex>

// One window per monitor and immutable graph. Decoding never holds the
// cache lock. Only the UI calls lookup/prime, workers own their decoders.
class MonitorBuffer {
    using Reader=manduo::media::MonitorReader;
    struct State {
        std::mutex mutex;
        std::condition_variable wake;
        std::atomic_bool cancelled{};
        std::atomic_uint epoch{};
        MonitorPictures pictures{true}; // reserve opening frames for replay
        QCache<int,QImage> seeks{160*1024}; // KiB
        int head=-1, failed=-1, readyThrough=-1;
        bool running=false, playing=false, suspended=false;
    };
    std::shared_ptr<State> state_=std::make_shared<State>();
    std::filesystem::path file_;
    manduo::Rational rate_{};

    static void cancel(State& s) {
        std::lock_guard lock(s.mutex);
        s.cancelled=true;
        s.wake.notify_one();
    }
    static void store(QCache<int,QImage>& cache,int index,const QImage& image) {
        cache.insert(index,new QImage(image),int((image.sizeInBytes()+1023)/1024));
    }
public:
    ~MonitorBuffer() { cancel(*state_); }
    void select(const std::filesystem::path& file,manduo::Rational rate) {
        if (file_==file && rate_==rate) return;
        cancel(*state_);
        state_=std::make_shared<State>();
        file_=file;
        rate_=rate;
    }
    void suspend(int still=-1) {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        // A concurrent exact request for this same head does not obsolete
        // the opening playback window. Moving away still cancels its work.
        if (still>=0 && s.playing && s.head==still) return;
        s.suspended=true;
        ++s.epoch;
        s.wake.notify_one();
    }
    // Start with a contiguous runway, not a full steady-state queue.
    // The worker continues to fill the ordinary playing watermark.
    bool ready(int n,int end) const {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        if (!s.running || s.suspended) return true;
        const int limit=std::min(end,n+std::min(12,s.pictures.lead()));
        for (int i=n;i<limit;++i)
            if (s.pictures.lookup(i).isNull()) return false;
        return true;
    }
    QImage lookup(int n,bool allowSmall) {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        auto picture=s.pictures.lookup(n);
        if (!picture.isNull()) return picture;
        if (allowSmall)
            if (auto* p=s.seeks.object(n)) return *p;
        return {};
    }
    template<class Fetch>
    void prime(int n,int end,bool playing,Fetch fetch) {
        if (n<0 || n>=end) return;
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        s.suspended=false;
        if (s.running && (n<s.head || n-s.head>8 || playing!=s.playing)) {
            ++s.epoch;
            s.wake.notify_one();
        }
        s.head=n;
        s.playing=playing;
        if (s.running) { s.wake.notify_one(); return; }
        if (n==s.failed || (s.readyThrough==end && n>=end-s.pictures.lead() && !s.pictures.lookup(n).isNull())) return;
        s.readyThrough=-1;
        s.running=true;
        (void)QtConcurrent::run([state=state_,end,fetch=std::move(fetch)] {
            auto& s=*state;
            try {
                Reader reader(Reader::Mode::Playback);
                int next=-1;
                unsigned revision=0;
                std::unique_lock guard(s.mutex);
                while (!s.cancelled && !s.suspended) {
                    if (revision!=s.epoch.load() || next<s.head) {
                        next=s.head;
                        revision=s.epoch.load();
                    }
                    const auto obsolete=[&]{return s.cancelled || revision!=s.epoch.load();};
                    const int ahead=next-s.head;
                    if (next>=end || ahead>=768) {
                        if (next>=end && ahead<=s.pictures.lead()) s.readyThrough=end;
                        break;
                    }
                    // Let the reader sleep near the front of a playing GOP
                    // instead of reopening and seeking on each refill.
                    // Leave room between the idle and playing watermarks.
                    // When play starts with a primed head, avoid a second GPU
                    // seek in the same instant as the audio device opens.
                    if (s.playing && ahead>=std::min(64,s.pictures.lead())) {
                        const int head=s.head;
                        if (!s.wake.wait_for(guard,std::chrono::milliseconds(500),
                                [&]{return obsolete() || s.head!=head;})) break;
                        continue;
                    }
                    const bool small=ahead>=s.pictures.lead();
                    if (!s.pictures.lookup(next).isNull() || (small && s.seeks.contains(next))) {
                        ++next;
                        continue;
                    }
                    guard.unlock();
                    auto image=fetch(reader,next,small?384:960,obsolete);
                    auto thumb=small || image.isNull() ? image :
                        image.scaled(384,384,Qt::KeepAspectRatio,Qt::FastTransformation);
                    // Qt can upload this format without converting every RGB24
                    // image on the presentation thread.
                    if (!small && !image.isNull())
                        image=image.convertToFormat(QImage::Format_RGB32);
                    guard.lock();
                    if (obsolete()) continue;
                    if (image.isNull()) { s.failed=next; break; }
                    if (!small) s.pictures.insert(next,image);
                    store(s.seeks,next,thumb);
                    ++next;
                }
                s.running=false;
            } catch (const std::exception&) {
                std::lock_guard guard(s.mutex);
                s.running=false;
                s.failed=s.head;
            }
        });
    }
};
