#pragma once

#include <vector>

#include "motis-api/motis-api.h"
#include "motis/fwd.h"

namespace nigiri {
struct shapes_storage;
}  // namespace nigiri

namespace motis::busz {

struct patterns;

// The railway as its trains run it: a line between every two stations a
// train runs between without a stop, drawn by the feed's shape where it has
// one and straight where it doesn't. A leg some other train runs with
// stations in between (an express past a halt) is left out, since that
// train's legs already draw it; drawn straight, it would cut a chord across
// the map. The legs are joined into the longest lines that meet no other at
// a station between, so the map gets hundreds of lines rather than
// thousands. Built once per timetable.
//
// The metro is kept apart, by route: each route's longest pattern as one
// line, then what its other patterns run besides (a branch, a depot run).
//
// The routes of a feed whose only trains are suburban ones (BKK's HÉV) have
// tracks no railway shares, and are kept by route as the metro is, among the
// railway's lines: they are the ones with a name. A suburban line of a
// railway's feed (MÁV's tram-train) shares its tracks, and is joined in with
// the rest.
struct rail_network {
  rail_network(nigiri::timetable const&,
               tag_lookup const&,
               nigiri::shapes_storage const*,
               patterns const&);

  std::vector<api::BuszRailLine> lines_;
  std::vector<api::BuszRailLine> metro_;
};

}  // namespace motis::busz
