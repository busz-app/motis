#pragma once

#include "nigiri/types.h"

#include "motis-api/motis-api.h"
#include "motis/fwd.h"

namespace motis::busz {

struct vehicle;

// The vehicle as the API serves it. For one in service, the trip's fields
// are those of its next stop, the way `stoptimes` fills a departure's.
api::BuszVehicle to_api(vehicle const&,
                        nigiri::timetable const&,
                        nigiri::rt_timetable const*,
                        tag_lookup const&,
                        nigiri::lang_t const&);

}  // namespace motis::busz
