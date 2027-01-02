#include "CharacterGeometryWarp.hpp"

#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace
{
cv::Rect box(const GeometryPerson& p, cv::Size size, int margin=0)
{
    const int x=static_cast<int>(std::floor(p.x1))-margin;
    const int y=static_cast<int>(std::floor(p.y1))-margin;
    const int right=static_cast<int>(std::ceil(p.x2))+margin;
    const int bottom=static_cast<int>(std::ceil(p.y2))+margin;
    return cv::Rect(x,y,std::max(0,right-x),std::max(0,bottom-y)) & cv::Rect(0,0,size.width,size.height);
}

cv::Mat dilate(const cv::Mat& mask, int radius)
{
    cv::Mat result;
    cv::dilate(mask,result,cv::getStructuringElement(cv::MORPH_ELLIPSE,cv::Size(radius*2+1,radius*2+1)));
    return result;
}

cv::Mat erode(const cv::Mat& mask, int radius)
{
    cv::Mat result;
    cv::erode(mask,result,cv::getStructuringElement(cv::MORPH_ELLIPSE,cv::Size(radius*2+1,radius*2+1)),
        cv::Point(-1,-1),1,cv::BORDER_CONSTANT,cv::Scalar(0));
    return result;
}

cv::Mat full_mask(const cv::Mat& mask, cv::Size size)
{
    cv::Mat result;
    cv::resize(mask,result,size,0,0,cv::INTER_NEAREST);
    return result;
}

cv::Mat difference_mask(const cv::Mat& a, const cv::Mat& b)
{
    cv::Mat diff,gray;
    cv::absdiff(a,b,diff);
    std::vector<cv::Mat> channels;
    cv::split(diff,channels);
    cv::bitwise_or(channels[0],channels[1],gray);
    cv::bitwise_or(gray,channels[2],gray);
    cv::compare(gray,cv::Scalar(0),gray,cv::CMP_GT);
    return gray;
}

double mean_error(const cv::Mat& a, const cv::Mat& b, const cv::Mat& mask)
{
    cv::Mat diff;
    cv::absdiff(a,b,diff);
    const auto value=cv::mean(diff,mask);
    return (value[0]+value[1]+value[2])/3.0;
}

cv::Mat others_mask(cv::Size size,const std::vector<GeometryPerson>& a,
    const std::vector<GeometryPerson>& b)
{
    cv::Mat result=cv::Mat::zeros(size,CV_8UC1);
    for (const auto* group : {&a,&b})
    {
        for (const auto& p:*group)
        {
            const auto r=box(p,size,4);
            if (r.area())
            {
                result(r).setTo(255);
            }
        }
    }
    return result;
}

cv::Mat affine(const GeometryTransform& t,double sx=1,double sy=1)
{
    return (cv::Mat_<double>(2,3) << t.scale,0.0,(t.cx*(1-t.scale)+t.dx)*sx,
        0.0,t.scale,(t.cy*(1-t.scale)+t.dy)*sy);
}

cv::Mat component(const cv::Mat& mask, const GeometryPerson& p)
{
    cv::Mat labels,stats,centers;
    const int n=cv::connectedComponentsWithStats(mask,labels,stats,centers,8,CV_32S);
    const auto r=box(p,mask.size(),6);
    if (!r.area())
    {
        return {};
    }
    int best=0,area=0;
    for (int i=1;i<n;++i)
    {
        const cv::Rect bound(stats.at<int>(i,cv::CC_STAT_LEFT),stats.at<int>(i,cv::CC_STAT_TOP),
            stats.at<int>(i,cv::CC_STAT_WIDTH),stats.at<int>(i,cv::CC_STAT_HEIGHT));
        const int total=stats.at<int>(i,cv::CC_STAT_AREA);
        // Require a whole, isolated component, not a clipped cut-out of a
        // merged group of people. A contact with the image border is unsafe.
        if ((bound & r)!=bound || bound.x<2 || bound.y<2 ||
            bound.br().x>mask.cols-2 || bound.br().y>mask.rows-2 || total<80)
        {
            continue;
        }
        if (total>area)
        {
            area=total; best=i;
        }
    }
    return best ? cv::Mat(labels==best) : cv::Mat{};
}

bool intersects(const cv::Mat& a,const cv::Mat& b)
{
    cv::Mat overlap;
    cv::bitwise_and(a,b,overlap);
    return cv::countNonZero(overlap)>0;
}

const GeometryDonor* clean_plate(const cv::Mat& source,const cv::Mat& cartoon,
    const cv::Mat& source_mask,const cv::Mat& cartoon_mask,const cv::Mat& vacated,
    const std::vector<GeometryDonor>& donors)
{
    if (!cv::countNonZero(vacated))
    {
        return nullptr;
    }
    // The source must confirm these pixels are actually background in the
    // current frame; never erase the real arm/face to obtain a smaller figure.
    if (intersects(vacated,dilate(source_mask,2)))
    {
        return nullptr;
    }
    for (const auto& donor:donors)
    {
        if (intersects(vacated,dilate(donor.source_mask,3)) ||
            intersects(vacated,dilate(donor.cartoon_mask,3)))
        {
            continue;
        }
        if (mean_error(source,donor.source,vacated)>6.0)
        {
            continue;
        }
        auto ring=dilate(vacated,8);
        ring.setTo(0,dilate(source_mask,2));
        ring.setTo(0,dilate(cartoon_mask,2));
        ring.setTo(0,dilate(donor.source_mask,2));
        ring.setTo(0,dilate(donor.cartoon_mask,2));
        if (cv::countNonZero(ring)<24 || mean_error(source,donor.source,ring)>5.0 ||
            mean_error(cartoon,donor.cartoon,ring)>7.0)
        {
            continue;
        }
        // Same-coordinate plate is allowed only for verified static
        // background. Reject unregistered camera motion and occlusion.
        return &donor;
    }
    return nullptr;
}

GeometryWarpResult interior(const cv::Mat& artwork,const cv::Mat& allowed,
    const GeometryTransform& t)
{
    const auto support=full_mask(erode(allowed,1),artwork.size());
    if (cv::countNonZero(support)<100)
    {
        return {{},{},"","insufficient isolated foreground"};
    }
    const double sx=static_cast<double>(artwork.cols)/allowed.cols;
    const double sy=static_cast<double>(artwork.rows)/allowed.rows;
    cv::Mat distance;
    cv::distanceTransform(support,distance,cv::DIST_L2,3);
    cv::Mat map(artwork.size(),CV_32FC2);
    for (int y=0;y<artwork.rows;++y)
    {
        for (int x=0;x<artwork.cols;++x)
        {
            const float d=distance.at<float>(y,x);
            double dx=0,dy=0;
            if (d>2)
            {
                dx=(t.cx+(x/sx-t.cx-t.dx)/t.scale)*sx-x;
                dy=(t.cy+(y/sy-t.cy-t.dy)/t.scale)*sy-y;
                // Taper to identity at the semantic contour. The inverse
                // displacement never approaches the foreground boundary.
                const double length=std::hypot(dx,dy);
                const double weight=std::min({1.0,(d-2)*0.33/std::max(1e-6,length),
                    (d-2)/std::max(4.0,4.0*std::max(sx,sy))});
                dx*=weight; dy*=weight;
            }
            map.at<cv::Vec2f>(y,x)=cv::Vec2f(static_cast<float>(x+dx),static_cast<float>(y+dy));
        }
    }
    cv::Mat warped;
    cv::remap(artwork,warped,map,cv::Mat(),cv::INTER_LINEAR,cv::BORDER_REPLICATE);
    cv::Mat result=artwork.clone();
    warped.copyTo(result,support);
    auto changed=difference_mask(artwork,result);
    if (cv::countNonZero(changed)<16)
    {
        return {{},{},"","no meaningful foreground change"};
    }
    return {result,changed,"interior","fixed contour; no background replacement"};
}
}

