#pragma once

#include <optional>

#include "nigiri/types.h"

#include "motis/fwd.h"

namespace motis::busz {

// Stop bearings: the direction of travel of the road a stop serves, in
// degrees clockwise from north, from the stop_bearings.txt (stop_id,bearing)
// that feedprep writes into each prepared feed. A stop without one has
// none; never zero, which is north.
struct bearings {
  bearings(nigiri::timetable const&, tag_lookup const&, config const&);

  std::optional<double> get(nigiri::location_idx_t) const;

  nigiri::vector_map<nigiri::location_idx_t, float> bearing_;  // NaN: none
  unsigned count_{0U};
};

// to_place has no way to the data it is called for, so the bearings loaded
// for a timetable are looked up by the timetable. data registers them at
// load and takes them back when it goes.
void register_bearings(nigiri::timetable const*, bearings const*);
void unregister_bearings(nigiri::timetable const*);
std::optional<double> stop_bearing(nigiri::timetable const&,
                                   nigiri::location_idx_t);

}  // namespace motis::busz
