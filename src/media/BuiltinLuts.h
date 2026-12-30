#pragma once

#include "domain/VisualEffects.h"
#include "project/Cube.h"
#include <cstdint>
#include <string>
#include <vector>

namespace manduo::media {

struct BuiltinLutSpec {
    std::string id;
    std::string title;
    std::string cubeText;
    std::string cubeSha;
    project::Cube parsed;
};

// Returns true for "", "none", "off" (no-op presets).
bool isNoopLutPreset(const std::string& preset);

// Returns true for "auto" or "auto_rec709".
bool isAutoLutPreset(const std::string& preset);

// Resolves a built-in 17x17x17 technical Rec.709 .cube preset by canonical ID:
//   "slog3_to_709", "vlog_to_709", "clog3_to_709", "dlogm_to_709", "auto_rec709"
// Returns nullptr if unknown. (Cached immutable singletons generated once in <1ms.)
const BuiltinLutSpec* findBuiltinLut(const std::string& id);

// Convenience list of canonical IDs for error messages and capabilities.
std::vector<std::string> listBuiltinLutIds();

// Applies a parsed project::Cube to packed 24-bit RGB pixels using the exact same
// trilinear interpolation as ColorOps::gradeImage during timeline monitor & export.
void applyCubeLutRgb24(const project::Cube& cube,
                       std::vector<uint8_t>& rgb,
                       double strength = 1.0);

// Populates VisualEffects.{cube, cubeSha, strength} from a built-in LUT spec.
inline void attachBuiltinLut(VisualEffects& fx, const BuiltinLutSpec& spec, double strength = 1.0) {
    fx.cube = spec.cubeText;
    fx.cubeSha = spec.cubeSha;
    fx.strength = strength;
}

}  // namespace manduo::media
