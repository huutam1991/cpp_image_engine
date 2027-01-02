#pragma once

#include "CharacterGeometryPolicy.hpp"

#include <opencv2/core.hpp>
#include <string>
#include <vector>

// Analysis masks and pose coordinates use the same grid. Source/donor
// photos are validation guides only; never copy their pixels to artwork.
struct GeometryDonor
{
    cv::Mat source, cartoon, source_mask, cartoon_mask, full_cartoon;
};

struct GeometryWarpResult
{
    cv::Mat image;
    cv::Mat changed; // Full-resolution binary support of actual pixel differences.
    std::string method;
    std::string reason;
};

class CharacterGeometryWarp
{
public:
    static GeometryWarpResult apply(const cv::Mat& artwork, const cv::Mat& source,
        const cv::Mat& cartoon, const cv::Mat& source_mask, const cv::Mat& cartoon_mask,
        const GeometryPerson& original, const GeometryPerson& illustrated,
        const std::vector<GeometryPerson>& original_others,
        const std::vector<GeometryPerson>& illustrated_others,
        const GeometryTransform& transform, bool silhouette,
        const std::vector<GeometryDonor>& donors);
};
