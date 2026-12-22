#include "motis/busz/vehicle_api.h"

#include "fmt/core.h"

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

  // The next stop: the one ahead of it on the shape for a vehicle with its
  // own progress, else the first whose (predicted) time hasn't passed when
  // the position was taken, else the last.
  auto const at = std::chrono::time_point_cast<n::unixtime_t::duration>(
      v.timestamp_);
  auto next = static_cast<n::stop_idx_t>(fr.size() - 1U);
  if (v.next_stop_.has_value() && *v.next_stop_ < fr.size()) {
    next = *v.next_stop_;
  } else {
    for (auto i = n::stop_idx_t{0U}; i != fr.size(); ++i) {
      auto const ev = i == 0U ? n::event_type::kDep : n::event_type::kArr;
      if (fr[i].time(ev) >= at) {
        next = i;
        break;
      }
    }
  }

  auto const s = fr[next];
  auto const ev = next == fr.size() - 1U ? n::event_type::kArr
                                         : n::event_type::kDep;
  auto const& agency = s.get_provider(ev);
  out.tripId_ = tags.id(tt, s, ev);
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
  } else if (s.has_rt_data(ev)) {
    out.delay_ = std::chrono::duration_cast<std::chrono::seconds>(
                     s.time(ev) - s.scheduled_time(ev))
                     .count();
  }
  if (!out.vehicleType_.has_value()) {
    out.vehicleType_ = s.route_type(ev).and_then([](n::route_type_t const x) {
      return std::optional{static_cast<std::int64_t>(to_idx(x))};
    });
  }
  return out;
}

}  // namespace motis::busz
