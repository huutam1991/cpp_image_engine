#include "MotionStabilizationEngine.hpp"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/video/tracking.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <vector>
namespace fs=std::filesystem;
namespace {
struct Shift {double x=0,y=0;};
cv::Mat read(const fs::path& p){auto m=cv::imread(p.string(),cv::IMREAD_COLOR);if(m.empty())throw std::runtime_error("Cannot read "+p.string());return m;}
cv::Mat gray(const cv::Mat& src,int edge){cv::Mat g;cv::cvtColor(src,g,cv::COLOR_BGR2GRAY);double s=std::min(1.,double(edge)/std::max(src.cols,src.rows));if(s<1)cv::resize(g,g,{},s,s,cv::INTER_AREA);return g;}
double median(std::vector<float>& v){if(v.empty())return 0;auto k=v.begin()+v.size()/2;std::nth_element(v.begin(),k,v.end());return *k;}
Shift motion(const cv::Mat& a,const cv::Mat& b,int fullwidth){
 cv::Mat flow;cv::calcOpticalFlowFarneback(a,b,flow,0.5,3,21,3,5,1.2,0);
 std::vector<float> xs,ys;xs.reserve(flow.total()/16);ys.reserve(flow.total()/16);
 for(int y=8;y<flow.rows-8;y+=4)for(int x=8;x<flow.cols-8;x+=4){auto p=flow.at<cv::Vec2f>(y,x);if(std::isfinite(p[0])&&std::isfinite(p[1])&&std::hypot(p[0],p[1])<flow.cols*.15){xs.push_back(p[0]);ys.push_back(p[1]);}}
 double scale=double(fullwidth)/a.cols;return {median(xs)*scale,median(ys)*scale};
}
void save(const fs::path& p,const cv::Mat& m){auto temp=p.parent_path()/(p.stem().string()+".partial.png");if(!cv::imwrite(temp.string(),m))throw std::runtime_error("Cannot write "+temp.string());fs::rename(temp,p);}
}
int MotionStabilizationEngine::run(const fs::path& input,const fs::path& output,int edge,int radius,double strength){
 if(edge<160||edge>1280||radius<1||radius>30||!std::isfinite(strength)||strength<0||strength>1)throw std::invalid_argument("Invalid stabilization parameters");
 if(!fs::is_directory(input))throw std::invalid_argument("Input directory missing");
 if(fs::absolute(input).lexically_normal()==fs::absolute(output).lexically_normal())throw std::invalid_argument("Output must differ from input");
 std::vector<fs::path> names;for(auto& e:fs::directory_iterator(input))if(e.is_regular_file()&&e.path().extension()==".png"&&e.path().filename().string().starts_with("frame_"))names.push_back(e.path().filename());
 std::sort(names.begin(),names.end());if(names.empty())throw std::runtime_error("No frames found");
 fs::create_directories(output);const auto first=read(input/names.front());
 const auto width=first.cols,height=first.rows;
 std::vector<Shift> delta(names.size()),trajectory(names.size()),smoothed(names.size()),correction(names.size());
 std::vector<bool> cuts(names.size(),false);cv::Mat prev=gray(first,edge);
 for(size_t i=1;i<names.size();++i){auto img=read(input/names[i]);if(img.size()!=first.size())throw std::runtime_error("Frame dimensions differ: "+names[i].string());auto curr=gray(img,edge);
  cv::Mat diff;cv::absdiff(prev,curr,diff);double change=cv::mean(diff)[0];
  if(change>48){cuts[i]=true;delta[i]={};}else{delta[i]=motion(prev,curr,width);if(std::hypot(delta[i].x,delta[i].y)>std::max(width,height)*.08){cuts[i]=true;delta[i]={};}}
  trajectory[i]=cuts[i]?Shift{}:Shift{trajectory[i-1].x+delta[i].x,trajectory[i-1].y+delta[i].y};prev=curr;
 }
 // Smooth each shot independently. This removes global jitter without warping actors independently.
 size_t start=0;double before=0,after=0;int transitions=0;
 for(size_t i=0;i<=names.size();++i)if(i==names.size()||(i>0&&cuts[i])){
  size_t end=i;
  for(size_t j=start;j<end;++j){double sx=0,sy=0,w=0;for(size_t k=(j>size_t(radius)?j-radius:start);k<std::min(end,j+radius+1);++k){if(k<start)continue;double d=double(k)-j;double weight=std::exp(-.5*d*d/(std::max(1.,radius/2.0)*std::max(1.,radius/2.0)));sx+=weight*trajectory[k].x;sy+=weight*trajectory[k].y;w+=weight;}smoothed[j]={sx/w,sy/w};correction[j]={strength*(smoothed[j].x-trajectory[j].x),strength*(smoothed[j].y-trajectory[j].y)};}
  start=i;
 }
 for(size_t i=1;i<names.size();++i)if(!cuts[i]){before+=std::hypot(delta[i].x,delta[i].y);after+=std::hypot(delta[i].x+correction[i].x-correction[i-1].x,delta[i].y+correction[i].y-correction[i-1].y);++transitions;}
 nlohmann::json rows=nlohmann::json::array();
 for(size_t i=0;i<names.size();++i){auto img=read(input/names[i]);cv::Mat result;
  // Reflect borders rather than crop. Global shift correction cannot fix object morphing.
  cv::Mat affine=(cv::Mat_<double>(2,3)<<1,0,correction[i].x,0,1,correction[i].y);
  cv::warpAffine(img,result,affine,img.size(),cv::INTER_LINEAR,cv::BORDER_REFLECT_101);
  save(output/names[i],result);
  rows.push_back({{"frame",names[i].string()},{"scene_cut",cuts[i]},{"raw_dx",delta[i].x},{"raw_dy",delta[i].y},{"correction_dx",correction[i].x},{"correction_dy",correction[i].y}});
  std::cout<<"Stabilized "<<i+1<<"/"<<names.size()<<" frames\n";
 }
 nlohmann::json report={{"mode","global_translation_optical_flow"},{"frames",names.size()},{"analysis_edge",edge},{"radius",radius},{"strength",strength},{"mean_motion_before",transitions?before/transitions:0},{"mean_motion_after",transitions?after/transitions:0},{"note","Mean motion is not a jitter score; legitimate camera motion may be reduced. Scene cuts are reset. Object shape/identity cannot be repaired."},{"rows",rows}};
 std::ofstream out(output/"stabilization_report.json");out<<std::setw(2)<<report<<'\n';if(!out)throw std::runtime_error("Cannot write stabilization report");return 0;
}
