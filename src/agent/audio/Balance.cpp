#include "Balance.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <vector>

namespace manduo::agent {
namespace {
constexpr int rate = 16000;
constexpr int header = 44;
double db(double power) { return 10. * std::log10(std::max(power, 1e-12)); }
double powerRatio(double gainDb) { return std::pow(10., gainDb / 10.); }

// Film::listen rewrites the input as canonical 16 kHz, mono, signed PCM.
// Count the silent part of an interval outside the clip in the denominator.
struct Wave {
    const char* data;
    int begin, end;
    double gain;
    explicit Wave(const Stem& stem) {
        const auto& wav = stem.clip.wav;
        const auto* bytes = wav.constData();
        if (wav.size() <= header || wav.size() % 2 || !wav.startsWith("RIFF") ||
            wav.mid(8, 8) != "WAVEfmt " || wav.mid(36, 4) != "data" ||
            qFromLittleEndian<quint16>(bytes+20) != 1 || qFromLittleEndian<quint16>(bytes+22) != 1 ||
            qFromLittleEndian<quint32>(bytes+24) != rate || qFromLittleEndian<quint16>(bytes+34) != 16 ||
            qFromLittleEndian<quint32>(bytes+40) != wav.size()-header ||
            !(stem.startSec >= 0 && stem.startSec <= 90 && stem.clip.seconds > 0 && stem.clip.seconds <= 90) ||
            !(stem.gainDb >= -192 && stem.gainDb <= 48))
            throw std::runtime_error("混音轨道的时间、增益或听评音频无效");
        data = bytes + header;
        begin = int(std::lround(stem.startSec*rate));
        const int length = int(std::lround(stem.clip.seconds*rate));
        if (length == 0 || length > (wav.size()-header)/2)
            throw std::runtime_error("混音测量范围超出实际音频");
        end = begin + length;
        gain = powerRatio(stem.gainDb) / (32768. * 32768.);
    }
    double power(int first, int last) const {
        double sum = 0;
        const int stop = std::min(end, last);
        for (int i = std::max(begin, first); i < stop; ++i) {
            const double sample = qFromLittleEndian<qint16>(data + (i-begin)*2);
            sum += sample * sample;
        }
        return sum * gain / (last-first);
    }
};

template<class Read>
void windows(int first, int last, int size, Read read) {
    size = std::min(size, last-first);
    for (int i = first;; i = std::min(i + std::max(1, size/2), last-size)) {
        read(i, i+size);
        if (i+size == last) break;
    }
}

double percentile(std::vector<double> values, int percent) {
    std::sort(values.begin(), values.end());
    return values[(values.size()-1)*percent/100];
}

struct Window {
    int begin;
    double voice, original, bed;
};
} // namespace

J balance(const QList<Stem>& voices, const Stem* source, const Stem& music, const J& rules) {
    auto rule = [&](const char* name, double low, double high) {
        const double value = rules.at(name).get<double>();
        if (!(value >= low && value <= high)) throw std::runtime_error("混音测量规则超出范围");
        return value;
    };
    const int size = int(std::lround(rule("windowMs", 40, 1000) * rate / 1000.));
    const double floor = rule("activityFloorDb", -80, -10);
    const double range = rule("activityRangeDb", 1, 40);
    const double bedGap = rule("musicToSourceDb", 0, 48);
    const double mixGap = rule("voiceToBackgroundDb", 0, 30);
    const double sourceGap = rule("voiceToSourceDb", mixGap+1, 60);
    const double dip = rule("briefDipDb", 0, mixGap);
    const double reserve = rule("headroomDb", 0, 3);
    const double maxSource = rule("maxSourceCutDb", 0, 72);
    const double maxMusic = rule("maxMusicCutDb", 0, 36);
    auto correction = [&](double allowed) {
        return allowed >= -1e-6 ? 0. : std::floor((allowed-reserve)*10.)/10.;
    };

    if (voices.isEmpty()) throw std::runtime_error("缺少可测量的旁白");
    const Wave bed(music);
    const double bedDb = db(bed.power(bed.begin, bed.end));
    if (bedDb < floor) throw std::runtime_error("配乐过静，无法验证混音");
    const auto original = source ? std::optional<Wave>(*source) : std::nullopt;
    const double originalDb = original ? db(original->power(bed.begin, bed.end)) : -120.;
    const double wholeLimit = bedDb - originalDb - bedGap;
    double sourceLimit = 0;
    J cues = J::array();
    std::vector<std::vector<Window>> active;
    for (const auto& stem : voices) {
        const Wave voice(stem);
        std::vector<Window> frames;
        std::vector<double> levels;
        windows(voice.begin, voice.end, size, [&](int a, int b) {
            const double power = voice.power(a,b);
            frames.push_back({a, power, original ? original->power(a,b) : 0., bed.power(a,b)});
            levels.push_back(db(power));
        });
        const double gate = std::max(floor, percentile(levels,90)-range);
        auto& speech = active.emplace_back();
        std::vector<double> margins;
        double sourceMargin = 1e6, worst = 1e6;
        int worstAt = 0;
        for (const auto& f : frames) {
            const double voiceDb = db(f.voice);
            if (voiceDb < gate) continue;
            speech.push_back(f);
            const double margin = voiceDb - db(f.original+f.bed);
            margins.push_back(margin);
            sourceMargin = std::min(sourceMargin, voiceDb-db(f.original));
            if (margin < worst) { worst = margin; worstAt = f.begin; }
        }
        if (speech.empty()) throw std::runtime_error("旁白没有有效发声，无法验证混音");
        sourceLimit = std::min(sourceLimit, sourceMargin-sourceGap);
        cues.push_back({{"startSec",stem.startSec},{"gainDb",stem.gainDb},{"gateDb",gate},
            {"windows",frames.size()},{"activeWindows",speech.size()},{"worstSec",double(worstAt)/rate},
            {"minVoiceToSourceDb",source ? J(sourceMargin) : J(nullptr)},
            {"minVoiceToBackgroundDb",worst},{"p10VoiceToBackgroundDb",percentile(margins,10)}});
    }

    // Reserve room for the retained original first. Solve the remaining power
    // budget per window, then enforce both a per-cue P10 and a short dip limit.
    // Recheck the original against the *reduced* bed to avoid a second cut.
    const double sourceFactor = powerRatio(correction(std::min(sourceLimit,wholeLimit)));
    double musicLimit = 0;
    for (const auto& speech : active) {
        std::vector<double> limits;
        for (const auto& f : speech) {
            auto room = [&](double gap) {
                const double leftover = f.voice / powerRatio(gap) - f.original * sourceFactor;
                return f.bed > 0. ? db(leftover / f.bed) : 120.;
            };
            limits.push_back(room(mixGap));
            musicLimit = std::min(musicLimit, room(mixGap-dip));
        }
        musicLimit = std::min(musicLimit, percentile(limits,10));
    }
    const double musicDelta = correction(musicLimit);
    const double sourceDelta = source ? correction(std::min(sourceLimit,wholeLimit+musicDelta)) : 0.;
    if (-sourceDelta > maxSource || -musicDelta > maxMusic || bedDb+musicDelta < floor)
        throw std::runtime_error("混音遮蔽超过可调范围，已保留原声和候选");

    return {{"ok",sourceDelta == 0. && musicDelta == 0.},
        {"sourceDeltaDb",sourceDelta},{"musicDeltaDb",musicDelta},
        {"sourceGainDb",source ? J(source->gainDb) : J(nullptr)},{"musicGainDb",music.gainDb},
        {"sourceRmsDb",source ? J(originalDb) : J(nullptr)},{"musicRmsDb",bedDb},
        {"musicToSourceDb",source ? J(bedDb-originalDb) : J(nullptr)},{"voices",cues}};
}
} // namespace manduo::agent
