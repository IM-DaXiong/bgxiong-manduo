#pragma once
#include "Engine.h"
#include <QImage>

namespace manduo::media {

// Immutable, monitor-only layers for one paused frame. No live engine,
// audio device or export state crosses the worker boundary.
struct TransformLayers {
    QImage below, subject, above;
    bool prepare(Sequence sequence, const MediaInputs& paths, int frame, const Id& selected, int viewportPixels);
};

} // namespace manduo::media
