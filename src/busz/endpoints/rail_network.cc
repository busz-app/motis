#include "motis/busz/endpoints/rail_network.h"

#include <algorithm>

#include "utl/verify.h"

#include "net/bad_request_exception.h"

#include "motis/busz/rail_network.h"

namespace motis::busz::ep {

api::buszRailNetwork_response rail_network::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszRailNetwork_params{url.params()};
  if (!query.modes_.has_value()) {
    return network_.lines_;
  }
  utl::verify<net::bad_request_exception>(
      !query.modes_->empty() &&
          std::ranges::all_of(*query.modes_,
                              [](api::ModeEnum const m) {
                                return m == api::ModeEnum::SUBWAY;
                              }),
      "modes takes only SUBWAY");
  return network_.metro_;
}

}  // namespace motis::busz::ep
