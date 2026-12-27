// Split the volume segment before changing any gains. motionAt interpolates
// values but does not return the original handles for an interior sample.
inline bool insertGainPoint(manduo::Transform& curve, int64_t frame) {
    if (frame < 0) return false;
    auto& keys = curve.keys;
    const auto right = std::lower_bound(keys.begin(), keys.end(), frame,
        [](const auto& key, int64_t f) { return key.frame < f; });
    if (right != keys.end() && right->frame == frame) return true;
    auto mid = manduo::motionAt(curve, double(frame));
    clearGainRange(mid);
    if (!std::isfinite(mid.gainDb) || mid.gainDb < -96 || mid.gainDb > 24) return false;
    mid.frame = frame;
    if (right != keys.begin() && right != keys.end()) {
        auto& a = *std::prev(right);
        auto& b = *right;
        auto preset = a.curve;
        auto out = a.outHandle, in = b.inHandle;
        if (auto p = a.propCurves.find("volume"); p != a.propCurves.end() && !p->second.curve.empty()) {
            preset = p->second.curve;
            out = p->second.outHandle;
            if (auto q = b.propCurves.find("volume"); q != b.propCurves.end()) in = q->second.inHandle;
        }
        if (preset.empty()) preset = a.easing == "smooth" ? "easeInOut" : a.easing;
        if (preset == "hold") {
            mid.propCurves["volume"].curve = "hold";
        } else if (preset != "linear" && a.gainDb != b.gainDb) {
            // Model.h uses normalised vertical handles, even for dB curves.
            const double span = double(b.frame - a.frame), cut = double(frame - a.frame);
            if (preset != "custom") manduo::computePresetHandles(span, 1., preset, out, in);
            using Point = manduo::BezierHandle;
            const Point p1{std::clamp(out.du, 0., span), out.dv};
            const Point p2{span + std::clamp(in.du, -span, 0.), 1. + in.dv};
            const auto split = manduo::evalCubicBezierAtX(0., 0., p1.du, p1.dv, p2.du, p2.dv, span, 1., cut);
            const auto blend = [&](Point p, Point q) -> Point {
                return {p.du + split.s * (q.du - p.du), p.dv + split.s * (q.dv - p.dv)};
            };
            const auto l = blend({0., 0.}, p1), m = blend(p1, p2), r = blend(p2, {span, 1.});
            const auto li = blend(l, m), ro = blend(m, r);
            const auto y = split.y;
            // Reject unrepresentable subcurves instead of silently reshaping
            // them through clamped time handles or a zero normalising span.
            if (l.du > cut || li.du > cut || ro.du < cut || r.du < cut ||
                !std::isfinite(y) || y == 0. || y == 1.) return false;
            auto& left = a.propCurves.try_emplace("volume", manduo::PropertyCurve{
                {}, {}, a.outHandle, a.inHandle}).first->second;
            auto& center = mid.propCurves["volume"];
            auto& end = b.propCurves["volume"];
            left.curve = center.curve = "custom";
            left.outHandle = {l.du, l.dv / y};
            center.inHandle = {li.du - cut, (li.dv - y) / y};
            center.outHandle = {ro.du - cut, (ro.dv - y) / (1. - y)};
            end.inHandle = {r.du - span, (r.dv - 1.) / (1. - y)};
        }
    }
    keys.insert(right, std::move(mid));
    return true;
}
