#include "application/FolderTriage.h"

#include "application/EditingSkills.h"
#include "common/PathUtf8.h"
#include "media/MediaProbe.h"
#include "project/Sha256.h"
#include <algorithm>
#include <atomic>
#include <thread>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace manduo::application {
namespace {

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool isVideoExt(const std::string& ext) {
    return ext == ".mp4" || ext == ".mov" || ext == ".mkv" || ext == ".mxf" ||
           ext == ".avi" || ext == ".m4v" || ext == ".mts" || ext == ".m2ts" ||
           ext == ".mpg" || ext == ".mpeg" || ext == ".webm";
}

bool isAudioExt(const std::string& ext) {
    return ext == ".wav" || ext == ".mp3" || ext == ".aac" || ext == ".flac" ||
           ext == ".m4a" || ext == ".mflac" || ext == ".ogg" || ext == ".opus";
}

bool isImageExt(const std::string& ext) {
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
           ext == ".gif" || ext == ".heif" || ext == ".heic" || ext == ".jfif" || ext == ".bmp";
}

bool isContextNoteExt(const std::string& ext) {
    return ext == ".txt" || ext == ".md" || ext == ".srt" || ext == ".vtt";
}

bool isReferenceGraphic(const std::string& utf8Path, const std::string& fileName) {
    const std::string lowPath = toLowerAscii(utf8Path);
    const std::string lowName = toLowerAscii(fileName);
    for (const char* kw : {"lut", "调色参考", "参考图", "二维码", "qrcode", "海报模板", "封面模板", "色卡", "colorchart"}) {
        if (lowName.find(kw) != std::string::npos || lowPath.find(kw) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool audioNameLooksLongRecorder(const std::string& fileName) {
    const std::string low = toLowerAscii(fileName);
    for (const char* kw : {"mix", "zoom", "dr-", "tascam", "recorder", "全场", "内录", "调音台", "同期声"}) {
        if (low.find(kw) != std::string::npos) return true;
    }
    return false;
}

bool isValidUtf8(const std::string& s) {
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { ++i; continue; }
        size_t need = 0;
        if ((c & 0xE0) == 0xC0) need = 1;
        else if ((c & 0xF0) == 0xE0) need = 2;
        else if ((c & 0xF8) == 0xF0) need = 3;
        else return false;
        if (i + need >= n) return false;
        for (size_t k = 1; k <= need; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += need + 1;
    }
    return true;
}

std::string truncateUtf8Safe(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    return s.substr(0, cut);
}

std::string readContextPreviewUtf8(const std::filesystem::path& p, uintmax_t size) {
    if (size == 0 || size > 64 * 1024) return {};
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::string raw(std::min<size_t>(static_cast<size_t>(size), 4096), '\0');
    in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    raw.resize(static_cast<size_t>(in.gcount()));
    if (raw.empty()) return {};
    // Strip UTF-8 BOM
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
    }
    std::string utf8 = raw;
    if (!isValidUtf8(utf8)) {
#ifdef _WIN32
        const int wlen = MultiByteToWideChar(936, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
        if (wlen > 0) {
            std::wstring wide(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(936, 0, raw.data(), static_cast<int>(raw.size()), wide.data(), wlen);
            const int ulen = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, nullptr, 0, nullptr, nullptr);
            if (ulen > 0) {
                utf8.assign(static_cast<size_t>(ulen), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, utf8.data(), ulen, nullptr, nullptr);
            }
        }
#endif
    }
    if (!isValidUtf8(utf8)) return {};
    std::string clean;
    clean.reserve(utf8.size());
    for (unsigned char c : utf8) {
        if (c == '\r') continue;
        if (c == '\n' || c == '\t' || c >= 0x20) clean.push_back(static_cast<char>(c));
    }
    return truncateUtf8Safe(clean, 1024);
}

void collectLogHintsFromNote(const std::string& preview, std::vector<std::pair<std::string, std::string>>& outHints) {
    if (preview.empty()) return;
    const std::string low = toLowerAscii(preview);
    const bool mentionsVlog = (low.find("v-log") != std::string::npos || low.find("vlog") != std::string::npos);
    const bool mentionsSlog = (low.find("s-log") != std::string::npos || low.find("slog") != std::string::npos);
    const bool mentionsClog = (low.find("c-log") != std::string::npos || low.find("clog") != std::string::npos);
    const bool mentionsDlog = (low.find("d-log") != std::string::npos || low.find("dlog") != std::string::npos);
    // Split lines to associate camera prefixes on the same line when present
    size_t pos = 0;
    while (pos < preview.size()) {
        const size_t nl = preview.find('\n', pos);
        const std::string line = toLowerAscii(preview.substr(pos, nl == std::string::npos ? preview.size() - pos : nl - pos));
        pos = (nl == std::string::npos) ? preview.size() : nl + 1;
        if (line.find("v-log") != std::string::npos || line.find("vlog") != std::string::npos) {
            if (line.find("p") != std::string::npos || line.find("s1") != std::string::npos || line.find("panasonic") != std::string::npos) {
                outHints.emplace_back("p_or_s1", "vlog_to_709");
            }
        }
        if (line.find("s-log") != std::string::npos || line.find("slog") != std::string::npos) {
            if (line.find("s") != std::string::npos || line.find("a7") != std::string::npos || line.find("sony") != std::string::npos) {
                outHints.emplace_back("sony", "slog3_to_709");
            }
        }
        if (line.find("c-log") != std::string::npos || line.find("clog") != std::string::npos) {
            outHints.emplace_back("canon", "clog3_to_709");
        }
        if (line.find("d-log") != std::string::npos || line.find("dlog") != std::string::npos) {
            outHints.emplace_back("dji", "dlogm_to_709");
        }
    }
    if (outHints.empty()) {
        if (mentionsVlog) outHints.emplace_back("any_vlog", "vlog_to_709");
        if (mentionsSlog) outHints.emplace_back("any_slog", "slog3_to_709");
        if (mentionsClog) outHints.emplace_back("any_clog", "clog3_to_709");
        if (mentionsDlog) outHints.emplace_back("any_dlog", "dlogm_to_709");
    }
}

// Reads ONLY first 64 KB + last 64 KB + file size (never hashes entire multi-GB files).
std::string quickFingerprint(const std::filesystem::path& p, uintmax_t size) {
    constexpr size_t kChunk = 64 * 1024;
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::string buf;
    buf.reserve(kChunk * 2 + 32);
    buf += std::to_string(size);
    buf.push_back('|');
    std::vector<char> chunk(std::min<size_t>(kChunk, static_cast<size_t>(size)));
    if (!chunk.empty()) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        if (!in) return {};
        buf.append(chunk.data(), static_cast<size_t>(in.gcount()));
    }
    if (size > kChunk) {
        in.seekg(-static_cast<std::streamoff>(std::min<uintmax_t>(kChunk, size)), std::ios::end);
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        if (!in) return {};
        buf.append(chunk.data(), static_cast<size_t>(in.gcount()));
    }
    return project::sha256Bytes(buf).substr(0, 16);
}

bool pathLooksDelivered(const std::string& utf8Path, const std::string& fileName) {
    const std::string lowPath = toLowerAscii(utf8Path);
    const std::string lowName = toLowerAscii(fileName);
    for (const char* marker : {"/deliver/", "\\deliver\\", "/export/", "\\export\\",
                               "/exports/", "\\exports\\", "/output/", "\\output\\",
                               "/成片/", "\\成片\\", "/预告/", "\\预告\\", "/final/", "\\final\\"}) {
        if (lowPath.find(marker) != std::string::npos) return true;
    }
    for (const char* nm : {"预告", "成片", "精彩片段", "精彩剪辑", "全程", "30s", "60s", "teaser", "highlight"}) {
        if (lowName.find(nm) != std::string::npos) return true;
    }
    return false;
}

// Parses ISO-8601 creation_time (e.g. "2023-06-17T20:59:29.000000Z") into approximate days since epoch.
bool parseIsoDay(const std::string& iso, double& outDays) {
    int y = 0, m = 0, d = 0, hh = 0, mm = 0, ss = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &y, &m, &d, &hh, &mm, &ss) < 3) {
        return false;
    }
    if (y < 1970 || m < 1 || m > 12 || d < 1 || d > 31) return false;
    outDays = (y - 1970) * 365.2425 + (m - 1) * 30.437 + (d - 1) + hh / 24.0 + mm / 1440.0 + ss / 86400.0;
    return true;
}

}  // namespace

