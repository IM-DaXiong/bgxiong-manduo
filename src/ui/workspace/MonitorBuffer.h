#pragma once

#include "media/MonitorReader.h"
#include "MonitorPictures.h"
#include <QCache>
#include <QtConcurrentRun>
#include <atomic>
#include <condition_variable>
#include <chrono>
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
        // The serial worker can resume at the idle prefetch boundary
        // without seeking back through a GOP when Play is pressed.
        std::unique_ptr<Reader> warm;
        explicit State(bool composite=false):pictures(true,composite) {}
        MonitorPictures pictures;
        std::chrono::steady_clock::time_point lastRead{};
        std::shared_ptr<Reader::History> history;
        QCache<int,QImage> seeks{160*1024}; // KiB
        int head=-1, failed=-1, readyThrough=-1;
        bool running=false, playing=false, suspended=false;
    };
    const bool composite_;
    std::shared_ptr<State> state_;
    std::filesystem::path file_;
    manduo::Rational rate_{};
    int resolution_=0;

    static void cancel(State& s) {
        std::lock_guard lock(s.mutex);
        s.cancelled=true;
        s.wake.notify_one();
    }
    static void store(QCache<int,QImage>& cache,int index,const QImage& image) {
        cache.insert(index,new QImage(image),int((image.sizeInBytes()+1023)/1024));
    }
public:
    MonitorBuffer(bool composite=false):composite_(composite),state_(std::make_shared<State>(composite)) {}
    ~MonitorBuffer() { cancel(*state_); }
    void select(const std::filesystem::path& file,manduo::Rational rate,int resolution=0) {
        if (file_==file && rate_==rate && resolution_==resolution) return;
        resolution_=resolution;
        cancel(*state_);
        // Closing a warm decoder or a large AVC history must not serialize
        // the next selection behind the old decoder's GPU teardown.
        auto retired=std::exchange(state_,std::make_shared<State>(composite_));
        (void)QtConcurrent::run([retired=std::move(retired)]{});
        if (!composite_) state_->history=Reader::makeHistory();
        file_=file;
        rate_=rate;
    }
    // Discard cached composited frames (e.g. after live caption edits) without waiting for old decoders.
    void clearCache() {
        cancel(*state_);
        auto retired=std::exchange(state_,std::make_shared<State>(composite_));
        if (!composite_) state_->history=Reader::makeHistory();
        (void)QtConcurrent::run([retired=std::move(retired)]{});
    }
    auto history() const { return state_->history; }
    void suspend(int still=-1,bool inactive=false) {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        // A concurrent exact request for this same head does not obsolete
        // the opening playback window. Moving away still cancels its work.
        if (still>=0 && s.playing && s.head==still) return;
        s.suspended=true;
        if (inactive) {
            s.readyThrough=-1;
            auto old=s.pictures.releaseTail();
            auto history=s.history ? std::exchange(s.history,Reader::makeHistory()) : nullptr;
            if (!old.empty() || history)
                (void)QtConcurrent::run([old=std::move(old),history=std::move(history)]{});
        }
        ++s.epoch;
        s.wake.notify_one();
    }
    // Let the initial burst of decoding and texture conversion finish before
    // starting the device. The ordinary playing watermark also covers replay.
    bool waitingFor(int frame) const {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        return s.running && !s.suspended && s.playing && s.failed<0 &&
               frame>=s.head && frame-s.head<=2 && s.pictures.lookup(frame).isNull();
    }
    bool ready(int n,int end) const {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        if (!s.running || s.suspended) return true;
        const int limit=std::min(end,n+s.pictures.startupLead());
        for (int i=n;i<limit;++i)
            if (s.pictures.lookup(i).isNull()) return false;
        return true;
    }
    QImage lookup(int n,bool allowSmall) {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        auto picture=s.pictures.lookup(n);
        if (!picture.isNull()) {
            s.lastRead=std::chrono::steady_clock::now();
            return picture;
        }
        if (allowSmall)
            if (auto* p=s.seeks.object(n)) return *p;
        return {};
    }
    // A long-idle window can still have a complete queue whose pages
    // have left the working set. A texture upload would fault them back
    // on the render thread after audio has started. Read ahead off-thread
    // using shared image storage, without pinning or duplicating frames.
    QFuture<void> prepareResident(int frame,int end,const std::shared_ptr<std::atomic_bool>& cancelled) {
        std::vector<QImage> opening;
        {
            auto& s=*state_;
            std::lock_guard lock(s.mutex);
            if (std::chrono::steady_clock::now()-s.lastRead<std::chrono::seconds(30)) return {};
            const int lead=s.pictures.startupLead();
            for (int i=frame;i<end && i-frame<lead;++i) {
                auto image=s.pictures.lookup(i);
                if (image.sizeInBytes()<16*1024*1024) break;
                opening.push_back(std::move(image));
            }
        }
        if (opening.empty()) return {};
        return QtConcurrent::run([opening=std::move(opening),cancelled] {
            for (const auto& image:opening) {
                const volatile uchar* data=image.constBits();
                for (qsizetype offset=0;offset<image.sizeInBytes();offset+=4096) {
                    if (cancelled->load(std::memory_order_relaxed)) return;
                    (void)data[offset];
                }
            }
        });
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
        (void)QtConcurrent::run([state=state_,end,resolution=resolution_,fetch=std::move(fetch)] {
            auto& s=*state;
            try {
                auto owner=std::move(s.warm);
                if (!owner) owner=std::make_unique<Reader>(Reader::Mode::Native);
                auto& reader=*owner;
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
                    if (next>=end) {
                        if (next>=end && ahead<=s.pictures.lead()) s.readyThrough=end;
                        break;
                    }
                    // Let the reader sleep near the front of a playing GOP
                    // instead of reopening and seeking on each refill.
                    // Release the pool thread once an idle window is ready.
                    if (ahead>=std::min(s.playing?64:6,s.pictures.lead())) {
                        if (!s.playing) {
                            s.warm=std::move(owner);
                            break;
                        }
                        const int head=s.head;
                        if (!s.wake.wait_for(guard,std::chrono::milliseconds(500),
                                [&]{return obsolete() || s.head!=head;})) {
                            // Opening a project primes both visible heads as
                            // playing. Preserve their decoder positions while
                            // the user inspects the bin, not the pool threads.
                            if (head==0) s.warm=std::move(owner);
                            break;
                        }
                        continue;
                    }
                    if (!s.pictures.lookup(next).isNull()) {
                        ++next;
                        continue;
                    }
                    guard.unlock();
                    auto image=fetch(reader,next,resolution,obsolete);
                    auto thumb=image.isNull() ? image :
                        image.scaled(384,384,Qt::KeepAspectRatio,Qt::FastTransformation);
                    guard.lock();
                    if (obsolete()) continue;
                    if (image.isNull()) { s.failed=next; break; }
                    if (s.lastRead==std::chrono::steady_clock::time_point{})
                        s.lastRead=std::chrono::steady_clock::now();
                    reader.recycle(s.pictures.insert(next,image));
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
