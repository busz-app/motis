#include "motis/busz/vehicle_api.h"

#include <algorithm>
#include <vector>

#include "fmt/core.h"

#include "nigiri/loader/gtfs/stop_seq_number_encoding.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "motis/busz/vehicles.h"
#include "motis/tag_lookup.h"
#include "motis/timetable/clasz_to_mode.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

// The API version whose mode names /api/busz/ answers with.
constexpr auto kApiVersion = 6U;

std::optional<api::BuszVehicleStatusEnum> to_status(std::optional<int> s) {
  if (!s.has_value()) {
    return std::nullopt;
  }
  switch (*s) {  // transit_realtime::VehiclePosition::VehicleStopStatus
    case 0: return api::BuszVehicleStatusEnum::INCOMING_AT;
    case 1: return api::BuszVehicleStatusEnum::STOPPED_AT;
    case 2: return api::BuszVehicleStatusEnum::IN_TRANSIT_TO;
    default: return std::nullopt;
  }
}

std::optional<api::BuszAssignmentEnum> to_assignment(std::optional<int> a) {
  if (!a.has_value()) {
    return std::nullopt;
  }
  switch (*a) {  // busz::VehicleDescriptor::Assignment
    case 1: return api::BuszAssignmentEnum::MATCHED;
    case 2: return api::BuszAssignmentEnum::VERIFIED;
    default: return std::nullopt;
  }
}

n::event_type first_event(n::stop_idx_t const i, n::stop_idx_t const first) {
  return i == first ? n::event_type::kDep : n::event_type::kArr;
}

// The stop of its trip the feed says the vehicle is at or on its way to, if
// what it says holds up: the stop it names has to be one the trip calls at.
// Its sequence picks between two calls there, else the one nearer in time
// does. A sequence alone does too, but for 0, which some feeds fill in for
// not knowing.
std::optional<n::stop_idx_t> reported_stop(
    vehicle const& v,
    n::timetable const& tt,
    n::rt::frun const& fr,
    n::interval<n::stop_idx_t> const trip,
    n::unixtime_t const at) {
  if (v.estimated_) {
    return std::nullopt;  // without a fix, the feed can't know
  }

  auto by_sequence = std::optional<n::stop_idx_t>{};
  if (v.stop_sequence_.has_value() && fr.is_scheduled()) {
    auto const numbers = n::loader::gtfs::stop_seq_number_range{
        {tt.trip_stop_seq_numbers_[fr[trip.from_].get_trip_idx(
            n::event_type::kDep)]},
        static_cast<n::stop_idx_t>(trip.size())};
    auto i = trip.from_;
    for (auto it = begin(numbers); it != end(numbers) && i != trip.to_;
         ++it, ++i) {
      if (*it == *v.stop_sequence_ && !fr[i].is_cancelled()) {
        by_sequence = i;
        break;
      }
    }
  }
  if (v.stop_id_.empty()) {
    return v.stop_sequence_ == 0U ? std::nullopt : by_sequence;
  }

  auto const named = tt.find(n::location_id{v.stop_id_, v.src_});
  if (!named.has_value()) {
    return std::nullopt;
  }
  auto const station = [&](n::location_idx_t const l) {
    auto const p = tt.locations_.parents_[l];
    return p == n::location_idx_t::invalid() ? l : p;
  };
  auto calls = std::vector<n::stop_idx_t>{};
  auto const find_calls = [&](auto&& is_there) {
    for (auto i = trip.from_; i != trip.to_; ++i) {
      if (!fr[i].is_cancelled() &&
          (is_there(fr[i].get_location_idx()) ||
           is_there(fr[i].get_scheduled_location_idx()))) {
        calls.push_back(i);
      }
    }
  };
  find_calls([&](n::location_idx_t const l) { return l == *named; });
  if (calls.empty()) {  // another platform of the station
    find_calls([&](n::location_idx_t const l) {
      return station(l) == station(*named);
    });
  }
  if (calls.empty()) {
    return std::nullopt;
  }
  if (by_sequence.has_value() &&
      std::ranges::find(calls, *by_sequence) != end(calls)) {
    return by_sequence;
  }
  return std::ranges::min(calls, {}, [&](n::stop_idx_t const i) {
    auto const t = fr[i].time(first_event(i, trip.from_));
    return t < at ? at - t : t - at;
  });
}

}  // namespace

