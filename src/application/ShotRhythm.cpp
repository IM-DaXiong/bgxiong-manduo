#include "ShotRhythm.h"
#include "media/AudioEnvelope.h"
#include "media/MediaProbe.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace manduo::application {
namespace {

struct BeatEstimate {
    std::string status{"no_beats_detected"};
    double bpm{0.0};
    double confidence{0.0};
    nlohmann::json beats = nlohmann::json::array();
};

// Lightweight energy onset-flux + autocorrelation BPM & beat estimator from AudioEnvelope buckets.
// Requires no external ML model; returns "no_beats_detected" for silence / flat noise.
BeatEstimate detectBeatsFromEnvelope(const std::vector<media::Envelope>& env,
                                     double startSec, double bucketSec) {
    BeatEstimate out;
    if (env.size() < 16 || bucketSec <= 0.0) {
        out.status = "no_beats_detected";
        return out;
    }

    std::vector<double> rms(env.size(), 0.0);
    double maxRms = 0.0;
    double sumRms = 0.0;
    for (size_t i = 0; i < env.size(); ++i) {
        rms[i] = env[i].rms();
        maxRms = std::max(maxRms, rms[i]);
        sumRms += rms[i];
    }
    const double meanRms = sumRms / static_cast<double>(env.size());
    if (maxRms < 0.015 || meanRms < 0.002) {
        out.status = "no_beats_detected";
        return out;
    }

    // Half-wave rectified energy flux (onset strength)
    std::vector<double> flux(env.size(), 0.0);
    double maxFlux = 0.0;
    double sumFlux = 0.0;
    for (size_t i = 1; i < env.size(); ++i) {
        const double d = rms[i] - rms[i - 1];
        if (d > 0.0) {
            flux[i] = d;
            maxFlux = std::max(maxFlux, d);
            sumFlux += d;
        }
    }
    const double meanFlux = sumFlux / static_cast<double>(env.size());
    if (maxFlux < 0.01 || meanFlux < 1e-4) {
        out.status = "no_beats_detected";
        return out;
    }

    // Autocorrelation across [60, 180] BPM lag window
    const int minLag = std::max(2, static_cast<int>(std::floor((60.0 / 180.0) / bucketSec)));
    const int maxLag = std::min<int>(static_cast<int>(flux.size()) / 2,
                                     static_cast<int>(std::ceil((60.0 / 60.0) / bucketSec)));
    if (minLag >= maxLag) {
        out.status = "no_beats_detected";
        return out;
    }

    double zeroLag = 0.0;
    for (double v : flux) zeroLag += v * v;
    if (zeroLag <= 1e-9) {
        out.status = "no_beats_detected";
        return out;
    }

    int bestLag = minLag;
    double bestScore = -1.0;
    for (int lag = minLag; lag <= maxLag; ++lag) {
        double corr = 0.0;
        for (size_t i = 0; i + static_cast<size_t>(lag) < flux.size(); ++i) {
            corr += flux[i] * flux[i + static_cast<size_t>(lag)];
        }
        // Normalize lightly by overlap length
        const double norm = corr / zeroLag;
        if (norm > bestScore) {
            bestScore = norm;
            bestLag = lag;
        }
    }

    const double estBpm = 60.0 / (static_cast<double>(bestLag) * bucketSec);
    out.bpm = std::round(estBpm * 10.0) / 10.0;
    out.confidence = std::clamp(std::round(bestScore * 1000.0) / 1000.0, 0.0, 1.0);

    // Peak-pick onset beats with adaptive threshold and minimum refractory spacing
    const int minGap = std::max(2, static_cast<int>(std::floor(0.22 / bucketSec)));
    const double thresh = std::max(meanFlux * 1.45, maxFlux * 0.22);
    int lastBeatIdx = -minGap;
    int beatNum = 0;
    for (size_t i = 1; i + 1 < flux.size(); ++i) {
        if (flux[i] >= thresh && flux[i] >= flux[i - 1] && flux[i] >= flux[i + 1] &&
            static_cast<int>(i) - lastBeatIdx >= minGap) {
            out.beats.push_back({
                {"timeSec", std::round((startSec + static_cast<double>(i) * bucketSec) * 1000.0) / 1000.0},
                {"strength", std::round((flux[i] / maxFlux) * 1000.0) / 1000.0},
                {"downbeat", (beatNum % 4) == 0},
            });
            lastBeatIdx = static_cast<int>(i);
            ++beatNum;
            if (beatNum >= 512) break;
        }
    }

    if (out.beats.size() < 2) {
        out.status = "no_beats_detected";
        out.bpm = 0.0;
        out.confidence = 0.0;
        out.beats = nlohmann::json::array();
    } else if (out.confidence >= 0.22) {
        out.status = "detected";
    } else {
        out.status = "weak_rhythm";
    }
    return out;
}

}  // namespace

