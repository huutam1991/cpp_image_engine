#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <map>
#include <string>
#include <type_traits>
#include <utility>

namespace PropagationReport
{
using Json = nlohmann::json;
using Rows = std::map<std::size_t, Json>;

// Read old split reports and new unified reports. Later rows win, so a frame
// can only appear once. The caller may reject rows that no longer have a PNG.
template <typename Valid>
Rows read_rows(const Json& report, Valid valid)
{
    Rows result;
    const auto merge = [&](const Json& rows)
    {
        for (const auto& row : rows)
        {
            const auto index = row.at("frame").get<std::size_t>();
            if (valid(index, row))
            {
                result.insert_or_assign(index, row);
            }
        }
    };
    if (report.contains("retained_rows"))
    {
        merge(report.at("retained_rows"));
    }
    merge(report.at("rows"));
    return result;
}

// Work counters belong to the scheduler (the current FLUX budget must never
// be affected by older frames). Published counters instead describe the PNGs
// currently represented in the project's one sorted, unique row inventory.
inline Json snapshot(const Json& work, const Rows& rows)
{
    Json report = work;
    report.erase("retained_rows");
    report.erase("latest_row_total");
    report.erase("row_total");
    report.erase("active_budget");
    report["project_report_version"] = 2;
    report["first_frame"] = rows.empty() ? Json(nullptr) : Json(rows.begin()->first);
    report["last_frame"] = rows.empty() ? Json(nullptr) : Json(rows.rbegin()->first);
    report["total_frames"] = rows.size();
    report["processed_frames"] = rows.size();
    report["rows"] = Json::array();

    const bool adaptive = work.contains("adaptive_settings");
    const bool segmentation = work.contains("segmentation_settings");
    std::size_t generated = 0, reused = 0, propagated = 0, review = 0;
    std::size_t refreshes = 0, reused_refreshes = 0, limited = 0, deferred = 0, ebsynth = 0;
    std::size_t raft_pairs = 0, mask_calls = 0;
    double generation_seconds = 0.0, ebsynth_seconds = 0.0, mask_seconds = 0.0;
    bool time_known = true, raft_known = true, ebsynth_time_known = true;
    bool mask_calls_known = true, mask_time_known = true;
    Json anchors = Json::array();

    // Older reports contain exact per-frame methods and flags, but not all
    // timing / inference counters. Do not estimate or split old totals evenly.
    const auto sum = [](const Json& row, const char* key, auto& total, bool& known)
    {
        if (const auto it = row.find(key); it != row.end() && it->is_number())
        {
            total += it->get<std::decay_t<decltype(total)>>();
        }
        else
        {
            known = false;
        }
    };

    for (const auto& [index, row] : rows)
    {
        const auto method = row.at("method").get<std::string>();
        const bool new_anchor = method == "new_keyframe" || method == "adaptive_keyframe";
        const bool reused_anchor = method == "reused_keyframe" || method == "segmented_reused_anchor";
        generated += new_anchor;
        reused += reused_anchor;
        propagated += !new_anchor && !reused_anchor;
        review += row.value("status", std::string{}) == "review";
        refreshes += method == "adaptive_keyframe";
        reused_refreshes += method == "segmented_reused_anchor";
        limited += row.value("budget_limited", false);
        deferred += row.value("anchor_deferred", false);
        const bool repaired = row.value("ebsynth_applied", method == "ebsynth_repair");
        ebsynth += repaired;
        if (new_anchor || reused_anchor)
        {
            anchors.push_back(index);
        }
        sum(row, "generation_seconds", generation_seconds, time_known);
        sum(row, "raft_pair_calls", raft_pairs, raft_known);
        if (repaired)
        {
            sum(row, "ebsynth_seconds", ebsynth_seconds, ebsynth_time_known);
        }
        if (segmentation)
        {
            sum(row, "segmentation_calls", mask_calls, mask_calls_known);
            sum(row, "segmentation_seconds", mask_seconds, mask_time_known);
        }
        report["rows"].push_back(row);
    }
    report["flux_calls"] = generated;
    report["new_keyframes"] = generated;
    report["reused_keyframes"] = reused;
    report["propagated_frames"] = propagated;
    report["review"] = review;
    report["raft_pair_calls"] = raft_known ? Json(raft_pairs) : Json(nullptr);
    report["ebsynth_calls"] = ebsynth;
    report["ebsynth_seconds"] = ebsynth_time_known ? Json(ebsynth_seconds) : Json(nullptr);
    report["generation_seconds"] = time_known ? Json(generation_seconds) : Json(nullptr);
    if (adaptive)
    {
        report["adaptive_keyframes"] = refreshes;
        report["budget_limited_frames"] = limited;
        report["deferred_frames"] = deferred;
        report["anchor_frames"] = std::move(anchors);
        if (work.contains("max_flux_calls") && work.value("phase", std::string{}) == "propagating")
        {
            report["active_budget"] = {
                {"used", work.at("flux_calls")},
                {"limit", work.at("max_flux_calls")},
                {"unlimited", work.value("unlimited_flux_calls", false)},
                {"reserved", work.value("reserved_scene_calls", std::size_t{0})}
            };
        }
    }
    report.erase("max_flux_calls");
    report.erase("unlimited_flux_calls");
    report.erase("reserved_scene_calls");
    if (segmentation)
    {
        report["reused_refreshes"] = reused_refreshes;
        report["segmentation_calls"] = mask_calls_known ? Json(mask_calls) : Json(nullptr);
        report["segmentation_seconds"] = mask_time_known ? Json(mask_seconds) : Json(nullptr);
    }
    report["frame_metrics_complete"] = time_known && raft_known && ebsynth_time_known &&
        mask_calls_known && mask_time_known;
    return report;
}
}
