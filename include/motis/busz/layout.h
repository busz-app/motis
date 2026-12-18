#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "geo/latlng.h"

#include "nigiri/types.h"

#include "motis/fwd.h"
#include "motis/types.h"

namespace motis::busz {

struct patterns;

// How a pattern differs from the main path it is described against: where
// it starts and ends instead, the places it serves that the main path
// doesn't and the ones it leaves out. Served as facts, for the app to word.
struct variation {
  enum struct end_kind : std::uint8_t {
    kEarlier,  // before the main path's end on this side: it starts later /
               // turns back sooner, along the main path
    kBeyond,  // past the main path's end on this side: it starts before / runs
              // on past it
    kElsewhere
  };
  struct end {
    nigiri::location_idx_t stop_;
    end_kind kind_;
  };
  std::optional<end> start_, end_;
  std::vector<nigiri::location_idx_t> via_, skips_;
  bool loop_{false};
};

// A path a group offers to pick. A derived one is always one of the route's
// patterns; one from the overrides may be any route's, or none.
struct main_path {
  std::string id_{};
  std::optional<std::uint32_t> pattern_{};
  nigiri::source_idx_t src_{};
  nigiri::route_id_idx_t route_{};  // its colours
  std::string line_{};  // empty: the route's short name
  std::string name_{};  // empty: none
  std::vector<nigiri::location_idx_t> stops_{};
  std::vector<geo::latlng> polyline_{};  // empty: the pattern's
};

// A pattern whose departures a group's timetable lists, and how they are
// marked.
struct member {
  std::uint32_t pattern_{};
  // Only these of the pattern's trips. Empty: those no other member of the
  // group names.
  std::vector<nigiri::trip_idx_t> trips_{};
  std::string letter_{};  // empty: printed unmarked
  std::string note_{};  // from the overrides
  std::optional<variation> variation_{};  // derived
};

struct group {
  std::string id_{};
  std::vector<main_path> mains_{};
  std::vector<member> members_{};
};

struct route_layout {
  std::vector<group> groups_;
  std::vector<std::string> notes_;
  bool overridden_{false};
};

struct layouts {
  layouts(nigiri::timetable const&,
          tag_lookup const&,
          nigiri::shapes_storage const*,
          patterns const&,
          config const&);

  route_layout const* find(nigiri::source_idx_t, nigiri::route_id_idx_t) const;
  std::string const* name(std::uint32_t pattern) const;

  hash_map<std::uint64_t, route_layout> routes_;
  hash_map<std::uint32_t, std::string> names_;
};

// The layout derived from the feed alone: a group per direction, or one
// for a route that only runs loops; main paths the busiest pattern and any
// other running at least half as many trips to or from other ends; a letter
// for every other pattern, by first departure then stop list.
route_layout derive_layout(nigiri::timetable const&,
                           patterns const&,
                           std::vector<std::uint32_t> const& route_patterns);

}  // namespace motis::busz
