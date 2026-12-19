#include "gtest/gtest.h"

#include <algorithm>
#include <filesystem>

#include "utl/init_from.h"

#include "geo/polyline_format.h"

#include "motis/busz/endpoints/rail_network.h"
#include "motis/busz/rail_network.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/import.h"

using namespace motis;

namespace {

// A line from Pécs by Pécsbánya-Rendező and Szabadságpuszta to Szentlőrinc,
// a branch off it at Pécsbánya-Rendező to Mohács, an express from Pécs to
// Szentlőrinc that stops at neither halt between, and a bus from Pécs to
// Mohács, which is no railway.
constexpr auto const kGTFS = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
MAV,MÁV,https://mav.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
P,Pécs,46.0656,18.2273,1,
P1,Pécs,46.0656,18.2273,0,P
R,Pécsbánya-Rendező,46.0680,18.2400,0,
S,Szabadságpuszta,46.0500,18.1500,0,
L,Szentlőrinc,46.0400,17.9900,0,
M,Mohács,45.9900,18.6800,0,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
LOCAL,MAV,S,,2
BRANCH,MAV,S,,2
EXPRESS,MAV,IC,,2
BUS,MAV,,Pécs-Mohács,3

# trips.txt
route_id,service_id,trip_id
LOCAL,X,T1
BRANCH,X,T2
EXPRESS,X,T3
BUS,X,T4

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
T1,10:00:00,10:00:00,P1,1
T1,10:05:00,10:05:00,R,2
T1,10:15:00,10:15:00,S,3
T1,10:25:00,10:25:00,L,4
T2,11:00:00,11:00:00,R,1
T2,11:30:00,11:30:00,M,2
T3,12:00:00,12:00:00,P1,1
T3,12:15:00,12:15:00,L,2
T4,13:00:00,13:00:00,P1,1
T4,14:00:00,14:00:00,M,2

# calendar_dates.txt
service_id,date,exception_type
X,20261217,1
)";

}  // namespace

TEST(busz, rail_network) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_rail", ec);

  auto const c = config{
      .timetable_ = config::timetable{.first_day_ = "2026-12-16",
                                      .num_days_ = 3,
                                      .datasets_ = {{"mav", {.path_ = kGTFS}}}},
      .street_routing_ = false};
  import(c, "test/data_busz_rail");
  auto d = data{"test/data_busz_rail", c};
  ASSERT_NE(nullptr, d.busz_rail_);

  auto const ep = utl::init_from<busz::ep::rail_network>(d).value();
  auto const res = ep("/api/busz/rail-network");

  // Pécs to Pécsbánya-Rendező, on to Szentlőrinc by Szabadságpuszta, and
  // the branch to Mohács: three lines meeting at Pécsbánya-Rendező. Neither
  // the express nor the bus adds one.
  ASSERT_EQ(3U, res.size());
  auto lines = std::vector<geo::polyline>{};
  for (auto const& x : res) {
    EXPECT_EQ(6, x.precision_);
    lines.push_back(geo::decode_polyline<6>(x.points_));
  }
  auto const has = [&](std::vector<geo::latlng> const& stations) {
    return std::ranges::any_of(lines, [&](geo::polyline const& l) {
      auto const same = [&](geo::polyline const& s) {
        return std::ranges::equal(l, s, [](geo::latlng const& a,
                                           geo::latlng const& b) {
          return geo::distance(a, b) < 1.0;
        });
      };
      auto reversed = stations;
      std::ranges::reverse(reversed);
      return same(stations) || same(reversed);
    });
  };
  auto const p = geo::latlng{46.0656, 18.2273};
  auto const r = geo::latlng{46.0680, 18.2400};
  auto const s = geo::latlng{46.0500, 18.1500};
  auto const l = geo::latlng{46.0400, 17.9900};
  auto const m = geo::latlng{45.9900, 18.6800};
  EXPECT_TRUE(has({p, r}));
  EXPECT_TRUE(has({r, s, l}));
  EXPECT_TRUE(has({r, m}));
}
