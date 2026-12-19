#include "motis/busz/endpoints/vehicles.h"

#include "utl/verify.h"

#include "net/bad_request_exception.h"
#include "net/too_many_exception.h"

#include "nigiri/loader/gtfs/route.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/routing/clasz_mask.h"
#include "nigiri/timetable.h"

#include "motis/busz/vehicle_api.h"
#include "motis/busz/vehicles.h"
#include "motis/data.h"
#include "motis/parse_location.h"
#include "motis/timetable/modes_to_clasz_mask.h"

namespace n = nigiri;

namespace motis::busz::ep {

namespace {

// All of Hungary's vehicles come to about 6,000; a box can't sensibly hold
// more than this.
constexpr auto kMaxResults = std::size_t{20'000U};

// The class of what a vehicle runs: its trip's, else its route's.
std::optional<n::clasz> clasz_of(vehicle const& v,
                                 n::timetable const& tt,
                                 n::rt_timetable const* rtt) {
  if (v.run_.has_value()) {
    return n::rt::frun{tt, rtt, *v.run_}.get_clasz();
  }
  if (v.route_.has_value()) {
    return n::loader::gtfs::to_clasz(
        tt.route_ids_[v.src_].route_id_type_[*v.route_]);
  }
  return std::nullopt;
}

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
  auto const mask = query.modes_.transform(to_clasz_mask);

  auto const rt = std::atomic_load(&rt_);
  auto res = api::vehicles_response{};
  if (rt == nullptr || rt->vehicles_ == nullptr) {
    return res;
  }

  rt->vehicles_->find(geo::box{min->pos_, max->pos_}, [&](vehicle const& v) {
    if (!v.in_service_ && !out_of_service) {
      return;
    }
    if (mask.has_value()) {
      auto const c = clasz_of(v, tt_, rt->rtt_.get());
      if (!c.has_value() || (*mask & n::routing::to_mask(*c)) == 0U) {
        return;
      }
    }
    utl::verify<net::too_many_exception>(res.size() < kMaxResults,
                                         "too many vehicles");
    res.emplace_back(
        to_api(v, tt_, rt->rtt_.get(), tags_, query.language_));
  });
  return res;
}

}  // namespace motis::busz::ep
