#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "nigiri/types.h"

#include "motis/fwd.h"
#include "motis/types.h"

namespace motis::busz {

// What to call a whole trip by: its trip_headsign. What the vehicle shows
// changes on the way ("Árkád", then "Kertváros"), and nigiri keeps only
// those displays (stop_headsign) where a trip has any, so the headsigns
// they replaced are read back from the dataset's trips.txt. Only datasets
// with a trip whose display changes are read.
struct headsigns {
  headsigns(nigiri::timetable const&, tag_lookup const&, config const&);

  // The trip's trip_headsign. Without one, the places its displays name,
  // each once and in order, joined like feedprep's; empty when it shows
  // nothing.
  std::string get(nigiri::timetable const&,
                  nigiri::trip_idx_t,
                  nigiri::lang_t const&) const;

  // Only those that aren't what the trip shows all the way.
  hash_map<nigiri::trip_idx_t, std::string> published_;
};

// The places several displays name, each once and in order, joined with
// " ▶︎ ". A display may name several, joined the same way.
std::string join_places(std::vector<std::string_view> const& displays);

}  // namespace motis::busz
