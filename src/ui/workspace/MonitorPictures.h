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
public:
    explicit MonitorPictures(bool keepOpening=false) : keepOpening_(keepOpening) {}
    int lead() const { return slots_.empty()?96:std::max(1,std::min(96,int(slots_.size())-8)); }
    QImage lookup(int frame) const {
        if (slots_.empty() || frame<0) return {};
        const auto& entry=size_t(frame)<opening_.size() ? opening_[size_t(frame)] :
            slots_[size_t(frame)%slots_.size()];
        return entry.frame==frame ? entry.image : QImage{};
    }
    void insert(int frame,const QImage& image) {
        if (frame<0 || image.isNull()) return;
        if (image.sizeInBytes()>largest_) {
            largest_=image.sizeInBytes();
            const auto capacity=std::clamp<qsizetype>(192*1024*1024/largest_,1,128);
            // Replay from EOF starts the decoder cold. Keep the opening
            // pictures inside the same budget while it seeks and refills.
            opening_.assign(keepOpening_?std::min<qsizetype>(20,capacity/4):0,Entry{});
            slots_.assign(size_t(capacity)-opening_.size(),Entry{});
        }
        auto& entry=size_t(frame)<opening_.size() ? opening_[size_t(frame)] :
            slots_[size_t(frame)%slots_.size()];
        entry={frame,image};
    }
};
