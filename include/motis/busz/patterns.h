#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "nigiri/types.h"

#include "motis/busz/headsigns.h"
#include "motis/fwd.h"
#include "motis/types.h"

namespace nigiri {
struct shapes_storage;
}  // namespace nigiri

namespace motis::busz {

// A route's pattern: one distinct ordered stop list its trips run. The id is
// the route's own followed by a hash of the stop ids, so it survives a
// reimport that leaves the stop list alone, and is the legacy server's
// variant id with the dataset's tag in front.
struct pattern {
  std::string id_{};
  nigiri::source_idx_t src_{};
  nigiri::route_id_idx_t route_{};
  std::vector<nigiri::location_idx_t> stops_{};

  // By first departure in the feed's own times, then trip id: a timetable's
  // rows.
  std::vector<nigiri::trip_idx_t> trips_{};
  nigiri::duration_t first_dep_{};  // the first trip's

  // What most trips say.
  bool direction_{false};
  nigiri::trip_idx_t headsign_trip_{};  // one with the headsign most have

  // A trip drawn by the shape most trips have, if any has one.
  std::optional<nigiri::trip_idx_t> shape_trip_{};
};

struct patterns {
  patterns(nigiri::timetable const&,
           tag_lookup const&,
           nigiri::shapes_storage const*,
           config const&);

  pattern const* find(std::string_view id) const;

  // A route's patterns: by direction, then most trips first.
  std::vector<std::uint32_t> const* of_route(nigiri::source_idx_t,
                                             nigiri::route_id_idx_t) const;

  // The pattern a trip runs, if it runs one.
  std::optional<std::uint32_t> of_trip(nigiri::trip_idx_t) const;

  headsigns headsigns_;
  std::vector<pattern> patterns_;
  hash_map<std::string, std::uint32_t> by_id_;
  hash_map<std::uint64_t, std::vector<std::uint32_t>> by_route_;
  hash_map<nigiri::trip_idx_t, std::uint32_t> by_trip_;
};

}  // namespace motis::busz
