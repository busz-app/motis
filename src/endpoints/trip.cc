#include "motis/endpoints/trip.h"

#include "motis/busz/vehicle_api.h"
#include "motis/busz/vehicles.h"

#include <algorithm>
#include <chrono>

#include "net/not_found_exception.h"

#include "nigiri/routing/journey.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/timetable.h"

#include "motis/busz/layout.h"
#include "motis/busz/patterns.h"
#include "motis/constants.h"
#include "motis/data.h"
#include "motis/gbfs/routing_data.h"
#include "motis/journey_to_response.h"
#include "motis/parse_location.h"
#include "motis/server.h"
#include "motis/tag_lookup.h"

namespace n = nigiri;

namespace motis::ep {

api::Itinerary trip::operator()(boost::urls::url_view const& url) const {
  auto const rt = std::atomic_load(&rt_);
  auto const rtt = rt->rtt_.get();

  auto query = api::trip_params{url.params()};
  auto const api_version = get_api_version(url);

  auto const [r, _] = tags_.get_trip(tt_, rtt, query.tripId_);
  utl::verify<net::not_found_exception>(r.valid(),
                                        "trip not found: tripId={}, tt={}",
                                        query.tripId_, tt_.external_interval());

  auto fr = n::rt::frun{tt_, rtt, r};
  fr.stop_range_.to_ = fr.size();
  fr.stop_range_.from_ = 0U;
  auto const from_l = fr[0];
  auto const to_l = fr[fr.size() - 1U];
  auto const start_time = from_l.time(n::event_type::kDep);
  auto const dest_time = to_l.time(n::event_type::kArr);
  auto cache = street_routing_cache_t{};
  auto blocked = osr::bitvec<osr::node_idx_t>{};
  auto gbfs_rd = gbfs::gbfs_routing_data{};

  auto itinerary = journey_to_response(
      w_, l_, pl_, tt_, tags_, nullptr, nullptr, rtt, matches_, nullptr,
      shapes_, gbfs_rd, ae_, tz_,
      {.legs_ = {n::routing::journey::leg{
           n::direction::kForward, from_l.get_location_idx(),
           to_l.get_location_idx(), start_time, dest_time,
           n::routing::journey::run_enter_exit{
               fr,  // NOLINT(cppcoreguidelines-slicing)
               fr.stop_range_.from_,
               static_cast<n::stop_idx_t>(fr.stop_range_.to_ - 1U)}}},
       .start_time_ = start_time,
       .dest_time_ = dest_time,
       .dest_ = to_l.get_location_idx(),
       .transfers_ = 0U},
      tt_location{from_l.get_location_idx(),
                  from_l.get_scheduled_location_idx()},
      tt_location{to_l.get_location_idx()}, cache, &blocked, false,
      osr_parameters{}, api::PedestrianProfileEnum::FOOT,
      api::ElevationCostsEnum::NONE, query.joinInterlinedLegs_, true,
      query.detailedLegs_, false, query.withScheduledSkippedStops_,
      config_.timetable_.value().max_matching_distance_, kMaxMatchingDistance,
      api_version, false, false, query.language_);

  // busz: the vehicles running the transport, while their positions are
  // fresh, each on the leg of its own trip (the only one where interlined
  // legs are joined), the one standing for it first and as `vehicle`.
  if (rt->vehicles_ != nullptr && !itinerary.legs_.empty()) {
    for (auto const* x : rt->vehicles_->all_for_run(r)) {
      auto v = busz::to_api(*x, tt_, rtt, tags_, query.language_);
      auto const own =
          std::ranges::find(itinerary.legs_, v.tripId_, &api::Leg::tripId_);
      auto& leg =
          own == end(itinerary.legs_) ? itinerary.legs_.front() : *own;
      if (!leg.vehicle_.has_value()) {
        leg.vehicle_ = v;
        leg.vehicles_.emplace();
      }
      leg.vehicles_->emplace_back(std::move(v));
    }
  }
  // busz: each leg's headsign is its trip's, not only what it shows at its
  // first stop; the pattern the trip runs, and its name.
  if (busz_patterns_ != nullptr && busz_layouts_ != nullptr) {
    for (auto& leg : itinerary.legs_) {
      if (!leg.tripId_.has_value()) {
        continue;
      }
      auto const [leg_run, t] = tags_.get_trip(tt_, rtt, *leg.tripId_);
      if (!leg_run.valid() || t == n::trip_idx_t::invalid()) {
        continue;
      }
      if (auto x = busz_patterns_->headsigns_.get(tt_, t, query.language_);
          !x.empty()) {
        leg.headsign_ = std::move(x);
      }
      if (auto const p = busz_patterns_->of_trip(t); p.has_value()) {
        leg.patternId_ = busz_patterns_->patterns_[*p].id_;
        if (auto const* name = busz_layouts_->name(*p); name != nullptr) {
          leg.patternName_ = *name;
        }
      }
    }
  }
  return itinerary;
}

}  // namespace motis::ep
