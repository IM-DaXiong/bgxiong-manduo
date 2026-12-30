#pragma once
#include "Engine.h"
#include <QImage>

namespace manduo::media {
// Serial use by one monitor job at a time. Never used for export.
class MonitorReader {
public:
    // A sequential worker scales on the CPU without reading back 4K GPU surfaces.
    enum class Mode { Interactive, ReadAhead, Playback };
    explicit MonitorReader(Mode mode = Mode::Interactive);
    ~MonitorReader();
    static bool supportsSize(int width,int height);
    // Prime the existing interactive decoder without publishing a picture.
    void prepareReverseSeek(const std::filesystem::path&, Rational, int frame,
                            const std::function<bool()>& obsolete);
    QImage source(const std::filesystem::path&, Rational rate, int frame, int limit,
                  const std::function<bool()>& obsolete, QSize required = {});
    QImage program(const Sequence&, const MediaInputs&, int frame, int limit,
                   const std::function<bool()>& obsolete);
private:
    struct Device;
    const Mode mode_;
    std::unique_ptr<Device> device_;
    struct Reader;
    std::unique_ptr<Reader> current_, previous_;
};
bool overlayMonitorCaptions(QImage&, const std::vector<Cue>&, int64_t);
}
