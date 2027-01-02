#include "GenerationWorkSettings.hpp"
#include "CharacterGeometryEngine.hpp"
#include "CharacterGeometryWarp.hpp"
#include "ForegroundBackgroundEngine.hpp"
#include "OpticalFlowEngine.hpp"
#include "PoseWorker.hpp"
#include "SceneDetector.hpp"
#include "TemporalConsistencyEngine.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <stdexcept>

namespace fs=std::filesystem;
using Json=nlohmann::json;

namespace
{
void no_link(const fs::path& p)
{
    if (fs::is_symlink(fs::symlink_status(p)))
    {
        throw std::invalid_argument("Symbolic links are not supported: "+p.string());
    }
}

bool regular(const fs::path& p)
{
    no_link(p);
    return fs::is_regular_file(p);
}

cv::Mat load(const fs::path& p)
{
    if (!regular(p))
    {
        throw std::runtime_error("Missing frame: "+p.string());
    }
    auto result=cv::imread(p.string(),cv::IMREAD_COLOR);
    if (result.empty())
    {
        throw std::runtime_error("Cannot decode: "+p.string());
    }
    return result;
}

cv::Mat resized(const cv::Mat& image,cv::Size size)
{
    cv::Mat result;
    cv::resize(image,result,size,0,0,cv::INTER_AREA);
    return result;
}

void write_report(const fs::path& path,const Json& report)
{
    no_link(path.parent_path());
    const auto temp=path.parent_path()/"report.tmp";
    no_link(temp); no_link(path);
    std::ofstream file(temp,std::ios::trunc);
    file<<report.dump()<<'\n';
    file.close();
    if (!file)
    {
        throw std::runtime_error("Cannot write geometry report.");
    }
    fs::rename(temp,path);
}

struct TrackObservation
{
    std::size_t track=0;
    std::size_t source_person=0, cartoon_person=0;
    GeometryObservation pose;
};

struct Frame
{
    fs::path source,cartoon;
    std::size_t index=0,scene=0;
    std::vector<GeometryPerson> source_people,cartoon_people;
    std::vector<std::size_t> tracks;
    std::vector<TrackObservation> observations;
};

bool adjacent(const Frame& a,const Frame& b)
{
    return a.scene==b.scene && a.index+1==b.index;
}

std::vector<GeometryPerson> others(const std::vector<GeometryPerson>& list,std::size_t selected)
{
    std::vector<GeometryPerson> result;
    for (std::size_t i=0;i<list.size();++i)
    {
        if (i!=selected)
        {
            result.push_back(list[i]);
        }
    }
    return result;
}

Json rect(const GeometryPerson& p)
{
    return {{"x",p.x1},{"y",p.y1},{"width",p.x2-p.x1},{"height",p.y2-p.y1}};
}

std::string verify_metadata(const fs::path& input,const fs::path& baseline)
{
    for (const auto* folder:{".geometry",".segmentation",".adaptive",".propagation"})
    {
        const auto path=baseline/folder;
        no_link(path);
        const auto report=path/"report.json";
        if (!regular(report))
        {
            continue;
        }
        std::ifstream stream(report);
        Json metadata;
        stream>>metadata;
        if (metadata.value("input_project",input.filename().string())!=input.filename().string())
        {
            throw std::invalid_argument("Baseline belongs to a different source project.");
        }
        if (!metadata.value("complete",false))
        {
            throw std::invalid_argument("Baseline has an incomplete generation report.");
        }
        return metadata.value("generation_prompt",std::string{});
    }
    return {};
}

std::vector<Frame> sequence(const fs::path& input,const fs::path& baseline,std::size_t max_frames)
{
    no_link(input); no_link(baseline);
    if (!fs::is_directory(input) || !fs::is_directory(baseline) || !regular(input/"scenes.csv"))
    {
        throw std::invalid_argument("Choose existing source/scenes and a generated baseline.");
    }
    const auto paths=SceneDetector::list_frames(input);
    const auto scenes=SceneDetector::read_manifest(input/"scenes.csv",paths.size());
    const auto selected=resolve_batch_frame_range(paths.size(),0,GenerationWorkSettings::range_from_environment());
    std::vector<Frame> frames;
    std::size_t scene=0;
    for (std::size_t i=selected.first;i<=selected.last;++i)
    {
        while (i>scenes.at(scene).last_frame)
        {
            ++scene;
        }
        no_link(paths[i]);
        const auto p=baseline/paths[i].filename();
        if (!regular(p))
        {
            continue;
        }
        frames.push_back(Frame{paths[i],p,i,scene,{},{},{},{}});
        if (max_frames && frames.size()>=max_frames)
        {
            break;
        }
    }
    if (frames.empty())
    {
        throw std::invalid_argument("No matching generated PNG frames.");
    }
    return frames;
}

struct CachedFrame
{
    GeometryDonor data;
};

double mean_error(const cv::Mat& a,const cv::Mat& b,const cv::Mat& mask)
{
    cv::Mat diff;
    cv::absdiff(a,b,diff);
    const auto average=cv::mean(diff,mask);
    return (average[0]+average[1]+average[2])/3.0;
}

// Compare the changed region to adjacent artwork warped by ORIGINAL motion.
// No new camera motion is inferred from independently generated images.
bool temporal_guard(const cv::Mat& original,const cv::Mat& before,const cv::Mat& after,
    const cv::Mat& changed,const std::vector<std::pair<cv::Mat,cv::Mat>>& neighbors,
    double& delta)
{
    if (neighbors.empty())
    {
        return false;
    }
    cv::Mat mask;
    cv::resize(changed,mask,original.size(),0,0,cv::INTER_AREA);
    cv::compare(mask,cv::Scalar(0),mask,cv::CMP_GT);
    const int changed_count=cv::countNonZero(mask);
    if (changed_count<4)
    {
        return false;
    }
    double sum=0;
    std::size_t count=0;
    for (const auto& pair:neighbors)
    {
        const auto motion=OpticalFlowEngine::analyze(pair.first,original);
        cv::Mat support;
        cv::bitwise_and(mask,motion.valid_mask,support);
        if (cv::countNonZero(support)<0.5*changed_count)
        {
            return false;
        }
        const auto prediction=OpticalFlowEngine::warp_previous(pair.second,motion);
        const double change=mean_error(after,prediction,support)-mean_error(before,prediction,support);
        // Also reject a correction that worsens either adjacent transition,
        // even if averaging the two would hide it.
        if (!std::isfinite(change) || change>3.0)
        {
            return false;
        }
        sum+=change;
        ++count;
    }
    delta=sum/count;
    return delta<=1.0;
}
}