void updateShotPacing(nlohmann::json& rhythm, const std::vector<ShotSpan>& shots) {
    std::vector<double> durations;
    durations.reserve(shots.size());
    nlohmann::json shotPacing = nlohmann::json::array();
    for (const auto& s : shots) {
        const double dur = std::max(0.0, s.outSec - s.inSec);
        durations.push_back(dur);
        shotPacing.push_back({
            {"shotId", s.shotId},
            {"inSec", s.inSec},
            {"outSec", s.outSec},
            {"durationSec", dur}
        });
    }

    double medianDur = 0.0;
    if (!durations.empty()) {
        auto sorted = durations;
        std::sort(sorted.begin(), sorted.end());
        medianDur = sorted[sorted.size() / 2];
    }

    rhythm["shotCount"] = shots.size();
    rhythm["medianShotDurationSec"] = medianDur;
    rhythm["shotPacing"] = std::move(shotPacing);
}

nlohmann::json analyzeShotRhythm(const project::ProjectStore& store, const std::string& assetVersionId,
                                 const std::filesystem::path& media, const media::SourceClock& clock,
                                 const std::vector<ShotSpan>& shots, int audioTrackOrdinal) {
    (void)store;
    const auto audioStreams = media::probeAudioStreams(media);
    const bool hasAudio = !audioStreams.empty();
    nlohmann::json tracksJson = nlohmann::json::array();
    for (const auto& st : audioStreams) {
        tracksJson.push_back({
            {"ordinal", st.ordinal},
            {"streamIndex", st.streamIndex},
            {"sampleRate", st.sampleRate},
            {"channels", st.channels},
            {"codec", st.codec},
            {"language", st.language}
        });
    }

    nlohmann::json audioSummary = {
        {"hasAudio", hasAudio},
        {"selectedTrackOrdinal", audioTrackOrdinal},
        {"tracks", tracksJson},
        {"beatsStatus", hasAudio ? "no_beats_detected" : "no_audio"},
        {"bpm", 0.0},
        {"beatConfidence", 0.0},
        {"beats", nlohmann::json::array()},
        {"silenceSpans", nlohmann::json::array()},
        {"voicePeaksNotBeats", true}
    };

    if (hasAudio) {
        auto track = std::find_if(audioStreams.begin(), audioStreams.end(),
                                  [&](const auto& st) { return st.ordinal == audioTrackOrdinal; });
        if (track == audioStreams.end() || shots.empty())
            return {{"ok", false}, {"code", "audio_track_unavailable"}};
        const auto start = clock.frameAt(shots.front().inFrame).inPts;
        const auto end = clock.frameAt(shots.back().outFrame - 1).outPts;
        const double totalDur = (end - start) * clock.timeBase.toDouble();
        // ~20 Hz bucket resolution (50 ms) supports accurate [60, 180] BPM autocorrelation.
        const int buckets = std::clamp(static_cast<int>(std::ceil(totalDur * 20.0)), 1, 6000);
        const auto env = media::audioEnvelope(media, assetVersionId, buckets,
            {start, clock.timeBase}, {end, clock.timeBase}, track->streamIndex);
        audioSummary["selectedStreamIndex"] = track->streamIndex;
        audioSummary["startSec"] = shots.front().inSec;
        audioSummary["endSec"] = shots.back().outSec;
        if (env.empty()) audioSummary["levelStatus"] = "unavailable";
        if (!env.empty()) {
            if (env.size() < static_cast<size_t>(buckets)) audioSummary["levelStatus"] = "partial";
            double peak = 0.0;
            double sum = 0.0;
            for (const auto& b : env) {
                const double r = b.rms();
                peak = std::max(peak, r);
                sum += r;
            }
            const double mean = sum / static_cast<double>(env.size());
            audioSummary["meanLevel"] = mean;
            audioSummary["peakLevel"] = peak;
            const double bucketSec = (totalDur > 0.0) ? (totalDur / static_cast<double>(env.size())) : 0.05;

            const auto beatEst = detectBeatsFromEnvelope(env, shots.front().inSec, bucketSec);
            audioSummary["beatsStatus"] = beatEst.status;
            audioSummary["bpm"] = beatEst.bpm;
            audioSummary["beatConfidence"] = beatEst.confidence;
            audioSummary["beats"] = beatEst.beats;

            size_t i = 0;
            while (i < env.size()) {
                if (env[i].rms() < 0.02) {
                    const size_t st = i;
                    while (i < env.size() && env[i].rms() < 0.02) ++i;
                    if ((i - st) * bucketSec >= 0.3) {
                        audioSummary["silenceSpans"].push_back({
                            {"beginSec", shots.front().inSec + st * bucketSec},
                            {"endSec", shots.front().inSec + i * bucketSec}
                        });
                    }
                } else {
                    ++i;
                }
            }
        }
    }

    nlohmann::json result = {{"ok", true}, {"assetVersionId", assetVersionId}, {"audio", audioSummary}};
    updateShotPacing(result, shots);
    return result;
}

}  // namespace manduo::application
