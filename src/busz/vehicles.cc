#include "motis/busz/vehicles.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "fmt/core.h"

#include "geo/latlng.h"

#include "nigiri/logging.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "gtfsrt/gtfs-realtime.pb.h"

#include "busz.pb.h"

#include "motis/types.h"

namespace n = nigiri;
namespace tr = transit_realtime;

namespace motis::busz {

namespace {

std::uint64_t transport_key(n::transport const t) {
  return (static_cast<std::uint64_t>(to_idx(t.t_idx_)) << 32U) |
         static_cast<std::uint64_t>(to_idx(t.day_));
}

std::optional<bool> wheelchair(tr::VehicleDescriptor const& d) {
  if (!d.has_wheelchair_accessible()) {
    return std::nullopt;
  }
  switch (d.wheelchair_accessible()) {
    case tr::VehicleDescriptor_WheelchairAccessible_WHEELCHAIR_ACCESSIBLE:
      return true;
    case tr::VehicleDescriptor_WheelchairAccessible_WHEELCHAIR_INACCESSIBLE:
      return false;
    default: return std::nullopt;
  }
}

// Where a run's times put it at `t`, and which way it is heading: at a stop
// while it waits there, or along the shape between two, by the share of
// the time between them that has passed. Nothing when the run has no
// realtime data or has arrived at its last stop.
struct estimate {
  geo::latlng pos_{};
  std::optional<double> bearing_{};
};
std::optional<estimate> place(n::timetable const& tt,
                              n::rt_timetable const& rtt,
                              n::shapes_storage const* shapes,
                              n::rt::run const& r,
                              n::unixtime_t const t) {
  auto fr = n::rt::frun{tt, &rtt, r};
  if (!fr.is_rt()) {
    return std::nullopt;
  }
  fr.stop_range_ = {n::stop_idx_t{0U}, fr.size()};

  auto prev = std::optional<n::rt::run_stop>{};
  for (auto const stop : fr) {
    if (stop.is_cancelled()) {
      continue;
    }
    if (!prev.has_value()) {
      if (t < stop.time(n::event_type::kDep)) {
        return estimate{.pos_ = stop.pos()};  // yet to leave the first stop
      }
      prev = stop;
      continue;
    }

    auto const dep = prev->time(n::event_type::kDep);
    auto const arr = stop.time(n::event_type::kArr);
    if (t < arr) {
      auto points = std::vector<geo::latlng>{};
      fr.for_each_shape_point(
          shapes,
          {prev->stop_idx_, static_cast<n::stop_idx_t>(stop.stop_idx_ + 1U)},
          [&](geo::latlng const& p) { points.push_back(p); });
      auto length = 0.0;
      for (auto i = 1U; i < points.size(); ++i) {
        length += geo::distance(points[i - 1U], points[i]);
      }
      auto const share =
          arr <= dep ? 0.0
                     : std::clamp(static_cast<double>((t - dep).count()) /
                                      static_cast<double>((arr - dep).count()),
                                  0.0, 1.0);
      auto left = share * length;
      for (auto i = 1U; i < points.size(); ++i) {
        auto const& a = points[i - 1U];
        auto const& b = points[i];
        auto const d = geo::distance(a, b);
        if (left <= d || i + 1U == points.size()) {
          auto const f = d == 0.0 ? 0.0 : std::min(left / d, 1.0);
          return estimate{
              .pos_ = {a.lat_ + (b.lat_ - a.lat_) * f,
                       a.lng_ + (b.lng_ - a.lng_) * f},
              .bearing_ = d == 0.0 ? std::nullopt
                                   : std::optional{geo::bearing(a, b)}};
        }
        left -= d;
      }
      return estimate{.pos_ = prev->pos()};
    }
    if (t < stop.time(n::event_type::kDep)) {
      return estimate{.pos_ = stop.pos()};  // waiting at this stop
    }
    prev = stop;
  }
  return std::nullopt;
}

}  // namespace

void vehicles::add(n::timetable const& tt,
                   n::rt_timetable const& rtt,
                   n::shapes_storage const* shapes,
                   n::source_idx_t const src,
                   std::string_view const tag,
                   tr::FeedMessage const& msg,
                   std::chrono::sys_seconds const now,
                   std::chrono::seconds const max_age) {
  auto const message_time = std::chrono::sys_seconds{
      std::chrono::seconds{msg.header().timestamp()}};
  auto const today = std::chrono::floor<date::days>(message_time);

  for (auto const& entity : msg.entity()) {
    if (!entity.has_vehicle()) {
      continue;
    }
    auto const& vp = entity.vehicle();
    auto const estimated = !vp.has_position();
    if (estimated && !vp.has_trip()) {
      continue;
    }

    auto const timestamp =
        vp.has_timestamp()
            ? std::chrono::sys_seconds{std::chrono::seconds{vp.timestamp()}}
            : message_time;
    if (now - timestamp > max_age) {
      continue;
    }

    auto v = vehicle{
        .src_ = src,
        .id_ = fmt::format("{}_{}", tag,
                           vp.vehicle().has_id() ? vp.vehicle().id()
                                                 : entity.id()),
        .pos_ = {vp.position().latitude(), vp.position().longitude()},
        .timestamp_ = estimated ? now : timestamp,
        .stop_id_ = vp.stop_id(),
        .label_ = vp.vehicle().label(),
        .license_plate_ = vp.vehicle().license_plate(),
        .wheelchair_accessible_ = wheelchair(vp.vehicle())};
    if (vp.position().has_bearing()) {
      v.bearing_ = vp.position().bearing();
    }
    if (vp.position().has_speed()) {
      v.speed_ = vp.position().speed();
    }
    if (vp.has_current_status() && vp.has_stop_id()) {
      v.current_status_ = static_cast<int>(vp.current_status());
    }
    if (vp.has_occupancy_status()) {
      v.occupancy_ =
          tr::VehiclePosition_OccupancyStatus_Name(vp.occupancy_status());
    }

    if (vp.vehicle().HasExtension(::busz::vehicle)) {
      auto const& ext = vp.vehicle().GetExtension(::busz::vehicle);
      v.model_ = ext.vehicle_model();
      if (ext.has_vehicle_type()) {
        v.vehicle_type_ = ext.vehicle_type();
      }
      if (ext.has_air_conditioned()) {
        v.air_conditioned_ = ext.air_conditioned();
      }
      if (ext.has_deviated()) {
        v.deviated_ = ext.deviated();
      }
      if (ext.has_assignment()) {
        v.assignment_ = static_cast<int>(ext.assignment());
      }
    }

    auto const& td = vp.trip();
    if (td.has_route_id()) {
      v.route_ = tt.route_ids_[src].ids_.find(td.route_id());
    }

    // Without a trip id, nigiri resolves a run only from all of route,
    // direction, start date and start time, and rejects anything less.
    auto const resolvable =
        td.has_trip_id() || (td.has_route_id() && td.has_direction_id() &&
                             td.has_start_date() && td.has_start_time());
    if (vp.has_trip() && resolvable) {
      try {
        auto const [r, _] = n::rt::gtfsrt_resolve_run(
            today, tt, &rtt, src, vp.trip(),
            std::string_view{vp.trip().trip_id()});
        if (r.valid()) {
          v.run_ = r;
        }
      } catch (std::exception const& e) {
        n::log(n::log_lvl::debug, "busz.vehicles",
               "could not resolve vehicle {} (tag={}): {}", v.id_, tag,
               e.what());
      }
    }

    // In service while it runs a trip, unless rttransit says it doesn't:
    // then the trip it names is not one it is running.
    if (vp.vehicle().HasExtension(::busz::vehicle) &&
        vp.vehicle().GetExtension(::busz::vehicle).has_in_service() &&
        !vp.vehicle().GetExtension(::busz::vehicle).in_service()) {
      v.run_.reset();
    }
    v.in_service_ = v.run_.has_value();

    if (estimated) {
      if (!v.run_.has_value()) {
        continue;
      }
      auto const e =
          place(tt, rtt, shapes, *v.run_,
                std::chrono::time_point_cast<n::unixtime_t::duration>(now));
      if (!e.has_value()) {
        continue;
      }
      v.pos_ = e->pos_;
      v.bearing_ = e->bearing_;
      v.estimated_ = true;
    }

    vehicles_.emplace_back(std::move(v));
  }
}

void vehicles::finish() {
  // A run with a fix isn't also drawn where its times put it.
  auto fixed = hash_set<std::uint64_t>{};
  auto const run_key = [](n::rt::run const& r) {
    return r.is_scheduled()
               ? transport_key(r.t_)
               : (std::uint64_t{1U} << 63U) | std::uint64_t{to_idx(r.rt_)};
  };
  for (auto const& v : vehicles_) {
    if (v.run_.has_value() && !v.estimated_) {
      fixed.emplace(run_key(*v.run_));
    }
  }
  std::erase_if(vehicles_, [&](vehicle const& v) {
    return v.estimated_ && fixed.contains(run_key(*v.run_));
  });

  for (auto i = std::size_t{0U}; i != vehicles_.size(); ++i) {
    auto const& v = vehicles_[i];
    rtree_.add(v.pos_, i);
    if (!v.run_.has_value()) {
      continue;
    }

    // Two reports of one run (a feed's duplicate, a coupled set): a fix
    // stands for it over an estimate, and the newer over the older.
    auto const keep = [&](auto& map, auto const key) {
      auto const [it, inserted] = map.emplace(key, i);
      auto const& kept = vehicles_[it->second];
      if (!inserted && std::pair{!kept.estimated_, kept.timestamp_} <
                           std::pair{!v.estimated_, v.timestamp_}) {
        it->second = i;
      }
    };
    if (v.run_->is_scheduled()) {
      keep(by_transport_, transport_key(v.run_->t_));
    } else {
      keep(by_rt_transport_, to_idx(v.run_->rt_));
    }
  }
}

vehicle const* vehicles::for_run(n::rt::run const& r) const {
  if (r.is_scheduled()) {
    if (auto const it = by_transport_.find(transport_key(r.t_));
        it != end(by_transport_)) {
      return &vehicles_[it->second];
    }
  }
  if (r.is_rt()) {
    if (auto const it = by_rt_transport_.find(to_idx(r.rt_));
        it != end(by_rt_transport_)) {
      return &vehicles_[it->second];
    }
  }
  return nullptr;
}

}  // namespace motis::busz
