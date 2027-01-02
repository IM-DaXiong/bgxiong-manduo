#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace manduo::application {

struct TimedUnit {
    int64_t startMs{0};
    int64_t endMs{0};
    std::string text;
};

struct TimedSegment {
    int64_t startMs{0};
    int64_t endMs{0};
    std::string text;
    std::vector<TimedUnit> units;
    std::string speaker;
    bool review{false};
};

struct SubtitleLengthPrefs {
    int minChars{6};
    int maxChars{16};
};

struct LayoutResult {
    std::vector<TimedSegment> cues;
    int mergedCount{0};
    int splitCount{0};
    int overflowCount{0};
};

bool validateLengthPrefs(int minChars, int maxChars, std::string* errorOut = nullptr);
int countCaptionChars(const std::string& utf8);
bool hasSentenceEndPunct(const std::string& utf8);
bool hasClausePunct(const std::string& utf8);

std::vector<TimedSegment> mergeShortCues(const std::vector<TimedSegment>& cues,
                                         const SubtitleLengthPrefs& prefs,
                                         int* mergedCountOut = nullptr);

std::vector<TimedSegment> splitLongCue(const TimedSegment& seg,
                                       const SubtitleLengthPrefs& prefs,
                                       bool* overflowOut = nullptr);

LayoutResult layoutRecognizedSubtitles(const std::vector<TimedSegment>& segments,
                                       const SubtitleLengthPrefs& prefs);

}  // namespace manduo::application
