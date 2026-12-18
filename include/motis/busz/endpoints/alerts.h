#pragma once

#include <memory>

#include "boost/url/url_view.hpp"

#include "motis-api/motis-api.h"
#include "motis/fwd.h"

namespace motis::busz {
struct patterns;
}  // namespace motis::busz

namespace motis::busz::ep {

// GET /api/busz/alerts: the news, as the alerts the realtime feeds carry.
// An alert naming only trips is a note on those, not news, and is left
// out.
struct alerts {
  api::buszAlerts_response operator()(boost::urls::url_view const&) const;

  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  std::shared_ptr<rt> const& rt_;
  busz::patterns const& busz_patterns_;
};

}  // namespace motis::busz::ep