nlohmann::json computeBudgetPlan(double targetDurationSec) {
    const double t = std::max(5.0, targetDurationSec);
    if (t <= 20.0) {
        return {
            {"targetDurationSec", t},
            {"tier", "short_15s"},
            {"maxBoardSheets", 2},
            {"maxAsrBudgetSec", 45},
            {"maxFramesPerClip", 1},
            {"longClipPolicy", "skip_by_default"},
            {"recommendedShots", {6, 9}},
        };
    }
    if (t <= 45.0) {
        return {
            {"targetDurationSec", t},
            {"tier", "standard_30s"},
            {"maxBoardSheets", 3},
            {"maxAsrBudgetSec", 90},
            {"maxFramesPerClip", 2},
            {"longClipPolicy", "audio_energy_top3"},
            {"recommendedShots", {8, 14}},
        };
    }
    if (t <= 90.0) {
        return {
            {"targetDurationSec", t},
            {"tier", "medium_60s"},
            {"maxBoardSheets", 6},
            {"maxAsrBudgetSec", 180},
            {"maxFramesPerClip", 3},
            {"longClipPolicy", "audio_energy_top6_local_asr"},
            {"recommendedShots", {16, 26}},
        };
    }
    return {
        {"targetDurationSec", t},
        {"tier", "long_120s_plus"},
        {"maxBoardSheets", 10},
        {"maxAsrBudgetSec", 360},
        {"maxFramesPerClip", 4},
        {"longClipPolicy", "vad_segment_score_and_window_asr"},
        {"recommendedShots", {28, 46}},
    };
}

