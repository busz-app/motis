#pragma once

#include <memory>

#include "boost/url/url_view.hpp"

#include "motis-api/motis-api.h"
#include "motis/fwd.h"

namespace motis::busz::ep {

// GET /api/busz/vehicles
struct vehicles {
  api::vehicles_response operator()(boost::urls::url_view const&) const;

  nigiri::timetable const& tt_;
  tag_lookup const& tags_;
  std::shared_ptr<rt> const& rt_;
};

}  // namespace motis::busz::ep
