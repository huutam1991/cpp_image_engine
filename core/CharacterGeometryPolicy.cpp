#include "CharacterGeometryPolicy.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace
{
double width(const GeometryPerson& p) { return p.x2 - p.x1; }
double height(const GeometryPerson& p) { return p.y2 - p.y1; }
double span(const GeometryPerson& p) { return std::max(width(p), height(p)); }
double center_x(const GeometryPerson& p) { return (p.x1 + p.x2) / 2; }
double center_y(const GeometryPerson& p) { return (p.y1 + p.y2) / 2; }

double median(std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    return n % 2 ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) / 2;
}

bool valid(const GeometryPerson& p, double confidence)
{
    return std::isfinite(p.score) && p.score >= confidence &&
        std::isfinite(p.x1) && std::isfinite(p.y1) && std::isfinite(p.x2) && std::isfinite(p.y2) &&
        width(p) >= 10 && height(p) >= 10;
}

bool joint(const GeometryPerson& p, int i)
{
    const auto& k = p.points[i];
    const double margin = span(p) * 0.15;
    return std::isfinite(k.x) && std::isfinite(k.y) && std::isfinite(k.confidence) &&
        k.confidence >= 1.0 && k.x >= p.x1 - margin && k.x <= p.x2 + margin &&
        k.y >= p.y1 - margin && k.y <= p.y2 + margin;
}

double cost(const GeometryPerson& a, const GeometryPerson& b, double confidence)
{
    if (!valid(a, confidence) || !valid(b, confidence))
    {
        return 10;
    }
    const double overlap = std::max(0.0, std::min(a.x2, b.x2) - std::max(a.x1, b.x1)) *
        std::max(0.0, std::min(a.y2, b.y2) - std::max(a.y1, b.y1));
    const double iou = overlap / (width(a) * height(a) + width(b) * height(b) - overlap);
    const double distance = std::hypot(center_x(a) - center_x(b), center_y(a) - center_y(b)) /
        std::max(span(a), span(b));
    if (iou < 0.16 || distance > 0.38 || std::abs(std::log(span(b) / span(a))) > 0.65)
    {
        return 10;
    }
    return 1.0 - iou + distance;
}

std::vector<int> nearest(const std::vector<GeometryPerson>& a,
    const std::vector<GeometryPerson>& b, double confidence)
{
    std::vector<int> result(a.size(), -1);
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        double best = 10, second = 10;
        int index = -1;
        for (std::size_t j = 0; j < b.size(); ++j)
        {
            const double value = cost(a[i], b[j], confidence);
            if (value < best)
            {
                second = best;
                best = value;
                index = static_cast<int>(j);
            }
            else if (value < second)
            {
                second = value;
            }
        }
        if (index >= 0 && best < 1.03 && second - best >= 0.14)
        {
            result[i] = index;
        }
    }
    return result;
}
}

void CharacterGeometryPolicy::validate(const GeometrySettings& s)
{
    if (!std::isfinite(s.confidence) || s.confidence < 0.45 || s.confidence > 0.95 ||
        !std::isfinite(s.min_change) || s.min_change < 0.015 || s.min_change > 0.20 ||
        !std::isfinite(s.max_scale_change) || s.max_scale_change < 0.03 || s.max_scale_change > 0.25 ||
        s.window < 2 || s.window > 12)
    {
        throw std::invalid_argument("Invalid character geometry settings.");
    }
}

std::vector<int> CharacterGeometryPolicy::match(const std::vector<GeometryPerson>& a,
    const std::vector<GeometryPerson>& b, double confidence)
{
    auto forward = nearest(a, b, confidence);
    const auto backward = nearest(b, a, confidence);
    for (std::size_t i = 0; i < forward.size(); ++i)
    {
        if (forward[i] >= 0 && backward[forward[i]] != static_cast<int>(i))
        {
            forward[i] = -1;
        }
    }
    return forward;
}

