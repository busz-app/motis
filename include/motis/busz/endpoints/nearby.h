#pragma once

#include <memory>

#include "boost/url/url_view.hpp"

#include "motis-api/motis-api.h"
#include "motis/fwd.h"
#include "motis/match_platforms.h"
#include "motis/point_rtree.h"
#include "motis/types.h"

namespace motis::busz::ep {

// GET /api/busz/nearby/stops: the stops around a point, nearest first, each
// with its next departures as stoptimes lists them.
struct nearby_stops {
  api::buszNearbyStops_response operator()(boost::urls::url_view const&) const;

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

// GET /api/busz/nearby/lines: every line and headsign leaving from a stop
// around a point, each at the nearest stop it boards at, the one leaving
// soonest first.
//
// A stop's next few departures are its frequent lines, so however many per
// stop a client asks nearby/stops for, the rarer lines around it are cut
// off first. Only here, where every departure of every stop in range is,
// can they be grouped.
struct nearby_lines {
  api::buszNearbyLines_response operator()(boost::urls::url_view const&) const;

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

}  // namespace motis::busz::ep
