// Standalone native probe linked with the manduo-mcp libraries. Exercise
// classifier-private feature records without adding a production test API.
#include "media/ShotBoundary.cpp"
#include <iostream>
using namespace manduo::media;
using namespace manduo::media::detail;
#define CHECK(cond) do { if (!(cond)) { std::cerr << "CHECK failed: " #cond << "\n"; return 1; } } while (0)

static CutReport classify(const std::vector<FrameFeature>& samples) {
    CutReport report;
    classifyBoundaries(samples, 0.35, report);
    for (const auto& mark : report.cuts)
        std::cout << " " << mark.type << "@" << mark.frame;
    for (const auto& mark : report.lowConfidenceCandidates)
        std::cout << " candidate:" << mark.type << "@" << mark.frame;
    std::cout << "\n";
    return report;
}

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const auto clock = analysisClock(argv[1]);
    std::vector<FrameFeature> f;
    CHECK(decodeFeaturesWithFfmpeg(argv[1], clock, f, 0, -1) && f.size() == 662);

    // Omit all but 3-5 original samples of the middle shot at feature level.
    // Retain the real source indices, including the jump to 105.
    for (int length : {3, 4, 5}) {
        std::vector<FrameFeature> samples(f.begin() + 60, f.begin() + 77 + length);
        samples.insert(samples.end(), f.begin() + 105, f.begin() + 121);
        std::cout << "insert " << length;
        const auto r = classify(samples);
        CHECK(r.cuts.size() == 2 && r.cuts[0].frame == 77 && r.cuts[1].frame == 105);
        CHECK(r.cuts[0].type == "hard" && r.cuts[1].type == "hard");
        CHECK(r.cuts[1].prevFrame == 77 + length - 1);
    }

    // Numeric feature fixtures only, never encode or write media. Histograms
    // interpolate at a constant rate; moving cells use two distinct shots.
    for (bool black : {false, true}) {
        std::vector<FrameFeature> samples;
        for (int i = 0; i <= 12; ++i) {
            FrameFeature v;
            const double t = i / 12.0;
            v.frameIndex = i;
            v.relPts = i * 512;
            v.lumaHist[10] = 1 - t;
            v.lumaHist[black ? 0 : 4] = t;
            for (size_t j = 0; j < v.motion.size(); ++j) {
                v.motion[j] = static_cast<uint8_t>((1 - t) * f[451 + i].motion[j]
                                                + t * (black ? 0 : f[488 + i].motion[j]));
                v.meanLuma += v.motion[j] / double(v.motion.size());
            }
            samples.push_back(v);
        }
        std::cout << (black ? "fade" : "moving dissolve");
        const auto r = classify(samples);
        CHECK(r.cuts.size() == 1 && r.cuts.front().frame == 6);
        CHECK(r.cuts.front().type == (black ? "fade_black" : "dissolve"));
        CHECK(r.cuts.front().transitionStartFrame == 1 && r.cuts.front().transitionEndFrame == 12);
    }

    std::cout << "range";
    const auto r = classify({f.begin() + 347, f.begin() + 578});
    CHECK(r.cuts.size() == 2 && r.cuts[0].frame == 451 && r.cuts[1].frame == 488);
    CHECK(r.lowConfidenceCandidates.size() == 5);
    std::cout << "PASS\n";
}
