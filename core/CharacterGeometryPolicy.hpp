#pragma once

#include <array>
#include <optional>
#include <vector>

struct GeometryPoint
{
    double x = 0, y = 0, confidence = 0;
};

struct GeometryPerson
{
    double x1 = 0, y1 = 0, x2 = 0, y2 = 0, score = 0;
    std::array<GeometryPoint, 17> points{};
};

struct GeometryObservation
{
    double log_scale = 0;
    double offset_x = 0, offset_y = 0; // Relative to source person box size.
    double center_x = 0, center_y = 0; // Generated common visible joint centroid.
    double normalizer = 0;
};

struct GeometryTransform
{
    double scale = 1, dx = 0, dy = 0, cx = 0, cy = 0;
};

struct GeometrySettings
{
    double confidence = 0.65;
    double min_change = 0.04;
    double max_scale_change = 0.15;
    int window = 4;
    bool silhouette = true;
};

// Pure numeric tracking/normalization; no image or model dependencies.
class CharacterGeometryPolicy
{
public:
    static void validate(const GeometrySettings& settings);
    // Mutual unambiguous assignment; -1 is intentionally unmatched.
    static std::vector<int> match(const std::vector<GeometryPerson>& a,
        const std::vector<GeometryPerson>& b, double confidence);
    static std::optional<GeometryObservation> measure(const GeometryPerson& original,
        const GeometryPerson& illustrated, double confidence);
    static std::optional<GeometryObservation> reference(const std::vector<GeometryObservation>& samples);
    static std::optional<GeometryTransform> correction(const GeometryObservation& current,
        const GeometryObservation& reference, const GeometrySettings& settings);
    static double error(const GeometryObservation& observation, const GeometryObservation& reference);
};
