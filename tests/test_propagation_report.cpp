#include "PropagationReport.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <string>

using PropagationReport::Json;
using PropagationReport::Rows;

Json frame(std::size_t index, const std::string& method, double seconds)
{
    return {
        {"frame", index}, {"name", "frame_" + std::to_string(index)},
        {"method", method}, {"status", "pass"}, {"generation_seconds", seconds},
        {"raft_pair_calls", 2}, {"ebsynth_applied", method == "ebsynth_repair"},
        {"ebsynth_seconds", method == "ebsynth_repair" ? 0.5 : 0.0},
        {"segmentation_calls", 3}, {"segmentation_seconds", 0.25}
    };
}

int main()
{
    Json work{
        {"source_frames", 600}, {"phase", "propagating"}, {"complete", false},
        {"first_frame", 0}, {"last_frame", 99}, {"processed_frames", 100},
        {"flux_calls", 1}, {"max_flux_calls", 4}, {"reserved_scene_calls", 2},
        {"unlimited_flux_calls", false}, {"adaptive_settings", Json::object()}
    };
    Rows rows;
    // Six independent writes into the same project. Reopen the persisted report
    // before each run, as the actual worker does.
    for (std::size_t job = 0; job < 6; ++job)
    {
        const auto start = job * 100;
        work["first_frame"] = start;
        work["last_frame"] = start + 99;
        for (std::size_t i = start; i < start + 100; ++i)
        {
            rows.insert_or_assign(i, frame(i, i == start ? "new_keyframe" : "propagated", 1.0));
        }
        const auto report = PropagationReport::snapshot(work, rows);
        const auto count = (job + 1) * 100;
        assert(report.at("rows").size() == count);
        assert(report.at("processed_frames") == count);
        assert(report.at("total_frames") == count);
        assert(report.at("first_frame") == 0 && report.at("last_frame") == count - 1);
        assert(report.at("flux_calls") == job + 1);
        assert(report.at("new_keyframes") == job + 1);
        assert(report.at("propagated_frames") == count - job - 1);
        assert(report.at("raft_pair_calls") == count * 2);
        assert(report.at("generation_seconds") == count);
        assert(report.at("active_budget").at("used") == 1);
        assert(report.at("active_budget").at("limit") == 4);
        assert(!report.contains("retained_rows") && !report.contains("latest_row_total"));
        rows = PropagationReport::read_rows(Json::parse(report.dump()),
            [](std::size_t, const Json&) { return true; });
    }

    const auto untouched = rows.at(99);
    auto replacement = frame(100, "reused_keyframe", 4.0);
    replacement["status"] = "review";
    rows.insert_or_assign(100, replacement);
    auto refreshed = frame(101, "adaptive_keyframe", 5.0);
    rows.insert_or_assign(101, refreshed);
    work["complete"] = true;
    work["phase"] = "completed";
    auto report = PropagationReport::snapshot(work, rows);
    assert(report.at("rows").size() == 600);
    for (std::size_t i = 0; i < 600; ++i)
    {
        assert(report.at("rows").at(i).at("frame") == i);
    }
    assert(report.at("rows").at(99) == untouched);
    assert(report.at("rows").at(100) == replacement);
    assert(report.at("rows").at(101) == refreshed);
    assert(report.at("flux_calls") == 6);
    assert(report.at("reused_keyframes") == 1 && report.at("propagated_frames") == 593);
    assert(report.at("adaptive_keyframes") == 1 && report.at("review") == 1);
    assert(report.at("anchor_frames").size() == 7);
    assert(report.at("generation_seconds") == 607.0);
    assert(!report.contains("active_budget"));
    assert(report.at("frame_metrics_complete") == true);

    // Legacy migration: deduplicate an overlapping old report, discard a
    // missing PNG, and never claim an exact aggregate for unrecorded timings.
    auto legacy_anchor = frame(10, "new_keyframe", 9);
    legacy_anchor.erase("generation_seconds");
    legacy_anchor.erase("raft_pair_calls");
    Json legacy = work;
    legacy["retained_rows"] = Json::array({legacy_anchor, frame(20, "new_keyframe", 2), frame(30, "propagated", 3)});
    legacy["rows"] = Json::array({frame(20, "reused_keyframe", 4), frame(40, "propagated", 5)});
    const auto migrated = PropagationReport::read_rows(legacy,
        [](std::size_t i, const Json&) { return i != 30; });
    report = PropagationReport::snapshot(legacy, migrated);
    assert(report.at("rows").size() == 3 && !report.contains("retained_rows"));
    assert(report.at("first_frame") == 10 && report.at("last_frame") == 40);
    assert(report.at("flux_calls") == 1 && report.at("reused_keyframes") == 1);
    assert(report.at("generation_seconds").is_null() && report.at("raft_pair_calls").is_null());
    assert(report.at("frame_metrics_complete") == false);
    assert(report.at("rows").at(1).at("method") == "reused_keyframe");

    // Partial overwrite: an unprocessed existing frame is not discarded.
    auto partial = migrated;
    partial.insert_or_assign(20, frame(20, "adaptive_keyframe", 7));
    work["phase"] = "propagating";
    work["complete"] = false;
    report = PropagationReport::snapshot(work, partial);
    assert(report.at("rows").size() == 3 && report.at("rows").at(2) == migrated.at(40));

    // Layered counters, review and budget flags, including a replaced method.
    work["segmentation_settings"] = Json::object();
    auto limited = frame(1, "propagated", 1.5);
    limited["budget_limited"] = true;
    limited["status"] = "review";
    auto deferred = frame(2, "ebsynth_repair", 2);
    deferred["anchor_deferred"] = true;
    Rows layers{{0, frame(0, "segmented_reused_anchor", 1)}, {1, limited}, {2, deferred}};
    report = PropagationReport::snapshot(work, layers);
    assert(report.at("reused_refreshes") == 1 && report.at("segmentation_calls") == 9);
    assert(report.at("segmentation_seconds") == 0.75 && report.at("ebsynth_seconds") == 0.5);
    assert(report.at("budget_limited_frames") == 1 && report.at("deferred_frames") == 1);
    layers.insert_or_assign(1, frame(1, "adaptive_keyframe", 3));
    report = PropagationReport::snapshot(work, layers);
    assert(report.at("review") == 0 && report.at("budget_limited_frames") == 0);
    assert(report.at("flux_calls") == 1 && report.at("generation_seconds") == 6.0);

    report = PropagationReport::snapshot(work, Rows{});
    assert(report.at("rows").empty() && report.at("first_frame").is_null());
    assert(report.at("processed_frames") == 0 && report.at("flux_calls") == 0);
    std::cout << "PASS: six successive ranges, exact overwrite, aggregate counters, legacy migration, partial runs, layered metrics and independent FLUX budget\n";
}
