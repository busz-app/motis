#pragma once

#include "boost/url/url_view.hpp"

#include "motis-api/motis-api.h"

namespace motis::busz {
struct rail_network;
}  // namespace motis::busz

namespace motis::busz::ep {

// GET /api/busz/rail-network[?modes=SUBWAY]
struct rail_network {
  api::buszRailNetwork_response operator()(boost::urls::url_view const&) const;

  busz::rail_network const& network_;
};

}  // namespace motis::busz::ep
