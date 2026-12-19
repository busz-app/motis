#include "motis/busz/endpoints/rail_network.h"

#include "motis/busz/rail_network.h"

namespace motis::busz::ep {

api::buszRailNetwork_response rail_network::operator()(
    boost::urls::url_view const&) const {
  return network_.lines_;
}

}  // namespace motis::busz::ep
