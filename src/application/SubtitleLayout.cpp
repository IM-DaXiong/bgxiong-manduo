#include "SubtitleLayout.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <vector>

namespace manduo::application {
namespace {

struct CodePoint {
    uint32_t value{0};
    size_t start{0};
    size_t end{0};
};

std::vector<CodePoint> decodeUtf8(const std::string& s) {
    std::vector<CodePoint> out;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0;
        size_t len = 1;
        if ((c & 0x80) == 0) {
            cp = c;
            len = 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
            len = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6)
                 | (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            len = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12)
                 | ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6)
                 | (static_cast<unsigned char>(s[i + 3]) & 0x3F);
            len = 4;
        } else {
            cp = c;
            len = 1;
        }
        out.push_back({cp, i, i + len});
        i += len;
    }
    return out;
}

bool isCombiningMark(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF)
           || (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF)
           || (cp >= 0xFE20 && cp <= 0xFE2F) || cp == 0x200D;
}

bool isAsciiWord(uint32_t cp) {
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || cp == '\'' || cp == '-';
}

bool isAsciiDigit(uint32_t cp) {
    return (cp >= '0' && cp <= '9') || cp == '.' || cp == ',';
}

bool isSentenceEndCp(uint32_t cp) {
    return cp == 0x3002 /*。*/ || cp == '.' || cp == '!' || cp == '?'
           || cp == 0xFF01 /*！*/ || cp == 0xFF1F /*？*/ || cp == 0x2026 /*…*/;
}

bool isClauseCp(uint32_t cp) {
    return cp == 0xFF0C /*，*/ || cp == ',' || cp == 0x3001 /*、*/ || cp == ';'
           || cp == 0xFF1B /*；*/ || cp == ':' || cp == 0xFF1A /*：*/ || cp == 0x2014 /*—*/;
}

bool endsWithAsciiWord(const std::string& s) {
    if (s.empty()) return false;
    const auto c = static_cast<unsigned char>(s.back());
    return std::isalnum(c) != 0;
}

bool startsWithAsciiWord(const std::string& s) {
    if (s.empty()) return false;
    const auto c = static_cast<unsigned char>(s.front());
    return std::isalnum(c) != 0;
}

std::string trimSpaces(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool isSafeBoundaryBetween(const std::string& left, const std::string& right) {
    if (left.empty() || right.empty()) return false;
    const auto l = decodeUtf8(left);
    const auto r = decodeUtf8(right);
    if (l.empty() || r.empty()) return false;
    const uint32_t lc = l.back().value;
    const uint32_t rc = r.front().value;
    if (isCombiningMark(rc) || rc == 0xFE0F || rc == 0x200D) return false;
    if (isAsciiWord(lc) && isAsciiWord(rc)) return false;
    if (isAsciiDigit(lc) && (isAsciiDigit(rc) || isAsciiWord(rc) || rc == '%')) return false;
    return true;
}

std::string joinText(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (endsWithAsciiWord(a) && startsWithAsciiWord(b)) return a + " " + b;
    return a + b;
}

std::string lastNonSpaceUtf8(const std::string& s) {
    const auto cps = decodeUtf8(s);
    for (size_t i = cps.size(); i > 0; --i) {
        const auto cp = cps[i - 1];
        if (cp.value != ' ' && cp.value != '\t' && cp.value != '\n' && cp.value != '\r') {
            return s.substr(cp.start, cp.end - cp.start);
        }
    }
    return {};
}

bool isEllipsisEnd(const std::string& s) {
    const auto t = trimSpaces(s);
    if (t.size() >= 3 && t.substr(t.size() - 3) == "...") return true;
    return false;
}

}  // namespace

bool validateLengthPrefs(int minChars, int maxChars, std::string* errorOut) {
    if (minChars < 1 || maxChars < 1 || minChars > 120 || maxChars > 120) {
        if (errorOut) *errorOut = "字数须为 1–120 之间的整数";
        return false;
    }
    if (minChars > maxChars) {
        if (errorOut) *errorOut = "建议最短不能大于最长字数";
        return false;
    }
    return true;
}