std::optional<GeometryObservation> CharacterGeometryPolicy::measure(const GeometryPerson& a,
    const GeometryPerson& b, double confidence)
{
    if (!valid(a, confidence) || !valid(b, confidence))
    {
        return {};
    }
    // Stable face, shoulders, and torso links. Do not interpret articulated
    // elbow/wrist/knee changes as scale jitter.
    constexpr int pairs[][2] = {{0,1},{0,2},{0,3},{0,4},{1,2},{3,4},{1,3},{2,4},
        {5,6},{5,11},{6,12},{11,12},{0,5},{0,6}};
    std::vector<double> logs;
    std::array<bool,17> used{};
    for (const auto& pair : pairs)
    {
        const int i = pair[0], j = pair[1];
        if (!joint(a,i) || !joint(a,j) || !joint(b,i) || !joint(b,j))
        {
            continue;
        }
        const double da = std::hypot(a.points[i].x-a.points[j].x, a.points[i].y-a.points[j].y);
        const double db = std::hypot(b.points[i].x-b.points[j].x, b.points[i].y-b.points[j].y);
        if (da >= 5 && db >= 4)
        {
            logs.push_back(std::log(db / da));
            used[i] = used[j] = true;
        }
    }
    if (logs.size() < 3)
    {
        return {};
    }
    const double scale = median(logs);
    std::vector<double> deviations;
    for (double v : logs)
    {
        deviations.push_back(std::abs(v - scale));
    }
    if (std::abs(scale) > 0.65 || median(deviations) > 0.19)
    {
        return {};
    }
    double ax=0, ay=0, bx=0, by=0;
    int n=0;
    for (int i=0;i<17;++i)
    {
        if (used[i])
        {
            ax+=a.points[i].x; ay+=a.points[i].y;
            bx+=b.points[i].x; by+=b.points[i].y;
            ++n;
        }
    }
    if (n < 3)
    {
        return {};
    }
    const double normalizer = std::max(12.0, span(a));
    return GeometryObservation{scale,(bx-ax)/n/normalizer,(by-ay)/n/normalizer,
        bx/n,by/n,normalizer};
}

std::optional<GeometryObservation> CharacterGeometryPolicy::reference(
    const std::vector<GeometryObservation>& samples)
{
    if (samples.size() < 3)
    {
        return {};
    }
    std::vector<double> scales,xs,ys;
    for (const auto& v : samples)
    {
        scales.push_back(v.log_scale); xs.push_back(v.offset_x); ys.push_back(v.offset_y);
    }
    return GeometryObservation{median(scales),median(xs),median(ys),0,0,0};
}

double CharacterGeometryPolicy::error(const GeometryObservation& a, const GeometryObservation& b)
{
    return std::abs(a.log_scale-b.log_scale) +
        std::hypot(a.offset_x-b.offset_x,a.offset_y-b.offset_y);
}

std::optional<GeometryTransform> CharacterGeometryPolicy::correction(const GeometryObservation& c,
    const GeometryObservation& ref, const GeometrySettings& s)
{
    const double ds = ref.log_scale-c.log_scale;
    const double dx = ref.offset_x-c.offset_x, dy = ref.offset_y-c.offset_y;
    if (std::abs(ds) < s.min_change && std::hypot(dx,dy) < s.min_change * 0.5)
    {
        return {};
    }
    // Limit changes rather than overshoot. Large or ambiguous mismatches
    // are inspected instead of applying a violent warp.
    if (std::abs(ds) > 0.40 || std::hypot(dx,dy) > 0.25)
    {
        return {};
    }
    const double scale = std::clamp(std::exp(ds),1-s.max_scale_change,1+s.max_scale_change);
    const double max_shift = std::min(12.0,c.normalizer * 0.08);
    const double tx = dx*c.normalizer, ty = dy*c.normalizer;
    const double fraction = std::min(1.0,max_shift/std::max(1e-9,std::hypot(tx,ty)));
    return GeometryTransform{scale,tx*fraction,ty*fraction,c.center_x,c.center_y};
}
