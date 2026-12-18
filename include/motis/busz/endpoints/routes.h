#pragma once

#include <memory>

#include "boost/url/url_view.hpp"

#include "motis-api/motis-api.h"
#include "motis/fwd.h"
#include "motis/match_platforms.h"

namespace nigiri {
struct shapes_storage;
}  // namespace nigiri

namespace motis::busz {
struct layouts;
struct patterns;
}  // namespace motis::busz

namespace motis::busz::ep {

// GET /api/busz/routes
struct routes {
  api::buszRoutes_response operator()(boost::urls::url_view const&) const;

  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  busz::patterns const& patterns_;
};

// GET /api/busz/route
struct route {
  api::BuszRouteDetails operator()(boost::urls::url_view const&) const;

  osr::ways const* w_;
  osr::platforms const* pl_;
  platform_matches_t const* matches_;
  adr_ext const* ae_;
  tz_map_t const* tz_;
  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  nigiri::shapes_storage const* shapes_;
  busz::patterns const& patterns_;
  busz::layouts const& layouts_;
};

// GET /api/busz/pattern-timetable
struct pattern_timetable {
  api::BuszPatternTimetable operator()(
      boost::urls::url_view const&) const;

  osr::ways const* w_;
  osr::platforms const* pl_;
  platform_matches_t const* matches_;
  adr_ext const* ae_;
  tz_map_t const* tz_;
  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  std::shared_ptr<rt> const& rt_;
  busz::patterns const& patterns_;
};

// GET /api/busz/group-timetable
struct group_timetable {
  api::BuszGroupTimetable operator()(boost::urls::url_view const&) const;

  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  std::shared_ptr<rt> const& rt_;
  busz::patterns const& patterns_;
  busz::layouts const& layouts_;
};

}  // namespace motis::busz::ep
