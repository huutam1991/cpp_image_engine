#include "CharacterGeometryPolicy.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

GeometryPerson person(double cx,double cy,double scale=1)
{
    GeometryPerson p{cx-35*scale,cy-45*scale,cx+35*scale,cy+70*scale,0.95,{}};
    const double coords[][2]={{0,-20},{-8,-25},{8,-25},{-15,-21},{15,-21},
        {-25,5},{25,5},{-30,25},{30,25},{-35,35},{35,35},{-20,48},{20,48},
        {-20,60},{20,60},{-20,68},{20,68}};
    for (int i=0;i<17;++i)
    {
        p.points[i]={cx+coords[i][0]*scale,cy+coords[i][1]*scale,8};
    }
    return p;
}

int main()
{
    GeometrySettings settings;
    const auto original=person(100,100);
    const auto steady=CharacterGeometryPolicy::measure(original,person(102,100),settings.confidence).value();
    const auto large=CharacterGeometryPolicy::measure(original,person(104,100,1.2),settings.confidence).value();
    assert(std::abs(std::exp(large.log_scale)-1.2)<1e-8);
    const auto ref=CharacterGeometryPolicy::reference({steady,steady,steady,large}).value();
    assert(std::abs(ref.log_scale)<1e-8);
    const auto transform=CharacterGeometryPolicy::correction(large,ref,settings).value();
    assert(std::abs(transform.scale-0.85)<1e-8); // bounded
    assert(!CharacterGeometryPolicy::correction(steady,ref,settings));
    const auto true_zoom=CharacterGeometryPolicy::measure(person(120,90,1.2),person(122.4,90,1.2),settings.confidence).value();
    assert(!CharacterGeometryPolicy::correction(true_zoom,ref,settings));
    auto uncertain=original;
    for (auto& point:uncertain.points)
    {
        point.confidence=0;
    }
    assert(!CharacterGeometryPolicy::measure(original,uncertain,settings.confidence));
    assert(!CharacterGeometryPolicy::reference({steady,steady}));
    const auto tracks=CharacterGeometryPolicy::match({person(100,100),person(250,100)},
        {person(252,103),person(103,101)},settings.confidence);
    assert(tracks[0]==1 && tracks[1]==0);
    const auto ambiguous=CharacterGeometryPolicy::match({original},{person(99,100),person(101,100)},settings.confidence);
    assert(ambiguous[0]==-1);
    std::cout<<"PASS: source-relative scale, true zoom, bounded correction, ambiguous tracks, uncertain joints\n";
}
