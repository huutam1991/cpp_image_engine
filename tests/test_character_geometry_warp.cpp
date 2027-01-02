#include "CharacterGeometryWarp.hpp"

#include <opencv2/imgproc.hpp>
#include <cassert>
#include <iostream>

int main()
{
    const cv::Size size(160,100);
    cv::Mat source(size,CV_8UC3,cv::Scalar(120,120,120));
    cv::Mat artwork(size,CV_8UC3,cv::Scalar(180,190,210));
    cv::Mat mask=cv::Mat::zeros(size,CV_8UC1);
    cv::circle(mask,cv::Point(80,50),25,cv::Scalar(255),-1);
    artwork.setTo(cv::Scalar(15,20,210),mask);
    cv::circle(artwork,cv::Point(72,45),4,cv::Scalar(5,5,5),-1);
    cv::Mat source_mask=cv::Mat::zeros(size,CV_8UC1);
    cv::circle(source_mask,cv::Point(80,50),29,cv::Scalar(255),-1);
    GeometryPerson p{50,20,110,80,.95,{}};
    const auto expand=CharacterGeometryWarp::apply(artwork,source,artwork,source_mask,mask,
        p,p,{}, {},GeometryTransform{1.12,0,0,80,50},true,{});
    assert(!expand.image.empty() && expand.method=="silhouette");
    cv::Mat outside;
    cv::bitwise_not(source_mask,outside);
    assert(cv::norm(expand.image,artwork,cv::NORM_INF,outside)==0);
    // Shrinking cannot reveal background unless a validated plate exists.
    const auto shrink=CharacterGeometryWarp::apply(artwork,source,artwork,source_mask,mask,
        p,p,{}, {},GeometryTransform{0.9,0,0,80,50},true,{});
    assert(!shrink.image.empty() && shrink.method=="interior");
    cv::bitwise_not(mask,outside);
    assert(cv::norm(shrink.image,artwork,cv::NORM_INF,outside)==0);
    // An overlapping nearby person is never modified by the local warp.
    GeometryPerson other{65,30,95,70,.95,{}};
    const auto protected_result=CharacterGeometryWarp::apply(artwork,source,artwork,source_mask,mask,
        p,p,{other},{other},GeometryTransform{1.1,0,0,80,50},true,{});
    if (!protected_result.image.empty())
    {
        assert(cv::norm(protected_result.image(cv::Rect(65,30,30,40)),artwork(cv::Rect(65,30,30,40)),cv::NORM_INF)==0);
    }
    std::cout<<"PASS: foreground expansion, no invented background on shrink, protected overlap\n";
}