GeometryWarpResult CharacterGeometryWarp::apply(const cv::Mat& artwork,const cv::Mat& source,
    const cv::Mat& cartoon,const cv::Mat& source_mask,const cv::Mat& cartoon_mask,
    const GeometryPerson& original,const GeometryPerson& illustrated,
    const std::vector<GeometryPerson>& original_others,
    const std::vector<GeometryPerson>& illustrated_others,
    const GeometryTransform& t,bool silhouette,const std::vector<GeometryDonor>& donors)
{
    if (artwork.empty() || artwork.type()!=CV_8UC3 || source.type()!=CV_8UC3 ||
        cartoon.type()!=CV_8UC3 || source.size()!=cartoon.size() ||
        source_mask.type()!=CV_8UC1 || cartoon_mask.type()!=CV_8UC1 ||
        source_mask.size()!=source.size() || cartoon_mask.size()!=source.size() ||
        !std::isfinite(t.scale) || t.scale<0.75 || t.scale>1.25 ||
        !std::isfinite(t.dx) || !std::isfinite(t.dy) || !std::isfinite(t.cx) || !std::isfinite(t.cy))
    {
        throw std::invalid_argument("Invalid geometry warp input.");
    }
    const auto size=source.size();
    const auto protected_people=others_mask(size,original_others,illustrated_others);
    const auto source_guard=dilate(source_mask,5);
    const auto allowed_box=box(illustrated,size,1) & box(original,size,8);
    cv::Mat allowed=cv::Mat::zeros(size,CV_8UC1);
    if (allowed_box.area())
    {
        cartoon_mask(allowed_box).copyTo(allowed(allowed_box));
    }
    cv::bitwise_and(allowed,source_guard,allowed);
    allowed.setTo(0,protected_people);

    if (silhouette)
    {
        const auto person=component(cartoon_mask,illustrated);
        const int cx=cvRound(t.cx),cy=cvRound(t.cy);
        if (!person.empty() && cx>=0 && cy>=0 && cx<size.width && cy<size.height &&
            person.at<unsigned char>(cy,cx) && !intersects(dilate(person,2),protected_people))
        {
            cv::Mat target;
            cv::warpAffine(person,target,affine(t),size,cv::INTER_NEAREST,cv::BORDER_CONSTANT,cv::Scalar(0));
            cv::Mat vacated,added;
            cv::bitwise_not(target,vacated);
            cv::bitwise_and(vacated,person,vacated);
            cv::bitwise_not(person,added);
            cv::bitwise_and(added,target,added);
            cv::Mat outside;
            cv::bitwise_not(source_guard,outside);
            cv::Mat other_fg=cartoon_mask.clone();
            other_fg.setTo(0,person);
            const double expected=cv::countNonZero(person)*t.scale*t.scale;
            const bool bounded=expected>0 && std::abs(cv::countNonZero(target)/expected-1)<0.08 &&
                !intersects(target,protected_people) && !intersects(added,outside) &&
                !intersects(added,dilate(other_fg,2));
            const auto* donor=bounded ? clean_plate(source,cartoon,source_mask,cartoon_mask,dilate(vacated,1),donors) : nullptr;
            if (bounded && (!cv::countNonZero(vacated) || donor))
            {
                const double sx=static_cast<double>(artwork.cols)/size.width;
                const double sy=static_cast<double>(artwork.rows)/size.height;
                const auto original_full=full_mask(person,artwork.size());
                const auto transform=affine(t,sx,sy);
                cv::Mat target_full,warped;
                cv::warpAffine(original_full,target_full,transform,artwork.size(),cv::INTER_NEAREST,
                    cv::BORDER_CONSTANT,cv::Scalar(0));
                cv::Mat hole;
                cv::bitwise_not(target_full,hole);
                cv::bitwise_and(hole,original_full,hole);
                // Check full-res rounding. A pixel hole must have a validated
                // plate, even if the low-res mask did not report one.
                if ((!cv::countNonZero(hole) || donor) && !intersects(target_full,full_mask(protected_people,artwork.size())))
                {
                    // Require the fine-grid footprint to remain within the
                    // analysis-grid safety envelope, including newly revealed pixels.
                    cv::Mat full_envelope;
                    cv::bitwise_or(person,target,full_envelope);
                    full_envelope=full_mask(dilate(full_envelope,1),artwork.size());
                    cv::Mat outside_full;
                    cv::bitwise_not(full_envelope,outside_full);
                    cv::Mat unsafe_hole;
                    cv::bitwise_not(full_mask(dilate(vacated,1),artwork.size()),unsafe_hole);
                    if (!intersects(target_full,outside_full) && !intersects(hole,unsafe_hole))
                    {
                        // Sample only the selected sprite, not its old
                        // background. Normalize interpolation by coverage
                        // to avoid pulling backdrop colors into the contour.
                        cv::Mat alpha, warped_alpha, sprite, weighted, warped_weighted;
                        original_full.convertTo(alpha,CV_32FC1,1.0/255.0);
                        artwork.convertTo(sprite,CV_32FC3);
                        std::vector<cv::Mat> alpha_channels(3,alpha);
                        cv::Mat alpha3;
                        cv::merge(alpha_channels,alpha3);
                        cv::multiply(sprite,alpha3,weighted);
                        cv::warpAffine(alpha,warped_alpha,transform,artwork.size(),cv::INTER_LINEAR,
                            cv::BORDER_CONSTANT,cv::Scalar(0));
                        cv::warpAffine(weighted,warped_weighted,transform,artwork.size(),cv::INTER_LINEAR,
                            cv::BORDER_CONSTANT,cv::Scalar(0));
                        warped=cv::Mat::zeros(artwork.size(),CV_8UC3);
                        for (int y=0;y<warped.rows;++y)
                        {
                            for (int x=0;x<warped.cols;++x)
                            {
                                if (!target_full.at<unsigned char>(y,x))
                                {
                                    continue;
                                }
                                const auto coverage=warped_alpha.at<float>(y,x);
                                const auto color=warped_weighted.at<cv::Vec3f>(y,x);
                                for (int channel=0;channel<3;++channel)
                                {
                                    warped.at<cv::Vec3b>(y,x)[channel]=cv::saturate_cast<unsigned char>(
                                        color[channel]/std::max(coverage,0.001f));
                                }
                            }
                        }
                        cv::Mat result=artwork.clone();
                        if (donor)
                        {
                            donor->full_cartoon.copyTo(result,hole);
                        }
                        warped.copyTo(result,target_full);
                        auto changed=difference_mask(artwork,result);
                        if (cv::countNonZero(changed)>=16)
                        {
                            return {result,changed,"silhouette",donor?"verified nearby background plate":"no revealed background"};
                        }
                    }
                }
            }
        }
    }
    return interior(artwork,allowed,t);
}
