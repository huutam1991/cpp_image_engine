#include "FrameCorrectionEngine.hpp"
#include "BatchImageGenerator.hpp"
#include "ConsistencyEvaluator.hpp"
#include "OpticalFlowEngine.hpp"
#include "TemporalConsistencyEngine.hpp"
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>
namespace fs=std::filesystem;
using Json=nlohmann::json;
namespace {
cv::Mat load(fs::path p)
{
    if (!fs::exists(p) && p.extension().empty())
    {
        p += ".png";
    }

    cv::Mat image = cv::imread(p.string(), cv::IMREAD_COLOR);

    if (image.empty())
    {
        throw std::runtime_error(
            "Cannot read image: " + p.string()
        );
    }

    return image;
}
cv::Mat scaled(const cv::Mat& m,int edge) { if(std::max(m.cols,m.rows)<=edge) return m; cv::Mat out; double s=double(edge)/std::max(m.cols,m.rows); cv::resize(m,out,{},s,s,cv::INTER_AREA); return out; }
struct PairScore {double value=-1; bool valid=false;};
PairScore score(const fs::path& src,const fs::path& gen,const std::string& a,const std::string& b,int edge,double threshold) {
 auto sa=scaled(load(src/a),edge), sb=scaled(load(src/b),edge);
 auto ga=scaled(load(gen/a),edge), gb=scaled(load(gen/b),edge);
 if(sa.size()!=sb.size()||ga.size()!=gb.size()) return {};
 auto sm=OpticalFlowEngine::analyze(sa,sb);
 auto gm=OpticalFlowEngine::analyze(ga,gb);
 auto result=ConsistencyEvaluator::evaluate(sa,sb,ga,gb,sm,gm,threshold);
 return {result.score.value_or(-1),result.score.has_value() && std::isfinite(*result.score)};
}
void save_atomic(const fs::path& path,const cv::Mat& m) {
 auto temp=path.parent_path()/(path.stem().string()+".partial.png");
 if(!cv::imwrite(temp.string(),m)) throw std::runtime_error("PNG write failed");
 fs::rename(temp,path);
}
}
int FrameCorrectionEngine::run(const fs::path& source,const fs::path& original,const fs::path& corrected,
                               const std::string& selected,bool flux,int edge,double gain) {
 if(edge<160||edge>1280||!std::isfinite(gain)||gain<0||gain>100) throw std::invalid_argument("Invalid correction settings");
 if(!fs::is_directory(source)||!fs::is_directory(original)) throw std::runtime_error("Missing source or generated directory");
 if(fs::exists(corrected) && fs::equivalent(original,corrected)) throw std::runtime_error("Cannot overwrite original frames");
 auto reportPath=TemporalConsistencyEngine::report_directory(source,original)/"report.json";
 std::ifstream in(reportPath); if(!in) throw std::runtime_error("Run consistency analysis first");
 Json report=Json::parse(in); if(!report.value("complete",false)) throw std::runtime_error("Consistency report incomplete");
 std::map<std::string,std::vector<std::pair<std::string,std::string>>> neighbors;
 std::set<std::string> flagged;
 for(const auto& row:report.at("rows")) {
  auto index=row.at("previous_frame").get<std::size_t>();
  auto prev="frame_"+std::string(8,'0');
  auto digits=std::to_string(index); prev.replace(14-digits.size(),digits.size(),digits);
  std::string curr=row.at("name").get<std::string>();
  neighbors[prev].push_back({prev,curr}); neighbors[curr].push_back({prev,curr});
  if(row.value("status",std::string{})=="review") flagged.insert(curr);
 }
 if(selected!="all" && (!flagged.contains(selected))) throw std::invalid_argument("Selected frame is not marked Review");
 if(fs::exists(corrected) && fs::is_symlink(fs::symlink_status(corrected))) throw std::runtime_error("Symlink destination rejected");
 fs::create_directories(corrected);
 for(auto& item:fs::directory_iterator(original)) {
  if(item.is_symlink()) continue;
  auto name=item.path().filename().string();
  if(item.is_regular_file() && name.starts_with("frame_") && item.path().extension()==".png") {
   auto dest=corrected/name;
   if(!fs::exists(dest)) fs::copy_file(item.path(),dest);
  }
 }
 std::vector<std::string> targets;
 for(const auto& name:flagged) if(selected=="all"||selected==name) targets.push_back(name);
 Json results=Json::array(); std::size_t done=0;
 std::cout<<"Corrected 0/"<<targets.size()<<" frames\n";
 for(const auto& name:targets) {
  Json item={{"frame",name},{"status","unchanged"},{"method","none"}};
  // Re-evaluate this target from the immutable original on every retry.
  fs::copy_file(original/name,corrected/name,fs::copy_options::overwrite_existing);
  try {
   const auto& pairs=neighbors.at(name);
   auto evaluate=[&]() {
    double total=0; std::vector<double> values;
    for(const auto& [a,b]:pairs) { auto s=score(source,corrected,a,b,edge,report.value("threshold",80.0));
      if(!s.valid) return std::pair<double,std::vector<double>>{-1,{}};
      total+=s.value; values.push_back(s.value); }
    return std::pair<double,std::vector<double>>{total/values.size(),values};
   };
   auto [before,oldScores]=evaluate();
   item["before"]=before;
   if(before<0) {item["status"]="uncertain"; item["reason"]="insufficient motion support";}
   else {
    auto originalFrame=load(original/name);
    const auto destination=corrected/name;
    auto accept=[&](const cv::Mat& candidate,const std::string& method) {
     if(candidate.empty()||candidate.size()!=originalFrame.size()||candidate.type()!=originalFrame.type()) return false;
     save_atomic(destination,candidate);
     auto [after,newScores]=evaluate();
     bool ok=after>=before+gain;
     if(newScores.size()!=oldScores.size()) ok=false;
     else for(std::size_t i=0;i<oldScores.size();++i) if(newScores[i]<oldScores[i]-1.0) ok=false;
     if(!ok) {save_atomic(destination,originalFrame); return false;}
     item["after"]=after; item["status"]="accepted";item["method"]=method;
     return true;
    };
    bool accepted=false;
    // Use the previous frame's style, but the source video motion to warp it into the current time.
    auto it=std::find_if(pairs.begin(),pairs.end(),[&](const auto& p){return p.second==name;});
    if(it!=pairs.end()) {
     auto sa=load(source/it->first),sb=load(source/name),ga=load(corrected/it->first);
     if(sa.size()==sb.size() && ga.size()==sb.size()) {
      auto motion=OpticalFlowEngine::analyze(sa,sb);
      auto warped=OpticalFlowEngine::warp_previous(ga,motion);
      cv::Mat candidate; cv::addWeighted(warped,0.65,originalFrame,0.35,0,candidate);
      accepted=accept(candidate,"motion_compensation");
     }
    }
    if(!accepted && flux) {
     const auto temporary=corrected/(name+".flux.png");
     try {
      int rc=BatchImageGenerator::generate_single(source/name,temporary,
          BatchImageGenerator::default_prompt(),std::max(originalFrame.cols,originalFrame.rows),1);
      if(rc==0 && fs::exists(temporary)) accepted=accept(load(temporary),"flux_regeneration");
     } catch(const std::exception& e) {item["flux_error"]=e.what();}
     fs::remove(temporary);
    }
    if(!accepted) item["reason"]="No candidate passed both-neighbor quality gate";
   }
  } catch(const std::exception& e) {item["status"]="error";item["reason"]=e.what();}
  results.push_back(item); ++done;
  std::ofstream out(corrected/"correction_report.json.tmp"); out<<Json{{"source_project",source.filename().string()},
   {"original_project",original.filename().string()},{"results",results},{"processed",done},{"total",targets.size()}}.dump(2);
  out.close();fs::rename(corrected/"correction_report.json.tmp",corrected/"correction_report.json");
  std::cout<<"Corrected "<<done<<"/"<<targets.size()<<" frames\n";
 }
 return 0;
}
