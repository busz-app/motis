#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "geo/box.h"
#include "geo/latlng.h"

#include "nigiri/rt/run.h"
#include "nigiri/types.h"

#include "motis/fwd.h"
#include "motis/point_rtree.h"

namespace transit_realtime {
class FeedMessage;
}  // namespace transit_realtime

namespace motis::busz {

// One vehicle as its dataset's VehiclePositions feed last reported it.
struct vehicle {
  nigiri::source_idx_t src_{};
  std::string id_{};  // the feed's vehicle id, prefixed with the tag

  // The run it is on, resolved like a TripUpdate's trip descriptor; none
  // when it names no trip or one the timetable doesn't have.
  std::optional<nigiri::rt::run> run_{};

  // The route it names, kept for a vehicle without a run: one that names
  // no trip, or a trip the timetable doesn't have.
  std::optional<nigiri::route_id_idx_t> route_{};

  geo::latlng pos_{};
  std::optional<double> bearing_{}, speed_{};
  std::chrono::sys_seconds timestamp_{};

  std::optional<int> current_status_{};  // VehicleStopStatus
  std::string stop_id_{};  // the feed's own, without the tag
  std::optional<std::uint32_t> stop_sequence_{};  // of the same stop
  std::optional<std::string> occupancy_{};

  std::string label_{}, license_plate_{};
  std::optional<bool> wheelchair_accessible_{};

  // busz.VehicleDescriptor, rttransit's extension.
  std::string model_{};
  std::optional<int> vehicle_type_{};
  std::optional<bool> air_conditioned_{}, deviated_{};
  bool in_service_{false};
  std::optional<int> assignment_{};  // busz::VehicleDescriptor::Assignment

  bool estimated_{false};

  // Its trip descriptor's dataset, trip id and start date, which a trip
  // update naming this vehicle shares; empty without a trip id.
  std::string trip_key_{};

  // On a run it shares with another vehicle, for one the run's trip update
  // doesn't name: the run's realtime is the other vehicle's, so its delay
  // is estimated from where it is on the shape against the timetable, and
  // its next stop is the one ahead of it there. Both stay unset when it is
  // off the shape.
  bool own_progress_{false};
  std::optional<std::chrono::seconds> delay_{};
  std::optional<nigiri::stop_idx_t> next_stop_{};
};

// The vehicles of every dataset, rebuilt with the realtime timetable each
// round: a run's index into it is only valid against that timetable.
struct vehicles {
  // Reads the vehicle entities of one feed's message, and the vehicle each
  // of its trip updates names. Runs resolve against
  // `rtt`, so call it once every TripUpdate of the round is applied, for
  // ADDED trips to be known. Positions older than `max_age` are skipped.
  // A vehicle sent without a position, on a run with realtime data, is
  // placed where the run's times put it at `now`, along its shape, and
  // marked estimated; one on a run without realtime data is skipped.
  void add(nigiri::timetable const&,
           nigiri::rt_timetable const&,
           nigiri::shapes_storage const*,
           nigiri::source_idx_t,
           std::string_view tag,
           transit_realtime::FeedMessage const&,
           std::chrono::sys_seconds now,
           std::chrono::seconds max_age);

  // Indexes what was added, and gives every vehicle on a run with several
  // fixes but the one its trip update names its own progress. Call once,
  // after the last add().
  void finish(nigiri::timetable const&,
              nigiri::rt_timetable const&,
              nigiri::shapes_storage const*);

  // The vehicle standing for a run: the one its trip update names, else
  // the newest fix, else the newest estimate.
  vehicle const* for_run(nigiri::rt::run const&) const;

  // Every vehicle on a run, the one standing for it first.
  std::vector<vehicle const*> all_for_run(nigiri::rt::run const&) const;

  template <typename Fn>
  void find(geo::box const& b, Fn&& fn) const {
    rtree_.find(b, [&](geo::latlng const&, std::size_t const i) {
      fn(vehicles_[i]);
    });
  }

  std::size_t size() const { return vehicles_.size(); }

  // The vehicle a trip update names, by vehicle::trip_key_.
  struct named {
    std::string id_{}, license_plate_{};
  };

  std::vector<vehicle> vehicles_;
  std::unordered_map<std::string, named> named_;
  std::unordered_map<std::uint64_t, std::vector<std::size_t>> by_run_;
  point_rtree<std::size_t> rtree_;
};

}  // namespace motis::busz
