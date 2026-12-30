#pragma once
#include <QImage>
#include <algorithm>
#include <vector>

// A playback read must not promote the frame just consumed above the
// upcoming frames. Slots are reused by distance, independently of reads.
class MonitorPictures {
    struct Entry { int frame=-1; QImage image; };
    std::vector<Entry> slots_, opening_;
    qsizetype largest_=0;
    const bool keepOpening_;
    const bool composite_;
public:
    explicit MonitorPictures(bool keepOpening=false,bool composite=false)
        : keepOpening_(keepOpening),composite_(composite) {}
    std::vector<QImage> releaseTail() {
        std::vector<QImage> released;
        for (auto& e:slots_) {
            if (!e.image.isNull()) released.push_back(std::move(e.image));
            e.frame=-1;
        }
        return released;
    }
    int lead() const {
        const int reserve=largest_>=16*1024*1024 ? 3 : 8;
        return slots_.empty()?96:std::clamp(int(slots_.size())-reserve,1,96);
    }
    // Bound cold-start latency without reducing the rolling decode lead.
    // Keep the longer runway for inexpensive proxy and small frames.
    int startupLead() const {
        const bool large=largest_>=16*1024*1024;
        return std::min(lead(),composite_ ? (large?8:16) : (large?6:12));
    }
    QImage lookup(int frame) const {
        if (slots_.empty() || frame<0) return {};
        const auto& entry=size_t(frame)<opening_.size() ? opening_[size_t(frame)] :
            slots_[size_t(frame)%slots_.size()];
        return entry.frame==frame ? entry.image : QImage{};
    }
    QImage insert(int frame,const QImage& image) {
        if (frame<0 || image.isNull()) return {};
        if (image.sizeInBytes()>largest_) {
            largest_=image.sizeInBytes();
            // At UHD each RGB32 image is ~32 MiB. Budget a bounded lead
            // across a cut, including the time to open the incoming GOP.
            const auto budget=(largest_>=16*1024*1024 ? (composite_?1152:768) : 192)*1024*1024;
            const auto capacity=std::clamp<qsizetype>(budget/largest_,1,128);
            // Replay from EOF starts the decoder cold. Keep the opening
            // pictures inside the same budget while it seeks and refills.
            opening_.assign(keepOpening_?std::min<qsizetype>(composite_?8:20,capacity/4):0,Entry{});
            slots_.assign(size_t(capacity)-opening_.size(),Entry{});
        }
        auto& entry=size_t(frame)<opening_.size() ? opening_[size_t(frame)] :
            slots_[size_t(frame)%slots_.size()];
        auto old=std::move(entry.image);
        entry={frame,image};
        return old;
    }
};
