#include "media/BuiltinLuts.h"

#include "project/Sha256.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <unordered_map>

namespace manduo::media {
namespace {

using RGB = std::array<double, 3>;

inline double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

// ITU-R BT.709 OETF with gentle highlight shoulder to preserve detail above 1.0 scene-referred.
double linearToRec709(double x, double knee = 0.90) {
    if (x <= 0.0) return 0.0;
    // A late knee maps multiple stops of bright wedding fabric to the
    // same 8-bit code. Reserve headroom for new S-Log3 and V-Log cubes.
    // The curve is continuous with slope one at the knee.
    if (x > knee) {
        const double over = x - knee;
        const double span = 1.0 - knee;
        x = knee + span * (over / (over + span));
    }
    if (x < 0.018) return 4.5 * x;
    return std::clamp(1.099 * std::pow(x, 0.45) - 0.099, 0.0, 1.0);
}

RGB mulMat3(const double m[9], const RGB& v) {
    return {
        m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
        m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
        m[6] * v[0] + m[7] * v[1] + m[8] * v[2],
    };
}

// Slight mid-contrast boost (in display-referred 709) so log footage looks crisp and natural
// immediately out-of-camera without crushing shadows or clipping skin highlights.
double applyDisplayContrast(double v, double strength = 0.25) {
    v = clamp01(v);
    const double s = v * v * (3.0 - 2.0 * v);
    return clamp01(v * (1.0 - strength) + s * strength);
}

RGB applyDisplaySat(RGB rgb, double sat) {
    const double y = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
    for (int c = 0; c < 3; ++c) rgb[c] = clamp01(y + (rgb[c] - y) * sat);
    return rgb;
}

// Sony S-Log3 official inverse EOTF (normalized 0..1 code value -> scene linear reflection)
double slog3ToLinear(double x) {
    const double cv = x * 1023.0;
    if (cv >= 171.2102946929) {
        return std::pow(10.0, (cv - 420.0) / 261.5) * (0.18 + 0.01) - 0.01;
    }
    return (cv - 95.0) * 0.01125000 / (171.2102946929 - 95.0);
}

// Panasonic V-Log official inverse EOTF
double vlogToLinear(double x) {
    if (x < 0.181) return (x - 0.125) / 5.6;
    return std::pow(10.0, (x - 0.598206) / 0.241514) - 0.00873;
}

// Canon C-Log3 inverse approximation (Canon White Paper)
double clog3ToLinear(double x) {
    if (x < 0.097465473) return -(std::pow(10.0, (0.12783901 - x) / 0.36726845) - 1.0) / 14.98325;
    if (x <= 0.15277891) return (x - 0.12512219) / 1.9754798;
    return (std::pow(10.0, (x - 0.12240537) / 0.36726845) - 1.0) / 14.98325;
}

// DJI D-Log M balanced inverse curve (D-Log M has less extreme gamut shift than full S-Gamut3)
double dlogmToLinear(double x) {
    if (x < 0.14) return std::max(0.0, (x - 0.06) / 3.8);
    return std::pow(10.0, (x - 0.54) / 0.28) * 0.18;
}

template <typename Fn>
BuiltinLutSpec generateCubeSpec(const std::string& id, const std::string& title, Fn mapRgb) {
    constexpr int kEdge = 17;
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "TITLE \"" << title << "\"\n";
    oss << "LUT_3D_SIZE " << kEdge << "\n";
    oss << "DOMAIN_MIN 0.0 0.0 0.0\n";
    oss << "DOMAIN_MAX 1.0 1.0 1.0\n";
    oss << std::fixed << std::setprecision(5);

    // .cube order: R varies fastest, then G, then B.
    for (int b = 0; b < kEdge; ++b) {
        const double fb = static_cast<double>(b) / (kEdge - 1);
        for (int g = 0; g < kEdge; ++g) {
            const double fg = static_cast<double>(g) / (kEdge - 1);
            for (int r = 0; r < kEdge; ++r) {
                const double fr = static_cast<double>(r) / (kEdge - 1);
                const RGB out = mapRgb(RGB{fr, fg, fb});
                oss << clamp01(out[0]) << ' ' << clamp01(out[1]) << ' ' << clamp01(out[2]) << '\n';
            }
        }
    }

    BuiltinLutSpec spec;
    spec.id = id;
    spec.title = title;
    spec.cubeText = oss.str();
    spec.cubeSha = project::sha256Bytes(spec.cubeText);
    VisualEffects fx;
    fx.cube = spec.cubeText;
    fx.cubeSha = spec.cubeSha;
    spec.parsed.parse(fx);
    return spec;
}

const std::unordered_map<std::string, BuiltinLutSpec>& lutRegistry() {
    static const std::unordered_map<std::string, BuiltinLutSpec> kRegistry = []() {
        std::unordered_map<std::string, BuiltinLutSpec> m;

        // S-Gamut3.Cine -> BT.709 matrix (official Sony conversion coefficients, D65)
        static constexpr double kSGamut3CineTo709[9] = {
            1.84677897, -0.52598612, -0.32079285,
            -0.16379067, 1.30750788, -0.14371721,
            -0.02585296, -0.16207807, 1.18793103,
        };
        m.emplace("slog3_to_709", generateCubeSpec("slog3_to_709", "BGXiong S-Log3 to Rec.709", [](const RGB& v) {
            // Expose +0.0 stops balanced around 18% middle grey (CV 420 -> ~0.41)
            RGB lin = {slog3ToLinear(v[0]), slog3ToLinear(v[1]), slog3ToLinear(v[2])};
            lin = mulMat3(kSGamut3CineTo709, lin);
            RGB out = {
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[0]) * 1.15, 0.45), 0.18),
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[1]) * 1.15, 0.45), 0.18),
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[2]) * 1.15, 0.45), 0.18),
            };
            return applyDisplaySat(out, 1.04);
        }));

        // V-Gamut -> BT.709 matrix (official Panasonic V-Gamut White Paper)
        static constexpr double kVGamutTo709[9] = {
            1.806576, -0.695697, -0.110879,
            -0.170090, 1.305955, -0.135865,
            -0.025206, -0.154468, 1.179674,
        };
        m.emplace("vlog_to_709", generateCubeSpec("vlog_to_709", "BGXiong V-Log to Rec.709", [](const RGB& v) {
            RGB lin = {vlogToLinear(v[0]), vlogToLinear(v[1]), vlogToLinear(v[2])};
            lin = mulMat3(kVGamutTo709, lin);
            RGB out = {
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[0]) * 1.12, 0.45), 0.18),
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[1]) * 1.12, 0.45), 0.18),
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[2]) * 1.12, 0.45), 0.18),
            };
            return applyDisplaySat(out, 1.04);
        }));

        // Canon Cinema Gamut -> BT.709 gentle matrix
        static constexpr double kCGamutTo709[9] = {
            1.55, -0.45, -0.10,
            -0.12, 1.24, -0.12,
            -0.02, -0.14, 1.16,
        };
        m.emplace("clog3_to_709", generateCubeSpec("clog3_to_709", "BGXiong C-Log3 to Rec.709", [](const RGB& v) {
            RGB lin = {clog3ToLinear(v[0]), clog3ToLinear(v[1]), clog3ToLinear(v[2])};
            lin = mulMat3(kCGamutTo709, lin);
            RGB out = {
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[0]) * 1.10), 0.20),
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[1]) * 1.10), 0.20),
                applyDisplayContrast(linearToRec709(std::max(0.0, lin[2]) * 1.10), 0.20),
            };
            return applyDisplaySat(out, 1.05);
        }));

        m.emplace("dlogm_to_709", generateCubeSpec("dlogm_to_709", "BGXiong D-Log M to Rec.709", [](const RGB& v) {
            RGB out = {
                applyDisplayContrast(linearToRec709(std::max(0.0, dlogmToLinear(v[0]))), 0.22),
                applyDisplayContrast(linearToRec709(std::max(0.0, dlogmToLinear(v[1]))), 0.22),
                applyDisplayContrast(linearToRec709(std::max(0.0, dlogmToLinear(v[2]))), 0.22),
            };
            return applyDisplaySat(out, 1.18);
        }));

        // Neutral generic 10-bit Log -> Rec.709 technical curve
        m.emplace("auto_rec709", generateCubeSpec("auto_rec709", "BGXiong Auto Log to Rec.709", [](const RGB& v) {
            auto mapC = [](double x) {
                const double t = std::clamp((x - 0.08) / 0.80, 0.0, 1.0);
                const double g = std::pow(t, 0.90);
                return applyDisplayContrast(g, 0.38);
            };
            return applyDisplaySat(RGB{mapC(v[0]), mapC(v[1]), mapC(v[2])}, 1.32);
        }));

        return m;
    }();
    return kRegistry;
}

}  // namespace