nlohmann::json triageFolder(const FolderTriageRequest& req) {
    std::error_code ec;
    if (!std::filesystem::is_directory(req.folderPath, ec)) {
        return {{"ok", false}, {"code", "folder_not_found"}, {"message", "folderPath is not a directory"}};
    }

    std::vector<std::filesystem::path> allFiles;
    if (req.recursive) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 req.folderPath, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_symlink(ec) && entry.is_regular_file(ec)) allFiles.push_back(entry.path());
        }
    } else {
        for (const auto& entry : std::filesystem::directory_iterator(
                 req.folderPath, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_symlink(ec) && entry.is_regular_file(ec)) allFiles.push_back(entry.path());
        }
    }
    std::sort(allFiles.begin(), allFiles.end());

    const uintmax_t longBytes = static_cast<uintmax_t>(std::max(0.1, req.longClipThresholdGB) * 1000.0 * 1000.0 * 1000.0);
    constexpr uintmax_t kLargeVideoProbeBytes = static_cast<uintmax_t>(1500ULL * 1000ULL * 1000ULL);
    constexpr uintmax_t kLongAudioBytes = static_cast<uintmax_t>(150ULL * 1024ULL * 1024ULL);

    // Pass 1 (zero file opens): stat metadata, count video size collisions, plan priority+stratified probe set.
    struct FileMeta {
        std::filesystem::path path;
        uintmax_t size{0};
        std::string ext;
        std::string name;
        std::string utf8;
        bool isVideo{false};
        bool looksDelivered{false};
    };
    std::vector<FileMeta> metas;
    metas.reserve(allFiles.size());
    std::unordered_map<uintmax_t, int> videoSizeCount;
    std::vector<size_t> rawVideoIndices;
    std::vector<size_t> largeRawIndices;

    for (const auto& fp : allFiles) {
        const auto sz = std::filesystem::file_size(fp, ec);
        if (ec) continue;
        FileMeta m;
        m.path = fp;
        m.size = sz;
        m.ext = toLowerAscii(pathToUtf8(fp.extension()));
        m.name = pathToUtf8(fp.filename());
        m.utf8 = pathToUtf8(fp);
        m.isVideo = isVideoExt(m.ext);
        if (m.isVideo) {
            m.looksDelivered = pathLooksDelivered(m.utf8, m.name);
            videoSizeCount[sz]++;
            if (!m.looksDelivered) {
                const size_t idx = metas.size();
                rawVideoIndices.push_back(idx);
                if (sz >= kLargeVideoProbeBytes) largeRawIndices.push_back(idx);
            }
        }
        metas.push_back(std::move(m));
    }

    const size_t probeCap = static_cast<size_t>(std::clamp(req.maxProbeCount, 1, 2000));
    std::unordered_set<size_t> probeIndices;
    // Always prioritize videos >= 1.5 GB so header duration prevents misclassifying 4K50 All-Intra short clips.
    for (size_t idx : largeRawIndices) {
        if (probeIndices.size() >= probeCap) break;
        probeIndices.insert(idx);
    }
    if (rawVideoIndices.size() <= probeCap) {
        probeIndices.insert(rawVideoIndices.begin(), rawVideoIndices.end());
    } else if (probeIndices.size() < probeCap) {
        const size_t remaining = probeCap - probeIndices.size();
        for (size_t i = 0; i < remaining; ++i) {
            const size_t pick = (i * rawVideoIndices.size()) / remaining;
            probeIndices.insert(rawVideoIndices[pick]);
        }
    }

    std::unordered_map<std::string, std::string> seenFpToPath;
    // Overlap independent small reads on large directories. Workers only write their
    // own indexed slot. Classification and duplicate precedence stay in path order.
    std::vector<std::string> signatures(metas.size());
    std::vector<size_t> collisions;
    for (size_t i=0;i<metas.size();++i)
        if (metas[i].isVideo && videoSizeCount[metas[i].size]>1) collisions.push_back(i);
    if (!collisions.empty()) {
        std::atomic_size_t next{0};
        auto read = [&] {
            for (auto n=next.fetch_add(1);n<collisions.size();n=next.fetch_add(1)) {
                const auto i=collisions[n];
                signatures[i]=quickFingerprint(metas[i].path,metas[i].size);
            }
        };
        std::vector<std::jthread> workers;
        for (size_t i=1;i<std::min<size_t>(8,collisions.size());++i) workers.emplace_back(read);
        read();
    }
    std::map<std::string, int> roleCounts;
    std::vector<double> videoDays;
    std::vector<nlohmann::json> entries;
    nlohmann::json contextNotes = nlohmann::json::array();
    nlohmann::json skippedLongClips = nlohmann::json::array();
    nlohmann::json deliveredCandidates = nlohmann::json::array();
    nlohmann::json duplicateSuspects = nlohmann::json::array();
    nlohmann::json sidecarCounts = nlohmann::json::object();
    std::vector<std::pair<std::string, std::string>> noteLogHints;

    int probedVideoCount = 0;
    int unprobedVideoCount = 0;
    int deliveredProbed = 0;
    int audioProbed = 0;
    int referenceGraphicCount = 0;
    const int kMaxDeliveredProbes = 16;
    const int kMaxAudioProbes = 32;
    // Build a stable candidate set before applying the requested page.
    uintmax_t totalBytes = 0;
    uintmax_t rawBytes = 0;

    // Pass 2: collision-only fingerprinting + sampled media::probeLocal + context note previews.
    for (size_t idx = 0; idx < metas.size(); ++idx) {
        const auto& m = metas[idx];
        const auto& fp = m.path;
        const auto sz = m.size;
        const auto& ext = m.ext;
        const auto& fname = m.name;
        const auto& utf8 = m.utf8;
        totalBytes += sz;

        if (isContextNoteExt(ext)) {
            roleCounts["context_note"]++;
            nlohmann::json note = {{"path", utf8}, {"name", fname}, {"bytes", sz}};
            const std::string preview = readContextPreviewUtf8(fp, sz);
            if (!preview.empty()) {
                note["previewText"] = preview;
                collectLogHintsFromNote(preview, noteLogHints);
            }
            contextNotes.push_back(std::move(note));
            continue;
        }
        if (isImageExt(ext)) {
            const bool isRef = isReferenceGraphic(utf8, fname);
            const std::string imgRole = isRef ? "reference_graphic" : "still_image";
            roleCounts[imgRole]++;
            if (isRef) ++referenceGraphicCount;
            {
                entries.push_back({{"path", utf8}, {"name", fname}, {"bytes", sz}, {"role", imgRole}, {"ext", ext}});
            }
            continue;
        }
        if (isAudioExt(ext)) {
            double dur = 0.0;
            int sr = 0, ch = 0;
            if (audioProbed < kMaxAudioProbes) {
                const auto info = media::probeLocal(fp);
                ++audioProbed;
                if (info.audio && info.sampleRate > 0 && info.duration > 0) {
                    dur = info.duration * info.timeBase.toDouble();
                    sr = info.sampleRate;
                    ch = info.channels;
                }
            }
            const bool isLongAudio = (dur >= 600.0) || (sz >= kLongAudioBytes) || audioNameLooksLongRecorder(fname);
            const std::string aRole = isLongAudio ? "long_audio_recording" : "audio_music";
            roleCounts[aRole]++;
            {
                nlohmann::json row = {{"path", utf8}, {"name", fname}, {"bytes", sz}, {"role", aRole}, {"ext", ext}};
                if (dur > 0.0) {
                    row["durationSec"] = std::round(dur * 100.0) / 100.0;
                    row["sampleRate"] = sr;
                    row["channels"] = ch;
                }
                entries.push_back(std::move(row));
            }
            continue;
        }
        if (!m.isVideo) {
            roleCounts["ignored_non_media"]++;
            const std::string key = ext.empty() ? "(noext)" : ext;
            sidecarCounts[key] = sidecarCounts.value(key, 0) + 1;
            continue;
        }

        // Only seek/read file head+tail when another video shares the exact same byte size.
        const bool sizeCollides = videoSizeCount[sz] > 1;
        std::string fpHash = sizeCollides ? signatures[idx] : ("sz:" + std::to_string(sz));
        std::string dupOf;
        if (sizeCollides && !fpHash.empty()) {
            if (auto it = seenFpToPath.find(fpHash); it != seenFpToPath.end()) {
                dupOf = it->second;
            } else {
                seenFpToPath[fpHash] = utf8;
            }
        }
        const bool looksDeliv = m.looksDelivered;
        double durationSec = 0.0;
        media::SourceInfo info;
        bool probed = false;
        const bool shouldProbe = dupOf.empty() &&
            ((looksDeliv && deliveredProbed < kMaxDeliveredProbes) ||
             (!looksDeliv && probeIndices.count(idx) > 0));
        if (shouldProbe) {
            info = media::probeLocal(fp, {24,1}, true);
            probed = info.video;
            if (looksDeliv) ++deliveredProbed;
            if (probed && info.timeBase.den > 0 && info.duration > 0) {
                durationSec = info.duration * info.timeBase.toDouble();
            }
        }
        if (probed) ++probedVideoCount;
        else if (dupOf.empty()) ++unprobedVideoCount;

        // Duration-first classification: only fall back to byte-size threshold when unprobed.
        const bool isLong = (probed && durationSec > 0.0)
            ? (durationSec > req.longClipThresholdSec)
            : (sz > longBytes);
        std::string role = "raw_clip";
        if (!dupOf.empty()) {
            role = "duplicate_suspect";
            duplicateSuspects.push_back({{"path", utf8}, {"duplicateOf", dupOf}, {"bytes", sz}});
        } else if (looksDeliv) {
            role = "delivered_candidate";
            deliveredCandidates.push_back({{"path", utf8}, {"name", fname}, {"bytes", sz}, {"durationSec", std::round(durationSec * 100.0) / 100.0}});
        } else if (isLong) {
            role = "long_recording";
            skippedLongClips.push_back({{"path", utf8}, {"name", fname}, {"bytes", sz}, {"durationSec", std::round(durationSec * 100.0) / 100.0}});
        } else {
            rawBytes += sz;
        }
        roleCounts[role]++;

        double dayVal = 0.0;
        if (probed && !info.creationTime.empty() && parseIsoDay(info.creationTime, dayVal)) {
            videoDays.push_back(dayVal);
        }

        if (role == "delivered_candidate" && !req.includeDelivered) continue;
        if (role == "duplicate_suspect") continue;

        nlohmann::json row = {
            {"path", utf8},
            {"name", fname},
            {"bytes", sz},
            {"role", role},
            {"quickFingerprint", fpHash},
            {"ext", ext},
            {"probed", probed},
        };
        if (probed) {
            row["width"] = info.width;
            row["height"] = info.height;
            row["fps"] = {{"num", info.fps.num}, {"den", info.fps.den}};
            row["durationSec"] = std::round(durationSec * 100.0) / 100.0;
            row["hasAudio"] = info.audio;
            row["codec"] = info.codecName;
            row["pixFmt"] = info.pixFmt;
            row["colorSpace"] = info.colorSpace;
            row["colorTransfer"] = info.colorTransfer;
            row["logSuspected"] = info.logSuspected;
            if (!info.recommendedLut.empty()) row["recommendedLut"] = info.recommendedLut;
            if (info.logHistogramChecked) {
                row["lumaP05"] = std::round(info.lumaP05 * 1000.0) / 1000.0;
                row["lumaP95"] = std::round(info.lumaP95 * 1000.0) / 1000.0;
            }
            if (!info.creationTime.empty()) row["creationTime"] = info.creationTime;
            if (!info.timecode.empty()) row["startTimecode"] = info.timecode;
            if (!info.reel.empty()) row["reel"] = info.reel;
        }
        entries.push_back(std::move(row));
    }

    // Refine recommendedLut using context_note camera Log hints when clip is 10-bit Log.
    if (!noteLogHints.empty()) {
        for (auto& e : entries) {
            if (!e.value("probed", false)) continue;
            const auto pixel = e.value("pixFmt", "");
            if (!e.value("logSuspected", false) && pixel.find("p10") == std::string::npos &&
                pixel.find("p12") == std::string::npos) continue;
            const std::string curLut = e.value("recommendedLut", "");
            if (!curLut.empty() && curLut != "auto_rec709") continue;
            const std::string lowName = toLowerAscii(e.value("name", ""));
            for (const auto& [kind, lut] : noteLogHints) {
                if ((kind == "p_or_s1" && (lowName.rfind("p", 0) == 0 || e.value("ext", "") == ".mov")) ||
                    (kind == "sony" && (lowName.rfind("202", 0) == 0 || lowName.find("s") != std::string::npos)) ||
                    (kind == "canon" && lowName.rfind("mvi", 0) == 0) ||
                    (kind == "dji" && lowName.rfind("dji", 0) == 0)) {
                    e["logSuspected"] = true;
                    e["recommendedLut"] = lut;
                    break;
                }
            }
        }
    }

    // Detect camera clock drift (> 7 days from median creation_time)
    int clockDriftCount = 0;
    double medianDay = 0.0;
    if (videoDays.size() >= 3) {
        std::sort(videoDays.begin(), videoDays.end());
        medianDay = videoDays[videoDays.size() / 2];
        for (auto& e : entries) {
            if (!e.contains("creationTime")) continue;
            double d = 0.0;
            if (parseIsoDay(e["creationTime"].get<std::string>(), d) && std::abs(d - medianDay) > 7.0) {
                e["clockDriftSuspected"] = true;
                e["clockDriftDays"] = std::round((d - medianDay) * 10.0) / 10.0;
                ++clockDriftCount;
            }
        }
    }

    // Sort candidates chronologically (non-drifted first, then path order)
    std::stable_sort(entries.begin(), entries.end(), [](const nlohmann::json& a, const nlohmann::json& b) {
        const bool ad = a.value("clockDriftSuspected", false);
        const bool bd = b.value("clockDriftSuspected", false);
        if (ad != bd) return !ad;
        const std::string at = a.value("creationTime", "");
        const std::string bt = b.value("creationTime", "");
        // Pairwise fallback to path when only one timestamp is missing breaks
        // transitivity and can change the order between two page sizes.
        if (at.empty() != bt.empty()) return !at.empty();
        if (at != bt) return at < bt;
        return a.value("path", "") < b.value("path", "");
    });

    const size_t totalEntries = entries.size();
    const size_t startIdx = std::min<size_t>(static_cast<size_t>(std::max(0, req.offset)), totalEntries);
    const size_t endIdx = std::min<size_t>(startIdx + static_cast<size_t>(std::clamp(req.limit, 1, 2000)), totalEntries);
    nlohmann::json page = nlohmann::json::array();
    for (size_t i = startIdx; i < endIdx; ++i) page.push_back(std::move(entries[i]));

    nlohmann::json warnings = nlohmann::json::array();
    if (clockDriftCount > 0) {
        warnings.push_back({{"code", "camera_clock_drift"},
                            {"count", clockDriftCount},
                            {"message", "Some clips deviate >7 days from median creation_time; verify visual order or align by audio."}});
    }
    if (!skippedLongClips.empty()) {
        warnings.push_back({{"code", "long_recordings_isolated"},
                            {"count", skippedLongClips.size()},
                            {"message", "Long recordings were isolated from default full-decode screening; use strided audio window scan to extract highlights."}});
    }

    int logCount = 0;
    for (const auto& r : page) if (r.value("logSuspected", false)) ++logCount;
    if (logCount > 0) {
        warnings.push_back({{"code", "log_footage_detected"},
                            {"count", logCount},
                            {"message", "10-bit flat/Log footage detected; pass previewLut='auto_rec709' when generating preview boards."}});
    }

    nlohmann::json budget = computeBudgetPlan(req.targetDurationSec);
    if (!req.skillId.empty()) {
        const auto skill = resolveEditingSkillJson(req.skillId, req.targetDurationSec, req.packageDir);
        if (!skill.value("ok", false)) return skill;
        {
            budget["skillId"] = skill.value("skillId", req.skillId);
            const auto& prof = skill.value("profile", nlohmann::json::object());
            if (prof.contains("sampling") && prof["sampling"].is_object()) {
                budget["preferredSamplingStrategy"] = prof["sampling"].value("preferredStrategy", "stratified_chronological");
            }
            if (prof.contains("camera") && prof["camera"].is_object()) {
                budget["recommendedLut"] = prof["camera"].value("logPreviewLut", "suggest_only");
                budget["highFpsSlowMo"] = prof["camera"].value("highFpsSlowMo", "off");
            }
            if (prof.contains("defaultAspect")) {
                budget["targetAspect"] = prof["defaultAspect"];
            } else if (prof.contains("format") && prof["format"].is_object()) {
                budget["targetAspect"] = prof["format"].value("defaultAspect", "16:9");
            } else if (prof.contains("aspect") && prof["aspect"].is_string()) {
                budget["targetAspect"] = prof["aspect"].get<std::string>();
            }
            if (skill.contains("durationPreset") && skill["durationPreset"].is_object()) {
                const auto& dp = skill["durationPreset"];
                for (const auto key : {"shotSec","speechWeight"}) if (dp.contains(key)) budget[key] = dp[key];
                if (dp.contains("shotCount")) {
                    budget["recommendedShots"] = dp["shotCount"];
                } else if (dp.contains("targetShotCount")) {
                    budget["recommendedShots"] = dp["targetShotCount"];
                } else if (dp.contains("avgShotSec") && dp["avgShotSec"].is_number()) {
                    const double avg = std::max(0.8, dp["avgShotSec"].get<double>());
                    const int est = std::max(3, static_cast<int>(std::llround(req.targetDurationSec / avg)));
                    budget["recommendedShots"] = {std::max(2, est - 2), est + 2};
                }
            }
        }
    }

    nlohmann::json noteHintsJson = nlohmann::json::array();
    for (const auto& [k, v] : noteLogHints) noteHintsJson.push_back({{"target", k}, {"lutPreset", v}});

    return {
        {"ok", true},
        {"kind", "folder_triage"},
        {"folderPath", pathToUtf8(req.folderPath)},
        {"totalFilesScanned", allFiles.size()},
        {"totalBytes", totalBytes},
        {"rawBytes", rawBytes},
        {"fullFileHashingUsed", false},
        {"probedVideoCount", probedVideoCount},
        {"unprobedVideoCount", unprobedVideoCount},
        {"referenceGraphicCount", referenceGraphicCount},
        {"roleCounts", roleCounts},
        {"ignoredByExtension", sidecarCounts},
        {"deliveredCandidates", deliveredCandidates},
        {"duplicateSuspects", duplicateSuspects},
        {"skippedLongClips", skippedLongClips},
        {"contextNotes", contextNotes},
        {"contextLogHints", std::move(noteHintsJson)},
        {"budgetPlan", std::move(budget)},
        {"warnings", warnings},
        {"offset", req.offset},
        {"limit", req.limit},
        {"totalCandidates", totalEntries},
        {"truncated", endIdx < totalEntries},
        {"candidates", std::move(page)},
    };
}

}  // namespace manduo::application
