#include "motis/busz/vehicles.h"

#include "fmt/core.h"

#include "nigiri/logging.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "gtfsrt/gtfs-realtime.pb.h"

#include "busz.pb.h"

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

}  // namespace

void vehicles::add(n::timetable const& tt,
                   n::rt_timetable const& rtt,
                   n::source_idx_t const src,
                   std::string_view const tag,
                   tr::FeedMessage const& msg,
                   std::chrono::sys_seconds const now,
                   std::chrono::seconds const max_age) {
  auto const message_time = std::chrono::sys_seconds{
      std::chrono::seconds{msg.header().timestamp()}};
  auto const today = std::chrono::floor<date::days>(message_time);

  for (auto const& entity : msg.entity()) {
    if (!entity.has_vehicle() || !entity.vehicle().has_position()) {
      continue;
    }
    auto const& vp = entity.vehicle();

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
        .timestamp_ = timestamp,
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

    vehicles_.emplace_back(std::move(v));
  }
}

void vehicles::finish() {
  for (auto i = std::size_t{0U}; i != vehicles_.size(); ++i) {
    auto const& v = vehicles_[i];
    rtree_.add(v.pos_, i);
    if (!v.run_.has_value()) {
      continue;
    }

    // Two reports of one run (a feed's duplicate, a coupled set): the
    // newer position stands for it.
    auto const keep = [&](auto& map, auto const key) {
      auto const [it, inserted] = map.emplace(key, i);
      if (!inserted && vehicles_[it->second].timestamp_ < v.timestamp_) {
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