api::BuszVehicle to_api(vehicle const& v,
                        n::timetable const& tt,
                        n::rt_timetable const* rtt,
                        tag_lookup const& tags,
                        n::lang_t const& lang) {
  auto timestamp = openapi::date_time_t{};
  timestamp.time_ = v.timestamp_;  // to the second, not the minute

  auto const opt_str = [](std::string const& s) {
    return s.empty() ? std::nullopt : std::optional{s};
  };

  auto out = api::BuszVehicle{};
  out.id_ = v.id_;
  out.label_ = opt_str(v.label_);
  out.licensePlate_ = opt_str(v.license_plate_);
  out.lat_ = v.pos_.lat();
  out.lon_ = v.pos_.lng();
  out.bearing_ = v.bearing_;
  out.speed_ = v.speed_;
  out.timestamp_ = timestamp;
  out.currentStatus_ = to_status(v.current_status_);
  if (!v.stop_id_.empty()) {
    out.stopId_ = fmt::format("{}_{}", tags.get_tag(v.src_), v.stop_id_);
  }
  out.occupancy_ = v.occupancy_;
  out.wheelchairAccessible_ = v.wheelchair_accessible_;
  out.model_ = opt_str(v.model_);
  out.vehicleType_ = v.vehicle_type_.transform(
      [](int const x) { return static_cast<std::int64_t>(x); });
  out.airConditioned_ = v.air_conditioned_;
  out.deviated_ = v.deviated_;
  out.inService_ = v.in_service_;
  out.assignment_ = to_assignment(v.assignment_);
  out.estimated_ = v.estimated_;

  if (!v.run_.has_value()) {
    if (v.route_.has_value()) {
      auto const& routes = tt.route_ids_[v.src_];
      auto const r = *v.route_;
      auto const& agency = tt.providers_[routes.route_id_provider_[r]];
      out.routeId_ = fmt::format("{}_{}", tags.get_tag(v.src_),
                                 routes.ids_.get(r));
      out.routeShortName_ =
          std::string{tt.translate(lang, routes.route_id_short_names_[r])};
      out.routeColor_ = n::to_str(routes.route_id_colors_[r].color_);
      out.routeTextColor_ = n::to_str(routes.route_id_colors_[r].text_color_);
      out.agencyId_ =
          std::string{tt.strings_.try_get(agency.id_).value_or("?")};
      out.agencyName_ = std::string{tt.translate(lang, agency.name_)};
      if (!out.vehicleType_.has_value()) {
        out.vehicleType_ = to_idx(routes.route_id_type_[r]);
      }
    }
    return out;
  }

  auto fr = n::rt::frun{tt, rtt, *v.run_};
  fr.stop_range_.from_ = 0U;
  fr.stop_range_.to_ = fr.size();
  if (fr.size() == 0U) {
    return out;
  }

  // Of a transport running several trips one after the other, its own.
  auto trip = n::interval{n::stop_idx_t{0U}, fr.size()};
  if (fr.is_scheduled()) {
    trip = trip.intersect(v.run_->stop_range_);
    if (trip.size() == 0U) {
      return out;
    }
  }

  // The next stop: the one ahead of it on the shape for a vehicle with its
  // own progress, else the one the feed reports, else the first whose
  // (predicted) time hasn't passed when the position was taken, else the
  // last. The time alone is wrong for an early bus: it has left stops whose
  // time is still to come.
  auto const at = std::chrono::time_point_cast<n::unixtime_t::duration>(
      v.timestamp_);
  auto const last = static_cast<n::stop_idx_t>(trip.to_ - 1U);
  auto next = last;
  if (v.next_stop_.has_value() && *v.next_stop_ < fr.size()) {
    next = *v.next_stop_;
  } else if (auto const x = reported_stop(v, tt, fr, trip, at);
             x.has_value()) {
    next = *x;
  } else {
    for (auto i = trip.from_; i != trip.to_; ++i) {
      if (fr[i].time(first_event(i, trip.from_)) >= at) {
        next = i;
        break;
      }
    }
  }

  auto const s = fr[next];
  // At its trip's end, still on that trip and not on the one it goes on as.
  auto const event_at = [&](n::stop_idx_t const i) {
    return i == last || i + 1U == fr.size() ? n::event_type::kArr
                                            : n::event_type::kDep;
  };
  auto const ev = event_at(next);
  auto const& agency = s.get_provider(ev);
  out.tripId_ = fr.is_scheduled() ? tags.id(tt, s, ev)
                                  : tags.id(tt, fr[0], n::event_type::kDep);
  out.routeId_ = tags.route_id(s, ev);
  out.mode_ = to_mode(s.get_clasz(ev), kApiVersion);
  out.routeShortName_ = std::string{s.route_short_name(ev, lang)};
  out.routeColor_ = n::to_str(s.get_route_color(ev).color_);
  out.routeTextColor_ = n::to_str(s.get_route_color(ev).text_color_);
  out.agencyId_ = std::string{tt.strings_.try_get(agency.id_).value_or("?")};
  out.agencyName_ = std::string{tt.translate(lang, agency.name_)};
  out.headsign_ = std::string{s.direction(lang, ev)};
  if (v.own_progress_) {
    // The run's realtime is another vehicle's.
    out.delay_ = v.delay_.transform(
        [](std::chrono::seconds const d) { return d.count(); });
    out.delayEstimated_ = v.delay_.has_value();
  } else {
    // A stop it has just left may have no realtime any more: the first with
    // any from there on.
    for (auto i = next; i <= last; ++i) {
      if (fr[i].has_rt_data(event_at(i))) {
        out.delay_ = std::chrono::duration_cast<std::chrono::seconds>(
                         fr[i].delay(event_at(i)))
                         .count();
        break;
      }
    }
  }
  if (!out.vehicleType_.has_value()) {
    out.vehicleType_ = s.route_type(ev).and_then([](n::route_type_t const x) {
      return std::optional{static_cast<std::int64_t>(to_idx(x))};
    });
  }
  return out;
}

}  // namespace motis::busz