int countCaptionChars(const std::string& utf8) {
    const auto cps = decodeUtf8(utf8);
    int n = 0;
    for (const auto& cp : cps) {
        if (cp.value == '\n' || cp.value == '\r') continue;
        ++n;
    }
    return n;
}

bool hasSentenceEndPunct(const std::string& utf8) {
    if (isEllipsisEnd(utf8)) return true;
    const auto last = lastNonSpaceUtf8(utf8);
    if (last.empty()) return false;
    const auto cps = decodeUtf8(last);
    if (cps.empty()) return false;
    return isSentenceEndCp(cps.back().value);
}

bool hasClausePunct(const std::string& utf8) {
    const auto last = lastNonSpaceUtf8(utf8);
    if (last.empty()) return false;
    const auto cps = decodeUtf8(last);
    if (cps.empty()) return false;
    return isClauseCp(cps.back().value);
}

std::vector<TimedSegment> mergeShortCues(const std::vector<TimedSegment>& cues,
                                         const SubtitleLengthPrefs& prefs,
                                         int* mergedCountOut) {
    if (mergedCountOut) *mergedCountOut = 0;
    if (cues.size() < 2) return cues;
    std::vector<TimedSegment> out;
    out.reserve(cues.size());
    out.push_back(cues.front());
    for (size_t i = 1; i < cues.size(); ++i) {
        auto& prev = out.back();
        const auto& next = cues[i];
        const int64_t gap = next.startMs - prev.endMs;
        const bool sameSpeaker = prev.speaker == next.speaker || prev.speaker.empty() || next.speaker.empty();
        const int prevLen = countCaptionChars(prev.text);
        const int nextLen = countCaptionChars(next.text);
        const bool oneShort = prevLen < prefs.minChars || nextLen < prefs.minChars;
        const std::string combined = joinText(prev.text, next.text);
        const int combinedLen = countCaptionChars(combined);
        const bool canMerge = oneShort && sameSpeaker && !prev.review && !next.review
                              && gap >= 0 && gap <= 100
                              && !hasSentenceEndPunct(prev.text) && !hasSentenceEndPunct(next.text)
                              && combinedLen <= prefs.maxChars;
        if (canMerge) {
            prev.endMs = std::max(prev.endMs, next.endMs);
            prev.text = combined;
            if (prev.speaker.empty()) prev.speaker = next.speaker;
            prev.units.insert(prev.units.end(), next.units.begin(), next.units.end());
            if (mergedCountOut) ++(*mergedCountOut);
        } else {
            out.push_back(next);
        }
    }
    return out;
}

