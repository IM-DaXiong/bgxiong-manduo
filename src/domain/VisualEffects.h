#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
namespace manduo {
using FxPoint=std::array<double,2>;
using FxPoints=std::vector<FxPoint>;
struct ShapeKey {
    int64_t frame{};
    FxPoints points;
    bool operator==(const ShapeKey&) const=default;
};
struct GradeKey {
    int64_t frame{};
    double cropLeft{},cropRight{},cropTop{},cropBottom{},brightness{},contrast{1},saturation{1},temperature{};
    bool operator==(const GradeKey&) const=default;
};
struct VisualEffects {
    // Source-normalised coordinates. Ellipses and rectangles use opposite corners.
    std::string shape,local;
    FxPoints points;
    std::vector<ShapeKey> shapeKeys;
    double feather{};
    bool inverted{};
    int radius{12};
    std::string chroma,whiteBalance;
    double tolerance{.18},softness{.08};
    std::string blend{"normal"};
    FxPoints red,green,blue,luma;
    std::string cube,cubeSha;
    double strength{1};
    std::vector<GradeKey> gradeKeys;
    bool operator==(const VisualEffects&) const=default;
};
inline bool validShape(const std::string& shape,const FxPoints& p) {
    for (auto a:p) for (double d:a) if (!(d>=0 && d<=1)) return false;
    if (shape=="rect" || shape=="ellipse")
        return p.size()==2 && p[0][0]<p[1][0] && p[0][1]<p[1][1];
    const auto n=p.size();
    if (shape!="path" || n<3 || n>1024) return false;
    auto cross=[](auto a,auto b,auto c) {return (b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);};
    double area=0;
    for (size_t i=0;i<n;++i) {
        auto a=p[i], b=p[(i+1)%n];
        if (a==b) return false;
        area+=cross(FxPoint{},a,b);
        for (size_t j=i+2;j<n;++j) {
            if (i==0 && j+1==n) continue;
            auto c=p[j],d=p[(j+1)%n];
            auto disjoint=[&](int ch){return std::max(std::min(a[ch],b[ch]),std::min(c[ch],d[ch]))>
                std::min(std::max(a[ch],b[ch]),std::max(c[ch],d[ch]));};
            if (!disjoint(0) && !disjoint(1) && cross(a,b,c)*cross(a,b,d)<=0 && cross(c,d,a)*cross(c,d,b)<=0) return false;
        }
    }
    return std::abs(area)>1e-12;
}
inline bool validGrade(const auto& k) {
    return k.cropLeft>=0 && k.cropRight>=0 && k.cropLeft+k.cropRight<1 &&
        k.cropTop>=0 && k.cropBottom>=0 && k.cropTop+k.cropBottom<1 &&
        std::abs(k.brightness)<=1 && std::abs(k.temperature)<=1 &&
        k.contrast>=0 && k.contrast<=4 && k.saturation>=0 && k.saturation<=4;
}
inline bool validEffects(const VisualEffects& f) {
    auto rgb=[](const auto& v){return v.empty() || (v.size()==7 && v[0]=='#' &&
        v.find_first_not_of("0123456789abcdefABCDEF",1)==std::string::npos);};
    if (!rgb(f.chroma) || !rgb(f.whiteBalance) || !(f.tolerance>=0 && f.tolerance<=2) ||
        !(f.softness>=0 && f.softness<=2) || !(f.feather>=0 && f.feather<=1) ||
        !(f.strength>=0 && f.strength<=1) || f.radius<1 || f.radius>4096 ||
        (f.blend!="normal" && f.blend!="multiply" && f.blend!="screen" && f.blend!="overlay") ||
        (f.cube.empty()!=f.cubeSha.empty()) || (!f.cube.empty() && f.cubeSha.size()!=64)) return false;
    if (f.shape.empty()) {
        if (!f.local.empty() || !f.shapeKeys.empty() || !f.points.empty()) return false;
    } else if (!validShape(f.shape,f.points) ||
        (f.local!="blur" && f.local!="mosaic" && f.local!="alpha")) return false;
    int64_t last=-1;
    for (const auto& k:f.shapeKeys) {
        if (k.frame<=last || k.points.size()!=f.points.size() || !validShape(f.shape,k.points)) return false;
        last=k.frame;
    }
    last=-1;
    for (const auto& k:f.gradeKeys) {
        if (k.frame<=last || !validGrade(k)) return false;
        last=k.frame;
    }
    for (const auto* line:{&f.red,&f.green,&f.blue,&f.luma}) {
        if (!line->empty() && (line->front()[0]!=0 || line->back()[0]!=1)) return false;
        double x=-1;
        for (auto v:*line) {
            if (!(v[0]>x && v[0]>=0 && v[0]<=1 && v[1]>=0 && v[1]<=1)) return false;
            x=v[0];
        }
    }
    return true;
}
template<class K,class F> inline void sampleEffects(const std::vector<K>& keys,double frame,F put) {
    if (keys.empty()) return;
    auto b=std::upper_bound(keys.begin(),keys.end(),frame,[](double v,const K& k){return v<k.frame;});
    if (b==keys.begin()) put(*b,*b,0.);
    else if (b==keys.end()) put(keys.back(),keys.back(),0.);
    else {auto& a=*std::prev(b);put(a,*b,(frame-a.frame)/(b->frame-a.frame));}
}
inline void gradeAt(auto& t,double frame) {
    sampleEffects(t.effects.gradeKeys,frame,[&](const auto& a,const auto& b,double u) {
        auto mix=[&](double x,double y){return x+(y-x)*u;};
        t.brightness=mix(a.brightness,b.brightness); t.contrast=mix(a.contrast,b.contrast);
        t.saturation=mix(a.saturation,b.saturation); t.temperature=mix(a.temperature,b.temperature);
        t.cropLeft=mix(a.cropLeft,b.cropLeft); t.cropRight=mix(a.cropRight,b.cropRight);
        t.cropTop=mix(a.cropTop,b.cropTop); t.cropBottom=mix(a.cropBottom,b.cropBottom);
    });
}
}
