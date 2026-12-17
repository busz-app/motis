#include "motis/busz/endpoints/vehicles.h"

#include "utl/verify.h"

#include "net/bad_request_exception.h"
#include "net/too_many_exception.h"

#include "motis/busz/vehicle_api.h"
#include "motis/busz/vehicles.h"
#include "motis/data.h"
#include "motis/parse_location.h"

namespace motis::busz::ep {

namespace {

// All of Hungary's vehicles come to about 6,000; a box can't sensibly hold
// more than this.
constexpr auto kMaxResults = std::size_t{20'000U};

}  // namespace

api::vehicles_response vehicles::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::vehicles_params{url.params()};
  auto const min = parse_location(query.min_);
  auto const max = parse_location(query.max_);
  utl::verify<net::bad_request_exception>(
      min.has_value(), "min not a coordinate: {}", query.min_);
  utl::verify<net::bad_request_exception>(
      max.has_value(), "max not a coordinate: {}", query.max_);

  auto const out_of_service =
      query.zoom_.has_value() && query.outOfServiceZoom_.has_value() &&
      *query.zoom_ >= *query.outOfServiceZoom_;

  auto const rt = std::atomic_load(&rt_);
  auto res = api::vehicles_response{};
  if (rt == nullptr || rt->vehicles_ == nullptr) {
    return res;
  }

  rt->vehicles_->find(geo::box{min->pos_, max->pos_}, [&](vehicle const& v) {
    if (!v.in_service_ && !out_of_service) {
      return;
    }
    utl::verify<net::too_many_exception>(res.size() < kMaxResults,
                                         "too many vehicles");
    res.emplace_back(
        to_api(v, tt_, rt->rtt_.get(), tags_, query.language_));
  });
  return res;
}

}  // namespace motis::busz::ep