std::vector<TimedSegment> splitLongCue(const TimedSegment& seg,
                                       const SubtitleLengthPrefs& prefs,
                                       bool* overflowOut) {
    if (overflowOut) *overflowOut = false;
    if (countCaptionChars(seg.text) <= prefs.maxChars) return {seg};
    // Need real verified timing units to split without interpolating timestamps.
    if (seg.units.size() < 2) {
        if (overflowOut) *overflowOut = true;
        return {seg};
    }
    const size_t m = seg.units.size();
    // Validate units are ordered and non-empty within segment bounds.
    int64_t prevEnd = seg.startMs;
    for (const auto& u : seg.units) {
        if (u.text.empty() || u.endMs < u.startMs || u.startMs < seg.startMs - 1 || u.endMs > seg.endMs + 1) {
            if (overflowOut) *overflowOut = true;
            return {seg};
        }
        prevEnd = u.endMs;
    }
    (void)prevEnd;

    // Prefix text concatenation length for quick slice evaluation.
    std::vector<std::string> rangeText;
    auto buildText = [&](size_t a, size_t b) {
        std::string t;
        for (size_t k = a; k < b; ++k) {
            t = joinText(t, seg.units[k].text);
        }
        return t;
    };

    // Allowed split positions k in [1, m-1].
    std::vector<bool> safeCut(m, false);
    for (size_t k = 1; k < m; ++k) {
        if (seg.units[k].startMs >= seg.units[k - 1].endMs
            && isSafeBoundaryBetween(seg.units[k - 1].text, seg.units[k].text)) {
            safeCut[k] = true;
        }
    }

    const double INF = std::numeric_limits<double>::infinity();
    std::vector<double> dp(m + 1, INF);
    std::vector<int> prev(m + 1, -1);
    dp[0] = 0.0;

    for (size_t i = 0; i < m; ++i) {
        if (!std::isfinite(dp[i])) continue;
        if (i > 0 && !safeCut[i]) continue;
        std::string cur;
        for (size_t j = i + 1; j <= m; ++j) {
            cur = joinText(cur, seg.units[j - 1].text);
            const int len = countCaptionChars(cur);
            if (len > prefs.maxChars) break;
            if (j < m && !safeCut[j]) continue;
            double cost = 10.0;
            // Short orphan tail penalty.
            if (len < prefs.minChars) {
                cost += (prefs.minChars - len) * 6.0;
            }
            // Prefer punctuation and longer pauses at cut points.
            if (j < m) {
                const auto& uLeft = seg.units[j - 1];
                const auto& uRight = seg.units[j];
                if (hasSentenceEndPunct(uLeft.text)) cost -= 9.0;
                else if (hasClausePunct(uLeft.text)) cost -= 5.0;
                const int64_t pauseMs = std::max<int64_t>(0, uRight.startMs - uLeft.endMs);
                cost -= std::min(4.0, pauseMs / 80.0);
            }
            // Balance toward comfortable length without exceeding maxChars.
            const double target = std::min<double>(prefs.maxChars, std::max<double>(prefs.minChars, prefs.maxChars * 0.8));
            cost += std::abs(len - target) * 0.3;
            if (dp[i] + cost < dp[j]) {
                dp[j] = dp[i] + cost;
                prev[j] = static_cast<int>(i);
            }
        }
    }

    if (!std::isfinite(dp[m]) || prev[m] < 0) {
        // Fallback: no valid cut combination covers the whole segment within maxChars.
        if (overflowOut) *overflowOut = true;
        return {seg};
    }

    std::vector<std::pair<size_t, size_t>> ranges;
    for (int cur = static_cast<int>(m); cur > 0; cur = prev[cur]) {
        ranges.push_back({static_cast<size_t>(prev[cur]), static_cast<size_t>(cur)});
    }
    std::reverse(ranges.begin(), ranges.end());

    std::vector<TimedSegment> pieces;
    pieces.reserve(ranges.size());
    for (const auto& [a, b] : ranges) {
        TimedSegment p;
        p.startMs = std::clamp(seg.units[a].startMs, seg.startMs, seg.endMs);
        p.endMs = std::clamp(seg.units[b - 1].endMs, p.startMs, seg.endMs);
        p.text = buildText(a, b);
        p.speaker = seg.speaker;
        p.review = seg.review;
        p.units.assign(seg.units.begin() + static_cast<std::ptrdiff_t>(a),
                       seg.units.begin() + static_cast<std::ptrdiff_t>(b));
        if (p.endMs <= p.startMs || p.text.empty()) {
            if (overflowOut) *overflowOut = true;
            return {seg};
        }
        pieces.push_back(std::move(p));
    }
    return pieces;
}

LayoutResult layoutRecognizedSubtitles(const std::vector<TimedSegment>& segments,
                                       const SubtitleLengthPrefs& prefs) {
    LayoutResult res;
    std::vector<TimedSegment> afterSplit;
    afterSplit.reserve(segments.size());
    for (const auto& seg : segments) {
        if (countCaptionChars(seg.text) > prefs.maxChars) {
            bool overflow = false;
            auto parts = splitLongCue(seg, prefs, &overflow);
            if (overflow) ++res.overflowCount;
            if (parts.size() > 1) res.splitCount += static_cast<int>(parts.size() - 1);
            for (auto& p : parts) afterSplit.push_back(std::move(p));
        } else {
            afterSplit.push_back(seg);
        }
    }
    res.cues = mergeShortCues(afterSplit, prefs, &res.mergedCount);
    return res;
}

}  // namespace manduo::application
