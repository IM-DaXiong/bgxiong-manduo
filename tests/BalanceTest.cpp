#include "agent/audio/Balance.h"
#include "agent/audio/Voice.h"
#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace manduo::agent;

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Operation>
void rejected(Operation operation, const char* message) {
    try { operation(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error(message);
}

// A bipolar square wave of known RMS, with optional leading and trailing silence.
Stem sound(double level, int seconds, double start = 0., int on = 0, int off = 100) {
    QByteArray wav;
    QDataStream out(&wav,QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    const int count = seconds*16000;
    out.writeRawData("RIFF",4);
    out << quint32(36+count*2);
    out.writeRawData("WAVEfmt ",8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(16000)
        << quint32(32000) << quint16(2) << quint16(16);
    out.writeRawData("data",4);
    out << quint32(count*2);
    for (int i=0; i<count; ++i) {
        const bool active = i>=on*16000 && i<off*16000;
        out << qint16(active ? ((i/40)%2 ? -16384 : 16384) : 0);
    }
    const double reference = 20.*std::log10(0.5);
    return {{wav,reference,reference,double(seconds)},start,level-reference};
}

void test(const J& rules) {
    const auto voice = sound(-20,1,3);
    const auto music = sound(-27,6);
    auto silent = sound(-10,6,0,0,0);
    const auto absent = balance({voice},nullptr,music,rules);
    check(absent.at("ok") == true && absent.at("sourceRmsDb").is_null(), "absent original");
    check(balance({voice},&silent,music,rules).at("ok") == true, "silent original");
    rejected([&]{ balance({silent},nullptr,music,rules); }, "silent speech accepted");
    rejected([&]{ balance({voice},nullptr,silent,rules); }, "silent music accepted");
    rejected([&]{ balance({},nullptr,music,rules); }, "absent dialogue accepted");

    // Same whole-file energy. Only the second placement overlaps the words.
    const auto gap = sound(-39,6,0,1,2);
    const auto overlap = sound(-39,6,0,3,4);
    const auto before = balance({voice},&gap,music,rules);
    const auto after = balance({voice},&overlap,music,rules);
    check(before.at("ok") == true && before.at("sourceRmsDb") == after.at("sourceRmsDb"),
          "same RMS different time");
    check(after.at("sourceDeltaDb") < -3 && after.at("musicDeltaDb") == 0 &&
          after.at("voices").at(0).at("worstSec") == 3., "local masking missed");
    // The first non-silent window contains only 90 ms of speech in 220 ms.
    // At -20 dBFS that leaves 3.12 dB over the bed, so music alone needs a cut.
    const auto delayed = sound(-20,3,1,2,3);
    const auto pauses = balance({delayed},&gap,music,rules);
    const auto& cue = pauses.at("voices").at(0);
    check(cue.at("activeWindows") == 10 && cue.at("windows") == 27 &&
          std::abs(cue.at("worstSec").get<double>()-2.87) < 1e-6, "pause treated as speech");
    check(pauses.at("ok") == false && pauses.at("sourceDeltaDb") == 0 &&
          std::abs(pauses.at("musicDeltaDb").get<double>()+2.4) < 1e-6, "onset masking misattributed");
    auto quieterBed = music;
    quieterBed.gainDb += pauses.at("musicDeltaDb").get<double>();
    check(balance({delayed},&gap,quieterBed,rules).at("ok") == true, "pause repair did not converge");
    check(balance({sound(-18,3,1,2,3)},&gap,music,rules).at("ok") == true,
          "pause with clear onset should not require any cut");

    auto loud = sound(-10,6);
    const auto fix = balance({voice},&loud,music,rules);
    check(fix.at("ok") == false && fix.at("sourceDeltaDb") < -34 && fix.at("musicDeltaDb") == 0,
          "loud original not corrected independently");
    loud.gainDb += fix.at("sourceDeltaDb").get<double>();
    const auto fixed = balance({voice},&loud,music,rules);
    check(fixed.at("ok") == true && fixed.at("musicToSourceDb") >= rules.at("musicToSourceDb"),
          "source cut did not converge");
    loud.gainDb += 2.;
    check(balance({voice},&loud,music,rules).at("ok") == false, "later gain change bypassed check");

    // Each background clears its own limit, their combined power does not.
    auto original = sound(-42.1,6);
    auto bed = sound(-25.02,6);
    check(balance({voice},nullptr,bed,rules).at("ok") == true, "unnecessary music cut");
    const auto combined = balance({voice},&original,bed,rules);
    check(combined.at("musicDeltaDb") < 0 && combined.at("musicDeltaDb") > -1 &&
          combined.at("sourceDeltaDb") < 0, "combined background not corrected minimally");
    original.gainDb += combined.at("sourceDeltaDb").get<double>();
    bed.gainDb += combined.at("musicDeltaDb").get<double>();
    check(balance({voice},&original,bed,rules).at("ok") == true, "repeated cut after convergence");

    auto quietLine = sound(-27,1,1);
    const auto two = balance({voice,quietLine},nullptr,music,rules);
    check(two.at("musicDeltaDb") <= -5 && two.at("voices").size() == 2, "quiet line ignored");
    auto trimmed = sound(-25,8,0,6,8);
    trimmed.clip.seconds = 6;
    rejected([&]{ balance({voice},nullptr,trimmed,rules); }, "unplaced music tail measured");
    rejected([&]{ balance({voice},nullptr,sound(-2,6),rules); }, "unbounded cut accepted");
    auto corrupt = voice;
    corrupt.clip.wav.chop(4);
    rejected([&]{ balance({corrupt},nullptr,music,rules); }, "truncated waveform accepted");
}
} // namespace

int main(int argc,char** argv) try {
    QCoreApplication app(argc,argv);
    QFile file(app.arguments().value(1,app.applicationDirPath()+"/director.zh-CN.json"));
    check(file.open(QIODevice::ReadOnly), "missing director rules");
    const auto config = J::parse(file.readAll().toStdString());
    test(config.contains("balance") ? config.at("balance") : config);
    if(app.arguments().size()==3) {
        auto voice=sound(-20,2).clip;
        auto silent=sound(-20,2,0,3,4).clip;
        const auto match=compareVoices(app.arguments()[2],voice,{voice,silent},config.at("voiceMatch"),[]{return false;});
        check(match.at("eligible")==J::array({true,false}) && match.at("scores").at(0)>.99,
              "same audio and silence were not distinguished");
        std::cout << "Speaker process verified" << std::endl;
    }
    std::cout << "Balance tests passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
