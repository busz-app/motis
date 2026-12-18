#pragma once

#include <memory>

#include "boost/url/url_view.hpp"

#include "motis-api/motis-api.h"
#include "motis/fwd.h"
#include "motis/match_platforms.h"
#include "motis/types.h"

namespace motis::busz {
struct patterns;
struct train_numbers;
}  // namespace motis::busz

namespace motis::busz::ep {

// GET /api/busz/search: routes, trains by number, and the geocoder's stops
// and places in one answer, for one round trip on a slow phone. The app
// ranks them.
struct search {
  api::BuszSearch operator()(boost::urls::url_view const&) const;

  config const& config_;
  osr::ways const* w_;
  osr::platforms const* pl_;
  platform_matches_t const* matches_;
  adr_ext const* ae_;
  tz_map_t const* tz_;
  adr::typeahead const* t_;
  adr::formatter const* f_;
  adr::cache* tc_;
  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  std::shared_ptr<rt> const& rt_;
  busz::patterns const& busz_patterns_;
  busz::train_numbers const& busz_trains_;
};

// GET /api/busz/client: the oldest app version still served, so a later
// break can ask riders to update rather than fail.
struct client {
  api::BuszClient operator()(boost::urls::url_view const&) const;

  config const& config_;
};

}  // namespace motis::busz::ep
