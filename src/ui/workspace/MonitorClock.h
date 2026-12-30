#pragma once
#include <cstdint>

namespace manduo::monitor {
// The device still owns time. A brief overload should cost at most one
// picture at a sync, not the whole backlog. A real suspend must re-anchor.
inline int64_t nextPicture(int64_t current,int64_t deviceFrame,int64_t first,int64_t end,
                           double rate,bool loop,bool nextReady=false) {
    if (loop || deviceFrame<=current+1 || current>=end-1 || rate<=0) return deviceFrame;
    const auto backlog=deviceFrame-current-1;
    if (backlog>rate*.25) return deviceFrame;
    const bool opening=current>=first && current-first<rate*.5;
    // When the sequential reader is ahead, let a short window stall
    // drain through successive scene syncs without discarding ready frames.
    // Keep the old catch-up bound for starvation and a hard resume limit.
    if (backlog<=rate*((opening || nextReady)?.120:.080)) return current+1;
    return current+2;
}
}