fs::path CharacterGeometryEngine::report_path(const fs::path& output)
{
    no_link(output);
    const auto dir=output/".geometry";
    no_link(dir);
    const auto path=dir/"report.json";
    no_link(path);
    return path;
}

int CharacterGeometryEngine::run(const fs::path& input,const fs::path& baseline,
    const fs::path& output,std::size_t max_frames,int edge,const GeometrySettings& settings)
{
    CharacterGeometryPolicy::validate(settings);
    if (max_frames>50000 || edge<320 || edge>768)
    {
        throw std::invalid_argument("Geometry analysis edge must be 320..768; max frames <= 50000.");
    }
    no_link(output);
    if (fs::exists(output) || fs::weakly_canonical(output)==fs::weakly_canonical(input) ||
        fs::weakly_canonical(output)==fs::weakly_canonical(baseline))
    {
        throw std::invalid_argument("Choose a NEW geometry output project.");
    }
    auto frames=sequence(input,baseline,max_frames);
    const auto cooldown=GenerationWorkSettings::CooldownSettings::from_environment();
    const auto prompt=verify_metadata(input,baseline);
    PoseWorker::check_installation();
    SegmentationWorker::check_installation();
    const auto render_size=load(frames[0].cartoon).size();
    const auto original_size=load(frames[0].source).size();
    const double scale=std::min(1.0,static_cast<double>(edge)/std::max(render_size.width,render_size.height));
    const cv::Size size(std::max(8,cvRound(render_size.width*scale)),std::max(8,cvRound(render_size.height*scale)));
    const double aspect=static_cast<double>(render_size.width)*original_size.height/
        (static_cast<double>(render_size.height)*original_size.width);
    if (std::abs(aspect-1)>0.035)
    {
        throw std::invalid_argument("Source and cartoon aspect ratios differ.");
    }
    if (!fs::create_directory(output))
    {
        throw std::runtime_error("Cannot create geometry output.");
    }
    const auto path=report_path(output);
    fs::create_directory(path.parent_path());
    const auto total=frames.size();
    Json report={{"input_project",input.filename().string()},{"baseline_project",baseline.filename().string()},
        {"output_project",output.filename().string()},{"complete",false},{"phase","pose_analysis"},
        {"total_frames",total},{"analyzed_frames",0},{"processed_frames",0},{"corrected_frames",0},
        {"review_frames",0},{"pose_calls",0},{"segmentation_calls",0},{"new_flux_calls",0},
        {"tracks",0},{"silhouette_corrections",0},{"interior_corrections",0},
        {"generation_prompt",prompt},{"analysis_width",size.width},{"analysis_height",size.height},{"analysis_edge",edge},
        {"settings",{{"confidence",settings.confidence},{"min_change",settings.min_change},
            {"max_scale_change",settings.max_scale_change},{"window",settings.window},{"silhouette",settings.silhouette}}},
        {"rows",Json::array()}};
    write_report(path,report);
    const auto bump=[&](const char* key)
    {
        report[key]=report.at(key).get<std::size_t>()+1;
    };
    try
    {
        PoseWorker pose;
        const auto detect=[&](const cv::Mat& image)
        {
            const auto small=image.isContinuous()?image:image.clone();
            auto people=pose.calculate(small.cols,small.rows,small.data);
            bump("pose_calls");
            return people;
        };
        std::size_t next_track=0;
        for (std::size_t i=0;i<total;++i)
        {
            auto& f=frames[i];
            const auto a=load(f.source),b=load(f.cartoon);
            if (a.size()!=original_size || b.size()!=render_size)
            {
                throw std::runtime_error("Frame dimensions changed inside geometry sequence.");
            }
            f.source_people=detect(resized(a,size));
            f.cartoon_people=detect(resized(b,size));
            f.tracks.assign(f.source_people.size(),0);
            if (i && adjacent(frames[i-1],f))
            {
                const auto matches=CharacterGeometryPolicy::match(f.source_people,frames[i-1].source_people,settings.confidence);
                for (std::size_t j=0;j<matches.size();++j)
                {
                    if (matches[j]>=0)
                    {
                        f.tracks[j]=frames[i-1].tracks[matches[j]];
                    }
                }
            }
            for (auto& track:f.tracks)
            {
                if (!track)
                {
                    track=++next_track;
                }
            }
            const auto matches=CharacterGeometryPolicy::match(f.source_people,f.cartoon_people,settings.confidence);
            for (std::size_t j=0;j<matches.size();++j)
            {
                if (matches[j]<0)
                {
                    continue;
                }
                const auto k=static_cast<std::size_t>(matches[j]);
                if (auto value=CharacterGeometryPolicy::measure(f.source_people[j],f.cartoon_people[k],settings.confidence))
                {
                    f.observations.push_back({f.tracks[j],j,k,*value});
                }
            }
            report["analyzed_frames"]=i+1;
            report["tracks"]=next_track;
            if (i<24 || (i+1)%10==0 || i+1==total)
            {
                write_report(path,report);
            }
            std::cout<<"Geometry "<<i+1<<"/"<<total*2<<" steps | pose analysis "<<i+1<<"/"<<total<<"\n";
            cooldown.after_frame(i+1,true,[&] { pose.stop(); });
        }

        pose.stop();
        report["phase"]="stabilizing";
        write_report(path,report);
        ForegroundBackgroundEngine segmentation(SegmentationSettings{0.35,8,true});
        std::map<std::size_t,CachedFrame> cache;
        const auto cached=[&](std::size_t i)->const GeometryDonor&
        {
            auto it=cache.find(i);
            if (it==cache.end())
            {
                GeometryDonor frame;
                frame.source=resized(load(frames[i].source),size);
                frame.full_cartoon=load(frames[i].cartoon);
                frame.cartoon=resized(frame.full_cartoon,size);
                frame.source_mask=segmentation.foreground(frame.source);
                frame.cartoon_mask=segmentation.foreground(frame.cartoon);
                report["segmentation_calls"]=segmentation.calls();
                it=cache.emplace(i,CachedFrame{std::move(frame)}).first;
            }
            return it->second.data;
        };
        cv::Mat previous_result;
        for (std::size_t i=0;i<total;++i)
        {
            const auto& f=frames[i];
            const auto artwork=load(f.cartoon);
            cv::Mat candidate=artwork.clone();
            cv::Mat changed=cv::Mat::zeros(render_size,CV_8UC1);
            Json regions=Json::array();
            struct Trial
            {
                TrackObservation observation;
                GeometryObservation reference;
                std::size_t row;
                cv::Mat changed;
            };
            std::vector<Trial> trials;
            bool review=f.observations.size()<f.source_people.size() || f.observations.empty();
            // Cap cache memory: only +/- 2 neighbors; reference windows hold
            // numeric pose metadata, never full-res images.
            for (auto it=cache.begin();it!=cache.end();)
            {
                if (it->first+2<i || it->first>i+2)
                {
                    it=cache.erase(it);
                }
                else
                {
                    ++it;
                }
            }
            for (const auto& obs:f.observations)
            {
                std::vector<GeometryObservation> samples;
                const auto first=i>static_cast<std::size_t>(settings.window)?i-settings.window:0;
                const auto last=std::min(total-1,i+static_cast<std::size_t>(settings.window));
                for (std::size_t j=first;j<=last;++j)
                {
                    if (j==i || frames[j].scene!=f.scene)
                    {
                        continue;
                    }
                    for (const auto& other:frames[j].observations)
                    {
                        if (other.track==obs.track)
                        {
                            samples.push_back(other.pose);
                        }
                    }
                }
                const auto reference=CharacterGeometryPolicy::reference(samples);
                Json region={{"track",obs.track},{"box",rect(f.cartoon_people[obs.cartoon_person])},
                    {"scale_ratio",std::exp(obs.pose.log_scale)},{"reference_samples",samples.size()}};
                if (!reference)
                {
                    region["status"]="review"; region["reason"]="insufficient stable track samples";
                    review=true;
                    regions.push_back(std::move(region));
                    continue;
                }
                region["reference_ratio"]=std::exp(reference->log_scale);
                region["error_before"]=CharacterGeometryPolicy::error(obs.pose,*reference);
                const auto transform=CharacterGeometryPolicy::correction(obs.pose,*reference,settings);
                if (!transform)
                {
                    const bool stable=std::abs(obs.pose.log_scale-reference->log_scale)<settings.min_change &&
                        std::hypot(obs.pose.offset_x-reference->offset_x,obs.pose.offset_y-reference->offset_y)<settings.min_change*0.5;
                    region["status"]=stable?"stable":"review";
                    region["reason"]=stable?"within tolerance":"large or ambiguous geometry mismatch";
                    if (!stable)
                    {
                        review=true;
                    }
                    regions.push_back(std::move(region));
                    continue;
                }
                region["scale_factor"]=transform->scale;
                region["shift_x"]=transform->dx;
                region["shift_y"]=transform->dy;
                const auto& current=cached(i);
                std::vector<GeometryDonor> donors;
                if (settings.silhouette)
                {
                    for (std::size_t distance=1;distance<=2;++distance)
                    {
                        if (i>=distance && frames[i-distance].scene==f.scene &&
                            frames[i-distance].index+distance==f.index)
                        {
                            donors.push_back(cached(i-distance));
                        }
                        if (i+distance<total && frames[i+distance].scene==f.scene &&
                            f.index+distance==frames[i+distance].index)
                        {
                            donors.push_back(cached(i+distance));
                        }
                    }
                }
                auto warp=CharacterGeometryWarp::apply(candidate,current.source,current.cartoon,
                    current.source_mask,current.cartoon_mask,f.source_people[obs.source_person],
                    f.cartoon_people[obs.cartoon_person],others(f.source_people,obs.source_person),
                    others(f.cartoon_people,obs.cartoon_person),*transform,settings.silhouette,donors);
                cv::Mat overlap;
                if (!warp.changed.empty())
                {
                    cv::bitwise_and(warp.changed,changed,overlap);
                }
                if (warp.image.empty() || (!overlap.empty() && cv::countNonZero(overlap)))
                {
                    region["status"]="review";
                    region["reason"]=warp.image.empty()?warp.reason:"overlapping correction supports";
                    review=true;
                }
                else
                {
                    candidate=warp.image;
                    cv::bitwise_or(changed,warp.changed,changed);
                    region["method"]=warp.method;
                    region["reason"]=warp.reason;
                    region["status"]="candidate";
                    trials.push_back({obs,*reference,regions.size(),warp.changed});
                }
                regions.push_back(std::move(region));
            }

            std::string reason;
            double residual_delta=0;
            bool accepted=!trials.empty();
            if (accepted)
            {
                const auto small=resized(candidate,size);
                const auto new_people=detect(small);
                const auto matches=CharacterGeometryPolicy::match(f.source_people,new_people,settings.confidence);
                const auto confident_count=[&](const std::vector<GeometryPerson>& people)
                {
                    return std::count_if(people.begin(),people.end(),[&](const GeometryPerson& p)
                    {
                        return p.score>=settings.confidence;
                    });
                };
                if (confident_count(new_people)!=confident_count(f.cartoon_people))
                {
                    accepted=false; reason="person detection count changed";
                }
                // Every attempted person must improve after actual re-inference.
                // Uncorrected matched people may not lose their correspondence.
                for (const auto& obs:f.observations)
                {
                    if (!accepted)
                    {
                        break;
                    }
                    const auto match=matches[obs.source_person];
                    if (match<0)
                    {
                        accepted=false; reason="pose correspondence lost";
                        break;
                    }
                    const auto updated=CharacterGeometryPolicy::measure(f.source_people[obs.source_person],
                        new_people[match],settings.confidence);
                    if (!updated)
                    {
                        accepted=false; reason="candidate pose is uncertain";
                        break;
                    }
                    const auto trial=std::find_if(trials.begin(),trials.end(),[&](const Trial& t)
                    {
                        return t.observation.track==obs.track;
                    });
                    if (trial!=trials.end())
                    {
                        const double before=CharacterGeometryPolicy::error(obs.pose,trial->reference);
                        const double after=CharacterGeometryPolicy::error(*updated,trial->reference);
                        regions[trial->row]["candidate_error_after"]=after;
                        if (after>before*0.90 || before-after<0.004)
                        {
                            accepted=false; reason="pose error did not improve enough";
                            break;
                        }
                    }
                    else if (CharacterGeometryPolicy::error(*updated,obs.pose)>0.06)
                    {
                        accepted=false; reason="another character's pose changed";
                        break;
                    }
                }
                if (accepted)
                {
                    const auto original=resized(load(f.source),size);
                    std::vector<std::pair<cv::Mat,cv::Mat>> neighbors;
                    if (i && adjacent(frames[i-1],f))
                    {
                        neighbors.emplace_back(resized(load(frames[i-1].source),size),resized(previous_result,size));
                    }
                    if (i+1<total && adjacent(f,frames[i+1]))
                    {
                        neighbors.emplace_back(resized(load(frames[i+1].source),size),
                            resized(load(frames[i+1].cartoon),size));
                    }
                    const auto before=resized(artwork,size);
                    double sum=0;
                    for (const auto& trial:trials)
                    {
                        double local_delta=0;
                        if (!temporal_guard(original,before,small,trial.changed,neighbors,local_delta))
                        {
                            accepted=false;
                            reason="local temporal residual or motion support failed";
                            break;
                        }
                        regions[trial.row]["candidate_temporal_delta"]=local_delta;
                        sum+=local_delta;
                    }
                    if (accepted)
                    {
                        residual_delta=sum/trials.size();
                    }
                }
            }
            const auto destination=output/f.cartoon.filename();
            if (accepted)
            {
                // Pixels outside the union of approved local supports must
                // be identical to the baseline by construction.
                cv::Mat outside,diff;
                cv::bitwise_not(changed,outside);
                cv::absdiff(candidate,artwork,diff);
                if (cv::norm(diff,cv::NORM_INF,outside)!=0)
                {
                    throw std::runtime_error("Unexpected pixel changes outside approved geometry support.");
                }
                if (!cv::imwrite(destination.string(),candidate,{cv::IMWRITE_PNG_COMPRESSION,3}))
                {
                    throw std::runtime_error("Cannot save corrected geometry frame.");
                }
                bump("corrected_frames");
                for (const auto& trial:trials)
                {
                    auto& row=regions[trial.row];
                    row["status"]="corrected";
                    row["error_after"]=row.at("candidate_error_after");
                    bump(row.at("method")=="silhouette"?"silhouette_corrections":"interior_corrections");
                }
                previous_result=candidate;
            }
            else
            {
                fs::copy_file(f.cartoon,destination); // byte-identical rejected/stable frame
                previous_result=artwork;
                for (const auto& trial:trials)
                {
                    regions[trial.row]["status"]="review";
                    regions[trial.row]["reason"]=reason;
                    review=true;
                }
            }
            if (review)
            {
                bump("review_frames");
            }
            report["rows"].push_back({{"name",f.cartoon.filename().string()},{"frame",f.index},{"scene",f.scene},
                {"status",accepted?(review?"corrected_review":"corrected"):(review?"review":"unchanged")},
                {"persons",f.source_people.size()},{"matched",f.observations.size()},
                {"changed_fraction",accepted?static_cast<double>(cv::countNonZero(changed))/changed.total():0.0},
                {"temporal_delta",accepted?Json(residual_delta):Json(nullptr)},{"regions",std::move(regions)}});
            report["processed_frames"]=i+1;
            if (i<24 || (i+1)%10==0 || i+1==total)
            {
                write_report(path,report);
            }
            std::cout<<"Geometry "<<total+i+1<<"/"<<total*2<<" steps | "<<f.cartoon.filename().string()
                <<" | "<<report["rows"].back()["status"].get<std::string>()<<"\n";
            cooldown.after_frame(total+i+1,i+1<total,[&] { segmentation.stop(); });
        }
        pose.stop();
        segmentation.stop();
        report["phase"]="checking";
        write_report(path,report);
        if (TemporalConsistencyEngine::run(input,output,0,edge,80,false)!=0)
        {
            throw std::runtime_error("Temporal consistency check failed.");
        }
        std::ifstream stream(TemporalConsistencyEngine::report_directory(input,output)/"report.json");
        Json check;
        stream>>check;
        report["consistency"]={{"mean_score",check.value("mean_score",Json(nullptr))},
            {"pass",check.value("pass",0)},{"review",check.value("review",0)},{"uncertain",check.value("uncertain",0)}};
        report["complete"]=true;
        report["phase"]="completed";
        write_report(path,report);
        return 0;
    }
    catch (const std::exception& error)
    {
        report["phase"]="failed";
        report["error"]=error.what();
        write_report(path,report);
        throw;
    }
}
