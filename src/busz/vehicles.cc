#include "motis/busz/vehicles.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <tuple>
#include <utility>
#include <vector>

#include "fmt/core.h"

#include "geo/latlng.h"
#include "geo/polyline.h"

#include "utl/enumerate.h"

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

// A run's key in vehicles::by_run_: its scheduled transport's, else its
// realtime transport's, apart.
std::uint64_t run_key(n::rt::run const& r) {
  return r.is_scheduled()
             ? transport_key(r.t_)
             : (std::uint64_t{1U} << 63U) | std::uint64_t{to_idx(r.rt_)};
}

std::string trip_key(n::source_idx_t const src,
                     tr::TripDescriptor const& td) {
  return td.has_trip_id()
             ? fmt::format("{}\x1f{}\x1f{}", to_idx(src), td.trip_id(),
                           td.start_date())
             : std::string{};
}

// A fix further than this from the run's shape is taken to be off it.
constexpr auto const kMaxOffShape = 150.0;  // metres

// Stretches whose shapes pass within this of each other's distance from the
// fix are told apart by time: a road served both ways, or a loop.
constexpr auto const kSameDistance = 30.0;  // metres

// A fix this near a stop along the shape is taken to be at it.
constexpr auto const kAtStop = 30.0;  // metres

// How far a vehicle is along its run by its fix, against the timetable:
// the stretch between two stops whose shape passes nearest the fix (of
// those about as near, the one whose scheduled times are nearest the
// fix's), and how far along it. At a stop, it is late by however long
// after the scheduled departure it is still there, and never early: it
// waits for its time. Between two, by when the timetable has it pass the
// point: as far through the scheduled time between them as it is along
// the shape. Nothing when the fix is off the shape.
struct progress {
  n::stop_idx_t next_stop_;
  std::chrono::seconds delay_;
};
std::optional<progress> locate_by_timetable(n::timetable const& tt,
                                            n::rt_timetable const& rtt,
                                            n::shapes_storage const* shapes,
                                            vehicle const& v) {
  auto fr = n::rt::frun{tt, &rtt, *v.run_};
  fr.stop_range_ = {n::stop_idx_t{0U}, fr.size()};

  struct stretch {
    n::stop_idx_t from_, to_;
    double distance_;
    std::chrono::seconds gap_;
    double along_, length_;
  };
  auto const t = v.timestamp_;
  auto const sched = [&](n::stop_idx_t const i, n::event_type const ev) {
    return std::chrono::sys_seconds{fr[i].scheduled_time(ev)};
  };

  auto best = std::optional<stretch>{};
  auto stretches = std::vector<stretch>{};
  auto points = std::vector<geo::latlng>{};
  auto prev = std::optional<n::stop_idx_t>{};
  for (auto const stop : fr) {
    if (stop.is_cancelled()) {
      continue;
    }
    if (prev.has_value()) {
      points.clear();
      fr.for_each_shape_point(
          shapes, {*prev, static_cast<n::stop_idx_t>(stop.stop_idx_ + 1U)},
          [&](geo::latlng const& p) { points.push_back(p); });
      if (points.size() >= 2U) {
        auto const on = geo::distance_to_polyline(v.pos_, points);
        auto along = 0.0;
        auto length = 0.0;
        for (auto i = 1U; i < points.size(); ++i) {
          auto const d = geo::distance(points[i - 1U], points[i]);
          if (i - 1U < on.segment_idx_) {
            along += d;
          } else if (i - 1U == on.segment_idx_) {
            along += geo::distance(points[i - 1U], on.best_);
          }
          length += d;
        }
        auto const dep = sched(*prev, n::event_type::kDep);
        auto const arr = sched(stop.stop_idx_, n::event_type::kArr);
        stretches.push_back(stretch{
            .from_ = *prev,
            .to_ = stop.stop_idx_,
            .distance_ = on.distance_to_polyline_,
            .gap_ = t < dep   ? dep - t
                    : t > arr ? t - arr
                              : std::chrono::seconds{0},
            .along_ = along,
            .length_ = length});
      }
    }
    prev = stop.stop_idx_;
  }
  if (stretches.empty()) {
    return std::nullopt;
  }
  auto const nearest =
      std::ranges::min(stretches, {}, &stretch::distance_).distance_;
  if (nearest > kMaxOffShape) {
    return std::nullopt;
  }
  for (auto const& s : stretches) {
    if (s.distance_ <= nearest + kSameDistance &&
        (!best.has_value() ||
         std::pair{s.gap_, s.distance_} < std::pair{best->gap_, best->distance_})) {
      best = s;
    }
  }

  auto const last = static_cast<n::stop_idx_t>(fr.size() - 1U);
  auto const at_stop = [&](n::stop_idx_t const i) {
    auto const dep = i == last ? sched(i, n::event_type::kArr)
                               : sched(i, n::event_type::kDep);
    return progress{.next_stop_ = i,
                    .delay_ = std::max(std::chrono::seconds{0}, t - dep)};
  };
  if (best->along_ <= kAtStop) {
    return at_stop(best->from_);
  }
  if (best->length_ - best->along_ <= kAtStop) {
    return at_stop(best->to_);
  }
  auto const dep = sched(best->from_, n::event_type::kDep);
  auto const arr = sched(best->to_, n::event_type::kArr);
  auto const share = best->along_ / best->length_;
  auto const due =
      dep + std::chrono::seconds{static_cast<std::int64_t>(
                std::lround(share * static_cast<double>((arr - dep).count())))};
  return progress{.next_stop_ = best->to_, .delay_ = t - due};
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
    if (entity.has_trip_update() && entity.trip_update().has_vehicle()) {
      auto const& u = entity.trip_update();
      auto const& d = u.vehicle();
      if (auto key = trip_key(src, u.trip()); !key.empty()) {
        named_.insert_or_assign(
            std::move(key),
            named{.id_ = d.has_id() ? fmt::format("{}_{}", tag, d.id())
                                    : std::string{},
                  .license_plate_ = d.license_plate()});
      }
    }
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
    if (vp.has_current_stop_sequence()) {
      v.stop_sequence_ = vp.current_stop_sequence();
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
    v.trip_key_ = trip_key(src, td);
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

void vehicles::finish(n::timetable const& tt,
                      n::rt_timetable const& rtt,
                      n::shapes_storage const* shapes) {
  // A run with a fix isn't also drawn where its times put it.
  auto fixed = hash_set<std::uint64_t>{};
  for (auto const& v : vehicles_) {
    if (v.run_.has_value() && !v.estimated_) {
      fixed.emplace(run_key(*v.run_));
    }
  }
  std::erase_if(vehicles_, [&](vehicle const& v) {
    return v.estimated_ && fixed.contains(run_key(*v.run_));
  });

  for (auto i = std::size_t{0U}; i != vehicles_.size(); ++i) {
    rtree_.add(vehicles_[i].pos_, i);
    if (vehicles_[i].run_.has_value()) {
      by_run_[run_key(*vehicles_[i].run_)].push_back(i);
    }
  }

  for (auto& [_, run] : by_run_) {
    // Several reports of one run: an extra coach, a coupled set, a feed's
    // duplicate. The one its trip update names stands for it, then fixes
    // over estimates, the newer over the older.
    auto const is_named = [&](vehicle const& v) {
      auto const it = named_.find(v.trip_key_);
      return !v.trip_key_.empty() && it != end(named_) &&
             ((!it->second.id_.empty() && it->second.id_ == v.id_) ||
              (!it->second.license_plate_.empty() &&
               it->second.license_plate_ == v.license_plate_));
    };
    auto const rank = [&](std::size_t const i) {
      auto const& v = vehicles_[i];
      return std::tuple{is_named(v), !v.estimated_, v.timestamp_};
    };
    std::ranges::sort(run, std::greater<>{}, rank);

    // The run's realtime is one vehicle's: the one it names, or, if it
    // names none of them, none's for sure.
    auto const n_fixed = std::ranges::count_if(
        run, [&](std::size_t const i) { return !vehicles_[i].estimated_; });
    if (n_fixed < 2) {
      continue;
    }
    auto const named_one = is_named(vehicles_[run.front()]);
    for (auto const [k, i] : utl::enumerate(run)) {
      auto& v = vehicles_[i];
      if ((k == 0U && named_one) || v.estimated_) {
        continue;
      }
      v.own_progress_ = true;
      if (auto const p = locate_by_timetable(tt, rtt, shapes, v);
          p.has_value()) {
        v.delay_ = p->delay_;
        v.next_stop_ = p->next_stop_;
      }
    }
  }
}

vehicle const* vehicles::for_run(n::rt::run const& r) const {
  auto const it = by_run_.find(run_key(r));
  return it == end(by_run_) ? nullptr : &vehicles_[it->second.front()];
}

std::vector<vehicle const*> vehicles::all_for_run(
    n::rt::run const& r) const {
  auto out = std::vector<vehicle const*>{};
  if (auto const it = by_run_.find(run_key(r)); it != end(by_run_)) {
    for (auto const i : it->second) {
      out.push_back(&vehicles_[i]);
    }
  }
  return out;
}

}  // namespace motis::busz
