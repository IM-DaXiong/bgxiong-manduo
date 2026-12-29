#pragma once
#include "Sha256.h"
#include "domain/VisualEffects.h"
#include <filesystem>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace manduo::project {
// Store the selected LUT and content identity together in every frozen transform.
// Editing, packaging and rendering must never reopen an arbitrary path from JSON.
struct Cube {
    using RGB=std::array<double,3>;
    int edge{};
    RGB low{},high{1,1,1};
    std::vector<RGB> samples;
    bool parse(const VisualEffects& fx) {
        if (fx.cube.empty()) return fx.cubeSha.empty();
        if (sha256Bytes(fx.cube)!=fx.cubeSha) return false;
        std::istringstream text(fx.cube);
        std::string line;
        while (std::getline(text,line)) {
            line=line.substr(0,line.find('#'));
            std::istringstream row(line);
            row.imbue(std::locale::classic());
            std::string field;
            if (!(row>>field) || field=="TITLE") continue;
            auto read=[&](RGB& target) {
                if (!(row>>target[0]>>target[1]>>target[2])) return false;
                for (auto x:target) if (!std::isfinite(x)) return false;
                return true;
            };
            if (field=="LUT_3D_SIZE") {
                if (edge || !(row>>edge) || edge<2 || edge>1024) return false;
            } else if (field=="DOMAIN_MIN") {
                if (!read(low)) return false;
            } else if (field=="DOMAIN_MAX") {
                if (!read(high)) return false;
            } else {
                row.clear();row.seekg(0);
                RGB rgb{};
                if (!edge || !read(rgb)) return false;
                samples.push_back(rgb);
            }
            if (row>>field) return false;
        }
        for (int c=0;c<3;++c) if (low[c]>=high[c]) return false;
        return edge>1 && samples.size()==size_t(edge)*edge*edge;
    }
    RGB map(RGB rgb) const {
        int k[3];
        for (int c=0;c<3;++c) {
            auto v=std::clamp((rgb[c]-low[c])/(high[c]-low[c]),0.,1.)*(edge-1);
            k[c]=std::min(int(v),edge-2);
            rgb[c]=v-k[c];
        }
        RGB out{};
        for (int b=0;b<=1;++b) for (int g=0;g<=1;++g) for (int r=0;r<=1;++r) {
            auto w=(r?rgb[0]:1-rgb[0])*(g?rgb[1]:1-rgb[1])*(b?rgb[2]:1-rgb[2]);
            const auto& v=samples[k[0]+r+edge*(k[1]+g+edge*(k[2]+b))];
            for (int c=0;c<3;++c) out[c]+=v[c]*w;
        }
        return out;
    }
};
VisualEffects importCube(const std::filesystem::path& file);
}
