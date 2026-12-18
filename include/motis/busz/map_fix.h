#pragma once

#include <chrono>
#include <deque>
#include <optional>
#include <vector>

#include "geo/box.h"
#include "geo/latlng.h"

#include "nigiri/rt/run.h"
#include "nigiri/shapes_storage.h"
#include "nigiri/timetable.h"

#include "motis-api/motis-api.h"
#include "motis/busz/vehicles.h"
#include "motis/types.h"

namespace motis::busz {

// A stretch of a run between two stops, with the times it is drawn at.
struct stretch {
  nigiri::stop_idx_t from_, to_;
  std::chrono::sys_seconds departure_, arrival_;
};

// Where /map/trips draws a run whose vehicle has a fresh fix: from the fix,
// at the fix's time, along the shape to the next stop, arriving no sooner
// than the rest of the way allows. The run's later stretches start no
// sooner than the one before them ends, so the vehicle is drawn once.
struct fix {
  nigiri::rt::run run_{};  // the whole run
  stretch current_{};  // from the fix to the next stop
  std::vector<geo::latlng> points_{};  // from the fix to the next stop
  std::vector<stretch> later_{};  // the later stretches it pushes back
};

// Places a vehicle on its run: on the stretch between two stops whose shape
// passes nearest its fix or about as near, the one whose times are nearest
// the fix's; by time alone when the fix is off the shape.
std::optional<fix> locate(nigiri::timetable const&,
                          nigiri::rt_timetable const*,
                          nigiri::shapes_storage const*,
                          vehicle const&);

// Sets the times of the segment from the given stop to the fix's, which are
// to the second, if the fix changes them.
void draw_from(fix const&, nigiri::stop_idx_t from, api::TripSegment&);

// Replaces, in /map/trips' stop pairs, the stretches of each run with a
// fresh fix: those its vehicle has passed are dropped, the one it is on is
// drawn from the fix, and later ones point at the fix for their times. The
// pairs point into the returned fixes.
template <typename StopPair>
std::deque<fix> apply_fixes(nigiri::timetable const& tt,
                            nigiri::rt_timetable const* rtt,
                            nigiri::shapes_storage const* shapes,
                            vehicles const& vs,
                            nigiri::interval<nigiri::unixtime_t> const time,
                            geo::box const& area,
                            std::vector<StopPair>& pairs) {
  auto fixes = std::deque<fix>{};
  auto by_vehicle = hash_map<vehicle const*, fix const*>{};
  for (auto& p : pairs) {
    auto const* v = vs.for_run(p.r_);
    if (v == nullptr || v->estimated_) {
      continue;
    }
    auto const [it, inserted] = by_vehicle.try_emplace(v, nullptr);
    if (inserted) {
      if (auto f = locate(tt, rtt, shapes, *v); f.has_value()) {
        it->second = &fixes.emplace_back(std::move(*f));
      }
    }
    p.fix_ = it->second;
  }

  // Passed, or the one it is on: the latter is added back from the fix.
  std::erase_if(pairs, [](StopPair const& p) {
    return p.fix_ != nullptr &&
           p.r_.stop_range_.from_ + p.to_ <= p.fix_->current_.to_;
  });

  for (auto const& f : fixes) {
    auto box = geo::box{};
    for (auto const& p : f.points_) {
      box.extend(p);
    }
    auto const active = nigiri::interval{
        std::chrono::floor<nigiri::unixtime_t::duration>(
            f.current_.departure_),
        std::chrono::ceil<nigiri::unixtime_t::duration>(f.current_.arrival_) +
            nigiri::i32_minutes{1}};
    if (box.overlaps(area) && active.overlaps(time)) {
      pairs.push_back(StopPair{.r_ = f.run_,
                               .from_ = f.current_.from_,
                               .to_ = f.current_.to_,
                               .fix_ = &f});
    }
  }
  return fixes;
}

}  // namespace motis::busz