bool isNoopLutPreset(const std::string& preset) {
    return preset.empty() || preset == "none" || preset == "off";
}

bool isAutoLutPreset(const std::string& preset) {
    return preset == "auto" || preset == "auto_rec709";
}

const BuiltinLutSpec* findBuiltinLut(const std::string& id) {
    const auto& reg = lutRegistry();
    auto it = reg.find(id);
    if (it != reg.end()) return &it->second;
    if (id == "clog_to_709") {
        auto it2 = reg.find("clog3_to_709");
        if (it2 != reg.end()) return &it2->second;
    }
    return nullptr;
}

std::vector<std::string> listBuiltinLutIds() {
    return {"slog3_to_709", "vlog_to_709", "clog3_to_709", "dlogm_to_709", "auto_rec709"};
}

void applyCubeLutRgb24(const project::Cube& cube,
                       std::vector<uint8_t>& rgb,
                       double strength) {
    if (cube.edge < 2 || cube.samples.empty()) return;
    const double s = clamp01(strength);
    if (s <= 0.0) return;
    for (size_t i = 0; i + 2 < rgb.size(); i += 3) {
        const RGB in{rgb[i] / 255.0, rgb[i + 1] / 255.0, rgb[i + 2] / 255.0};
        const RGB mapped = cube.map(in);
        for (int c = 0; c < 3; ++c) {
            const double out = clamp01(in[c] * (1.0 - s) + mapped[c] * s);
            rgb[i + c] = static_cast<uint8_t>(std::llround(out * 255.0));
        }
    }
}

}  // namespace manduo::media
