#include "motis/busz/map_fix.h"

#include <algorithm>
#include <ranges>
#include <utility>

#include "geo/polyline.h"

#include "nigiri/rt/frun.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

// A fix further than this from a stretch's shape is taken to be off it.
constexpr auto const kMaxOffShape = 150.0;  // metres

// Stretches whose shapes pass within this of each other's distance from the
// fix are told apart by time: a road served both ways, or a loop.
constexpr auto const kSameDistance = 30.0;  // metres

// How far a stretch's times may be from the fix's for it to be considered.
constexpr auto const kNearInTime = std::chrono::seconds{15 * 60};

// The slowest a vehicle is taken to cover the rest of the way to its next
// stop, when it doesn't report a faster speed.
double min_speed(n::clasz const c) {  // metres per second
  switch (c) {
    case n::clasz::kBus:
    case n::clasz::kCoach:
    case n::clasz::kTram:
    case n::clasz::kShip:
    case n::clasz::kOther: return 5.0;
    default: return 12.0;
  }
}

}  // namespace

std::optional<fix> locate(n::timetable const& tt,
                          n::rt_timetable const* rtt,
                          n::shapes_storage const* shapes,
                          vehicle const& v) {
  if (!v.run_.has_value()) {
    return std::nullopt;
  }

  auto fr = n::rt::frun{tt, rtt, *v.run_};
  fr.stop_range_ = {n::stop_idx_t{0U}, fr.size()};

  // Every stretch between two stops still served, with how far its shape
  // passes from the fix and how far its times are from the fix's.
  struct candidate {
    n::stop_idx_t from_, to_;
    double distance_;
    std::chrono::seconds gap_;
  };
  auto candidates = std::vector<candidate>{};
  auto points = std::vector<geo::latlng>{};
  auto const shape = [&](n::stop_idx_t const from, n::stop_idx_t const to) {
    points.clear();
    fr.for_each_shape_point(shapes,
                            {from, static_cast<n::stop_idx_t>(to + 1U)},
                            [&](geo::latlng const& p) { points.push_back(p); });
    return geo::distance_to_polyline(v.pos_, points);
  };
  // Shapes are measured only for stretches due within kNearInTime of the
  // fix, or for all of them if none is.
  auto stretches = std::vector<candidate>{};
  auto prev = std::optional<n::rt::run_stop>{};
  for (auto const stop : fr) {
    if (stop.is_cancelled()) {
      continue;
    }
    if (prev.has_value()) {
      auto const dep =
          std::chrono::sys_seconds{prev->time(n::event_type::kDep)};
      auto const arr = std::chrono::sys_seconds{stop.time(n::event_type::kArr)};
      stretches.push_back(
          candidate{.from_ = prev->stop_idx_,
                    .to_ = stop.stop_idx_,
                    .distance_ = 0.0,
                    .gap_ = v.timestamp_ < dep   ? dep - v.timestamp_
                            : v.timestamp_ > arr ? v.timestamp_ - arr
                                                 : std::chrono::seconds{0}});
    }
    prev = stop;
  }
  auto const any_near_in_time = std::ranges::any_of(
      stretches, [](candidate const& c) { return c.gap_ <= kNearInTime; });
  for (auto& c : stretches) {
    if (!any_near_in_time || c.gap_ <= kNearInTime) {
      c.distance_ = shape(c.from_, c.to_).distance_to_polyline_;
      candidates.push_back(c);
    }
  }
  if (candidates.empty()) {
    return std::nullopt;
  }

  // Of the stretches passing about as near the fix as the nearest one does,
  // the one whose times are nearest the fix's; by time alone when the fix is
  // off the shape.
  auto const nearest =
      std::ranges::min(candidates, {}, &candidate::distance_).distance_;
  auto const near = [&](candidate const& c) {
    return nearest > kMaxOffShape || c.distance_ <= nearest + kSameDistance;
  };
  auto const& best = std::ranges::min(
      candidates | std::views::filter(near), {}, [](candidate const& c) {
        return std::pair{c.gap_, c.distance_};
      });

  auto out = fix{.run_ = fr};
  auto& cur = out.current_;
  cur.from_ = best.from_;
  cur.to_ = best.to_;
  cur.arrival_ = std::chrono::sys_seconds{fr[best.to_].time(n::event_type::kArr)};
  auto const on_shape = shape(best.from_, best.to_);

  out.points_.push_back(v.pos_);
  if (on_shape.distance_to_polyline_ > 1.0) {
    out.points_.push_back(on_shape.best_);
  }
  out.points_.insert(
      end(out.points_),
      begin(points) + static_cast<std::ptrdiff_t>(
                          std::min(on_shape.segment_idx_ + 1U, points.size())),
      end(points));
  if (out.points_.size() < 2U) {
    out.points_.push_back(out.points_.back());
  }

  // The predicted arrival, unless the rest of the way takes longer: the
  // predictions are to the minute, and may be behind the vehicle.
  auto const speed =
      std::max(v.speed_.value_or(0.0), min_speed(fr.get_clasz()));
  cur.departure_ = v.timestamp_;
  cur.arrival_ = std::max(
      cur.arrival_,
      cur.departure_ + std::chrono::seconds{static_cast<std::int64_t>(
                           geo::length(out.points_) / speed) +
                       1});

  // The later stretches, pushed back until one starts after the one before
  // it ends.
  auto end = cur.arrival_;
  auto last = fr[cur.to_];
  for (auto i = static_cast<n::stop_idx_t>(cur.to_ + 1U); i < fr.size(); ++i) {
    auto const stop = fr[i];
    if (stop.is_cancelled()) {
      continue;
    }
    auto const dep = std::chrono::sys_seconds{last.time(n::event_type::kDep)};
    auto const arr = std::chrono::sys_seconds{stop.time(n::event_type::kArr)};
    if (dep >= end) {
      break;
    }
    auto const pushed = stretch{.from_ = last.stop_idx_,
                                .to_ = stop.stop_idx_,
                                .departure_ = end,
                                .arrival_ = std::max(arr, end + (arr - dep))};
    out.later_.push_back(pushed);
    end = pushed.arrival_;
    last = stop;
  }
  return out;
}

void draw_from(fix const& f, n::stop_idx_t const from, api::TripSegment& s) {
  auto const draw = [&](stretch const& x) {
    s.departure_.time_ = x.departure_;
    s.arrival_.time_ = x.arrival_;
    s.realTime_ = true;
  };
  if (from == f.current_.from_) {
    draw(f.current_);
    return;
  }
  for (auto const& x : f.later_) {
    if (x.from_ == from) {
      draw(x);
      return;
    }
  }
}

}  // namespace motis::busz
