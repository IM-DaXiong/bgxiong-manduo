#pragma once
#include "media/MonitorReader.h"
#include <QtConcurrentRun>
#include <QCache>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>

// One producer per monitor and immutable edit graph. An indexed ring, not
// recency of access, protects the next pictures when history is consulted.
class MonitorBuffer final {
    using Reader=manduo::media::MonitorReader;
    static constexpr int slotsCount=88, ahead=72;
    struct Slot { int frame=-1; QImage image; };
    struct State {
        std::mutex mutex;
        std::condition_variable wake;
        std::atomic_uint revision{0};
        std::array<Slot,slotsCount> pictures; // at most 88 960 x 960 RGB24
        QCache<int,QImage> thumbnails{192*1024}; // KiB, scrub only
        int head=-1, end=0, failure=-1;
        bool running=false, suspended=true, playing=false;

        QImage picture(int n) const {
            const auto& slot=pictures[n%slotsCount];
            return slot.frame==n ? slot.image : QImage{};
        }
    };
    std::shared_ptr<State> state_=std::make_shared<State>();
    std::filesystem::path file_;
    manduo::Rational rate_{};
public:
    ~MonitorBuffer() { suspend(); }
    void select(const std::filesystem::path& file,manduo::Rational rate) {
        if (file_==file && rate_==rate) return;
        suspend();
        state_=std::make_shared<State>();
        file_=file;
        rate_=rate;
    }
    void suspend() {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        if (s.suspended) return;
        s.suspended=true;
        ++s.revision;
        s.wake.notify_one();
    }
    QImage lookup(int frame,bool thumb) const {
        if (frame<0) return {};
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        auto image=s.picture(frame);
        if (image.isNull() && thumb)
            if (const auto* p=s.thumbnails.object(frame)) return *p;
        return image;
    }
    bool failed(int n) const {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        return s.failure>=0 && n>=s.failure;
    }

    template<class Fetch>
    void prime(int n,int end,bool playing,Fetch fetch) {
        if (n<0 || n>=end) return;
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        if (s.suspended || n<s.head || n-s.head>=ahead || end!=s.end) {
            ++s.revision;
            s.failure=-1;
        }
        s.head=n;
        s.end=end;
        s.playing=playing;
        s.suspended=false;
        if (s.running) { s.wake.notify_one(); return; }
        if (s.failure>=0 || (end-n<=ahead && !s.picture(n).isNull() && !s.picture(end-1).isNull())) {
            if (s.failure>=0) return;
            int i=n;
            while (i<end && !s.picture(i).isNull()) ++i;
            if (i==end) return;
        }
        s.running=true;
        (void)QtConcurrent::run([state=state_,fetch=std::move(fetch)] {
            auto& s=*state;
            try {
                Reader reader(Reader::Mode::ReadAhead);
                std::unique_lock guard(s.mutex);
                int next=s.head;
                unsigned revision=s.revision;
                while (!s.suspended) {
                    if (revision!=s.revision) {
                        revision=s.revision;
                        next=s.head;
                    }
                    // Do not seek when a single exposure is late. Decode
                    // sequentially and skip converting obsolete history.
                    if (next<s.head) next=s.head;
                    if (next>=s.end || next-s.head>=ahead) {
                        const int head=s.head;
                        if (!s.wake.wait_for(guard,std::chrono::seconds(s.playing?1:3),
                            [&]{return revision!=s.revision || s.head!=head;})) break;
                        continue;
                    }
                    if (!s.picture(next).isNull()) { ++next; continue; }
                    const auto obsolete=[&]{return revision!=s.revision;};
                    guard.unlock();
                    auto image=fetch(reader,next,obsolete);
                    auto thumb=image.scaled(384,384,Qt::KeepAspectRatio,Qt::FastTransformation);
                    guard.lock();
                    if (obsolete()) continue;
                    if (image.isNull()) { s.failure=next; break; }
                    s.pictures[next%slotsCount]={next,image};
                    s.thumbnails.insert(next,new QImage(thumb),int((thumb.sizeInBytes()+1023)/1024));
                    ++next;
                }
                s.running=false;
            } catch (const std::exception&) {
                std::lock_guard guard(s.mutex);
                s.running=false;
                s.failure=s.head;
            }
        });
    }
};
