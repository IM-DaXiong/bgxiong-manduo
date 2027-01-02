#include "media/Silence.h"
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv) {
    if (argc != 13) return 2;
    using namespace manduo;
    try {
        const auto number = [&](int i) { return std::stoi(argv[i]); };
        const Rational fps{number(2), number(3)};
        const Rational tick{fps.den, fps.num};
        Clip clip;
        clip.timeline = {number(4), number(4) + number(5)};
        clip.sourceStart = {number(6), tick};
        const auto speed = number(7);
        clip.sourceEnd = {number(6) + number(5) * speed / 100, tick};
        if (speed != 100) {
            clip.speed = SpeedCurve{};
            clip.speed->keys = {{0., speed / 100.}, {double(clip.sourceEnd.pts), speed / 100.}};
        }
        const media::SilenceOptions opts{number(8), number(9), number(10), number(11), number(12)};
        const std::atomic_bool cancel{std::string(argv[1]) == "cancel"};
        for (const auto& cut : media::detectSilence(argv[1], clip, fps, opts, &cancel))
            std::cout << cut.begin << " " << cut.end << "\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
