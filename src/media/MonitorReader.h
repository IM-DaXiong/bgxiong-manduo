#pragma once
#include "Engine.h"
#include <QImage>
#include <future>

namespace manduo::media {
// Serial use by one monitor job at a time. Never used for export.
class MonitorReader {
public:
    // Native keeps the source dimensions through decoding and composition.
    enum class Mode { Interactive, ReadAhead, Playback, Native };
    struct History;
    static std::shared_ptr<History> makeHistory();
    void recycle(QImage image) { spare_=std::move(image); }
    explicit MonitorReader(Mode mode = Mode::Interactive);
    ~MonitorReader();
    static std::optional<SourceInfo> indexedTiming(const std::filesystem::path&);
    static bool supportsSize(int width,int height);
    // Prime the existing interactive decoder without publishing a picture.
    void prepareReverseSeek(const std::filesystem::path&, Rational, int frame,
                            const std::function<bool()>& obsolete,
                            const std::shared_ptr<History>& history = {});
    QImage source(const std::filesystem::path&, Rational rate, int frame, int limit,
                  const std::function<bool()>& obsolete, QSize required = {},
                  const std::shared_ptr<History>& history = {});
    QImage program(const Sequence&, const MediaInputs&, int frame, int limit,
                   const std::function<bool()>& obsolete, bool includeCaptions = true);
private:
    struct Device;
    const Mode mode_;
    QImage spare_;
    std::unique_ptr<Device> device_;
    struct Reader;
    std::unique_ptr<Reader> current_, previous_;
    std::filesystem::path incomingPath_;
    std::future<std::unique_ptr<Reader>> incoming_;
};
bool overlayMonitorCaptions(QImage&, const std::vector<Cue>&, int64_t);
}
