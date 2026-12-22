#pragma once

#include <functional>
#include <string>
#include <string_view>

#include "nigiri/types.h"

namespace nigiri {
struct timetable;
}  // namespace nigiri

namespace motis::busz {

// Reads one file of a dataset (a zip, a folder or, in tests, the feed
// itself) for what the timetable doesn't keep. False when there is none.
bool read_feed_file(std::string const& dataset_path,
                    std::string const& file,
                    std::function<void(std::string_view)> const&);

struct feed_trip {
  nigiri::trip_idx_t trip_;
  std::string_view shape_id_, headsign_;  // empty: none
};

// Every row of a dataset's trips.txt whose trip is in the timetable. False
// when there is no such file.
bool read_feed_trips(nigiri::timetable const&,
                     nigiri::source_idx_t,
                     std::string const& dataset_path,
                     std::function<void(feed_trip const&)> const&);

}  // namespace motis::busz
