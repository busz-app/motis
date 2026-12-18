#pragma once

#include <functional>
#include <optional>
#include <vector>

#include "nigiri/routing/clasz_mask.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/rt/run.h"
#include "nigiri/types.h"

#include "osr/location.h"
#include "osr/types.h"

#include "motis-api/motis-api.h"
#include "motis/fwd.h"
#include "motis/match_platforms.h"
#include "motis/point_rtree.h"
#include "motis/types.h"

namespace motis::ep {

// busz: the next events at the locations, merged in time order, those
// `keep` turns down skipped.
std::vector<nigiri::rt::run> get_events(
    std::vector<nigiri::location_idx_t> const& locations,
    nigiri::timetable const&,
    nigiri::rt_timetable const*,
    nigiri::unixtime_t time,
    std::optional<nigiri::event_type> ev_type,
    nigiri::direction dir,
    std::size_t min_count,
    std::size_t max_count,
    nigiri::routing::clasz_mask_t allowed_clasz,
    bool with_scheduled_skipped_stops,
    std::optional<nigiri::duration_t> max_time_diff,
    std::function<bool(nigiri::rt::run const&)> const& keep = {});

struct stop_times {
  api::stoptimes_response operator()(boost::urls::url_view const&) const;

  std::vector<nigiri::rt::run> get_runs(api::stoptimes_params const&,
                                        nigiri::rt_timetable const*) const;
  std::vector<nigiri::rt::run> get_runs(
      api::stoptimes_params const&,
      nigiri::rt_timetable const*,
      std::optional<nigiri::event_type> const&,
      std::optional<nigiri::location_idx_t> const& query_stop,
      std::optional<osr::location> const& query_center,
      bool const disable_stoptimes_max_limit = false) const;

  // busz: one stop time as the response lists it.
  api::StopTime to_stop_time(nigiri::rt::frun const&,
                             nigiri::event_type,
                             nigiri::lang_t const&,
                             bool with_alerts,
                             bool fetch_stops,
                             unsigned api_version) const;

  config const& config_;
  osr::ways const* w_;
  osr::platforms const* pl_;
  platform_matches_t const* matches_;
  adr::typeahead const* t_;
  adr_ext const* ae_;
  tz_map_t const* tz_;
  point_rtree<nigiri::location_idx_t> const& loc_rtree_;
  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  std::shared_ptr<rt> const& rt_;
};

}  // namespace motis::ep