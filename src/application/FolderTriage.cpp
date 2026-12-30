#include "application/FolderTriage.h"

#include "common/PathUtf8.h"
#include "media/MediaProbe.h"
#include "project/Sha256.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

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

// Reads ONLY first 64 KB + last 64 KB + file size (never hashes entire multi-GB files).
std::string quickFingerprint(const std::filesystem::path& p, uintmax_t size) {
    constexpr size_t kChunk = 64 * 1024;
    std::ifstream in(p, std::ios::binary);
    if (!in) return project::sha256Bytes(std::to_string(size)).substr(0, 16);
    std::string buf;
    buf.reserve(kChunk * 2 + 32);
    buf += std::to_string(size);
    buf.push_back('|');
    std::vector<char> chunk(std::min<size_t>(kChunk, static_cast<size_t>(size)));
    if (!chunk.empty()) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        buf.append(chunk.data(), static_cast<size_t>(in.gcount()));
    }
    if (size > kChunk) {
        in.seekg(-static_cast<std::streamoff>(std::min<uintmax_t>(kChunk, size)), std::ios::end);
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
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
            if (entry.is_regular_file(ec)) allFiles.push_back(entry.path());
        }
    } else {
        for (const auto& entry : std::filesystem::directory_iterator(
                 req.folderPath, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (entry.is_regular_file(ec)) allFiles.push_back(entry.path());
        }
    }
    std::sort(allFiles.begin(), allFiles.end());

    const uintmax_t longBytes = static_cast<uintmax_t>(std::max(0.1, req.longClipThresholdGB) * 1000.0 * 1000.0 * 1000.0);

    // Pass 1 (zero file opens): stat metadata, count video size collisions, plan even probe sample.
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
                rawVideoIndices.push_back(metas.size());
            }
        }
        metas.push_back(std::move(m));
    }

    const size_t probeCap = static_cast<size_t>(std::clamp(req.maxProbeCount, 1, 2000));
    std::unordered_set<size_t> probeIndices;
    if (rawVideoIndices.size() <= probeCap) {
        probeIndices.insert(rawVideoIndices.begin(), rawVideoIndices.end());
    } else {
        for (size_t i = 0; i < probeCap; ++i) {
            const size_t pick = (i * rawVideoIndices.size()) / probeCap;
            probeIndices.insert(rawVideoIndices[pick]);
        }
    }

    std::unordered_map<std::string, std::string> seenFpToPath;
    std::unordered_map<std::string, std::string> seenNameSizeToPath;
    std::map<std::string, int> roleCounts;
    std::vector<double> videoDays;
    std::vector<nlohmann::json> entries;
    nlohmann::json contextNotes = nlohmann::json::array();
    nlohmann::json skippedLongClips = nlohmann::json::array();
    nlohmann::json deliveredCandidates = nlohmann::json::array();
    nlohmann::json duplicateSuspects = nlohmann::json::array();
    nlohmann::json sidecarCounts = nlohmann::json::object();

    int probedVideoCount = 0;
    int unprobedVideoCount = 0;
    int deliveredProbed = 0;
    int audioProbed = 0;
    const int kMaxDeliveredProbes = 16;
    const int kMaxAudioProbes = 32;
    const int kEntryCap = std::clamp(req.limit, 1, 2000);
    uintmax_t totalBytes = 0;
    uintmax_t rawBytes = 0;

    // Pass 2: collision-only fingerprinting + sampled media::probeLocal.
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
            contextNotes.push_back({{"path", utf8}, {"name", fname}, {"bytes", sz}});
            continue;
        }
        if (isImageExt(ext)) {
            roleCounts["still_image"]++;
            if (static_cast<int>(entries.size()) < kEntryCap) {
                entries.push_back({{"path", utf8}, {"name", fname}, {"bytes", sz}, {"role", "still_image"}, {"ext", ext}});
            }
            continue;
        }
        if (isAudioExt(ext)) {
            roleCounts["audio_music"]++;
            if (static_cast<int>(entries.size()) < kEntryCap) {
                nlohmann::json row = {{"path", utf8}, {"name", fname}, {"bytes", sz}, {"role", "audio_music"}, {"ext", ext}};
                if (audioProbed < kMaxAudioProbes) {
                    const auto info = media::probeLocal(fp);
                    ++audioProbed;
                    if (info.audio && info.sampleRate > 0 && info.duration > 0) {
                        const double dur = info.duration * info.timeBase.toDouble();
                        row["durationSec"] = std::round(dur * 100.0) / 100.0;
                        row["sampleRate"] = info.sampleRate;
                        row["channels"] = info.channels;
                    }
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
        const std::string nameSizeKey = toLowerAscii(fname) + "|" + std::to_string(sz);
        std::string fpHash = sizeCollides ? quickFingerprint(fp, sz) : ("sz:" + std::to_string(sz));
        std::string dupOf;
        if (sizeCollides) {
            if (auto it = seenFpToPath.find(fpHash); it != seenFpToPath.end()) {
                dupOf = it->second;
            } else {
                seenFpToPath[fpHash] = utf8;
            }
        }
        if (dupOf.empty()) {
            if (auto it2 = seenNameSizeToPath.find(nameSizeKey); it2 != seenNameSizeToPath.end()) {
                dupOf = it2->second;
            } else {
                seenNameSizeToPath[nameSizeKey] = utf8;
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
            info = media::probeLocal(fp);
            probed = info.video;
            if (looksDeliv) ++deliveredProbed;
            if (probed && info.timeBase.den > 0 && info.duration > 0) {
                durationSec = info.duration * info.timeBase.toDouble();
            }
        }
        if (probed) ++probedVideoCount;
        else if (dupOf.empty()) ++unprobedVideoCount;

        const bool isLong = (durationSec > req.longClipThresholdSec) || (sz > longBytes);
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
            if (!info.creationTime.empty()) row["creationTime"] = info.creationTime;
            if (!info.timecode.empty()) row["startTimecode"] = info.timecode;
            if (!info.reel.empty()) row["reel"] = info.reel;
        }
        entries.push_back(std::move(row));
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
        if (!at.empty() && !bt.empty() && at != bt) return at < bt;
        return a.value("path", "") < b.value("path", "");
    });

    const size_t totalEntries = entries.size();
    const size_t startIdx = std::min<size_t>(static_cast<size_t>(std::max(0, req.offset)), totalEntries);
    const size_t endIdx = std::min<size_t>(startIdx + static_cast<size_t>(std::clamp(req.limit, 1, 500)), totalEntries);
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
                            {"message", "Long recordings were isolated from default full-decode screening; use audio window scan to extract highlights."}});
    }

    int logCount = 0;
    for (const auto& r : page) if (r.value("logSuspected", false)) ++logCount;
    if (logCount > 0) {
        warnings.push_back({{"code", "log_footage_detected"},
                            {"count", logCount},
                            {"message", "10-bit flat/Log footage detected; pass previewLut='auto_rec709' when generating preview boards."}});
    }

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
        {"roleCounts", roleCounts},
        {"ignoredByExtension", sidecarCounts},
        {"deliveredCandidates", deliveredCandidates},
        {"duplicateSuspects", duplicateSuspects},
        {"skippedLongClips", skippedLongClips},
        {"contextNotes", contextNotes},
        {"budgetPlan", computeBudgetPlan(req.targetDurationSec)},
        {"warnings", warnings},
        {"offset", req.offset},
        {"limit", req.limit},
        {"totalCandidates", totalEntries},
        {"truncated", endIdx < totalEntries},
        {"candidates", std::move(page)},
    };
}

}  // namespace manduo::application
