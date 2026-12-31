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

namespace {

// The M1 with a shape, its way back without one and on other platforms, a
// train turning short at Oktogon, a fast one past it, and one on to the
// depot from there. The M2 shares the M1's stretch from Deák to Oktogon and
// has no colour. Two suburban lines from Astoria to the depot's stop, one on
// by the same track to Mexikói út, and back from the depot's other platform,
// which no station joins to the first; no other train runs in the feed.
constexpr auto const kMetro = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
BKK,BKK,https://bkk.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
D,Deák Ferenc tér,47.4970,19.0540,1,
D1,Deák Ferenc tér,47.4971,19.0540,0,D
D2,Deák Ferenc tér,47.4969,19.0540,0,D
O,Oktogon,47.5050,19.0630,1,
O1,Oktogon,47.5051,19.0630,0,O
O2,Oktogon,47.5049,19.0630,0,O
M,Mexikói út,47.5120,19.0800,1,
M1,Mexikói út,47.5121,19.0800,0,M
M2,Mexikói út,47.5119,19.0800,0,M
G,Depot,47.5150,19.0600,0,
G2,Depot,47.5152,19.0600,0,
A,Astoria,47.4940,19.0600,0,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type,route_color
5100,BKK,M1,,1,FFD800
5200,BKK,M2,,1,
H8,BKK,H8,,109,ED6E86
H9,BKK,H9,,109,

# trips.txt
route_id,service_id,trip_id,direction_id,shape_id
5100,X,A1,0,yellow
5100,X,A2,1,
5100,X,A3,0,
5100,X,A4,0,
5100,X,A5,0,
5200,X,B1,0,
H8,X,C1,0,pink
H8,X,C2,1,
H9,X,E1,0,short

# shapes.txt
shape_id,shape_pt_lat,shape_pt_lon,shape_pt_sequence
yellow,47.4971,19.0540,1
yellow,47.5030,19.0550,2
yellow,47.5051,19.0630,3
yellow,47.5121,19.0800,4
pink,47.4940,19.0600,1
pink,47.5000,19.0650,2
pink,47.5150,19.0600,3
pink,47.5120,19.0800,4
short,47.4940,19.0600,1
short,47.5000,19.0650,2
short,47.5150,19.0600,3

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
A1,10:00:00,10:00:00,D1,1
A1,10:05:00,10:05:00,O1,2
A1,10:10:00,10:10:00,M1,3
A2,11:00:00,11:00:00,M2,1
A2,11:05:00,11:05:00,O2,2
A2,11:10:00,11:10:00,D2,3
A3,12:00:00,12:00:00,D1,1
A3,12:05:00,12:05:00,O1,2
A4,13:00:00,13:00:00,D1,1
A4,13:08:00,13:08:00,M1,2
A5,14:00:00,14:00:00,D1,1
A5,14:05:00,14:05:00,O1,2
A5,14:10:00,14:10:00,G,3
B1,10:00:00,10:00:00,A,1
B1,10:03:00,10:03:00,D1,2
B1,10:08:00,10:08:00,O1,3
C1,10:00:00,10:00:00,A,1
C1,10:20:00,10:20:00,G,2
C1,10:30:00,10:30:00,M1,3
C2,11:00:00,11:00:00,G2,1
C2,11:20:00,11:20:00,A,2
E1,12:00:00,12:00:00,A,1
E1,12:20:00,12:20:00,G,2

# calendar_dates.txt
service_id,date,exception_type
X,20261217,1
)";

}  // namespace

TEST(busz, metro_network) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_metro", ec);

  auto const c =
      config{.timetable_ =
                 config::timetable{.first_day_ = "2026-12-16",
                                   .num_days_ = 3,
                                   .datasets_ = {{"bkk", {.path_ = kMetro}}}},
             .street_routing_ = false};
  import(c, "test/data_busz_metro");
  auto d = data{"test/data_busz_metro", c};

  auto const ep = utl::init_from<busz::ep::rail_network>(d).value();

  // Whether x is the line through these, one way or the other.
  auto const is = [](api::BuszRailLine const& x,
                     std::vector<geo::latlng> const& points) {
    auto const line = geo::decode_polyline<6>(x.points_);
    auto const same = [&](std::vector<geo::latlng> const& s) {
      return std::ranges::equal(line, s,
                                [](geo::latlng const& a, geo::latlng const& b) {
                                  return geo::distance(a, b) < 1.0;
                                });
    };
    auto reversed = points;
    std::ranges::reverse(reversed);
    return same(points) || same(reversed);
  };

  // The railway: the suburban lines alone, each by its shape and once, the
  // stretch the two share in both.
  auto const railway = ep("/api/busz/rail-network");
  ASSERT_EQ(2U, railway.size());
  EXPECT_EQ("bkk_H8", railway[0].routeId_);
  EXPECT_EQ("H8", railway[0].routeShortName_);
  EXPECT_EQ("ed6e86", railway[0].routeColor_);
  EXPECT_TRUE(is(railway[0], {{47.4940, 19.0600},
                              {47.5000, 19.0650},
                              {47.5150, 19.0600},
                              {47.5120, 19.0800}}));
  EXPECT_EQ("bkk_H9", railway[1].routeId_);
  EXPECT_FALSE(railway[1].routeColor_.has_value());
  EXPECT_TRUE(is(railway[1],
                 {{47.4940, 19.0600}, {47.5000, 19.0650}, {47.5150, 19.0600}}));

  auto const metro = ep("/api/busz/rail-network?modes=SUBWAY");
  ASSERT_EQ(3U, metro.size());

  // The M1 from end to end once, by its shape; to the depot apart.
  EXPECT_EQ("bkk_5100", metro[0].routeId_);
  EXPECT_EQ("M1", metro[0].routeShortName_);
  EXPECT_EQ("ffd800", metro[0].routeColor_);
  EXPECT_TRUE(is(metro[0], {{47.4971, 19.0540},
                            {47.5030, 19.0550},
                            {47.5051, 19.0630},
                            {47.5121, 19.0800}}));
  EXPECT_EQ("bkk_5100", metro[1].routeId_);
  EXPECT_TRUE(is(metro[1], {{47.5050, 19.0630}, {47.5150, 19.0600}}));

  // The M2 whole, along the M1 too.
  EXPECT_EQ("bkk_5200", metro[2].routeId_);
  EXPECT_FALSE(metro[2].routeColor_.has_value());
  EXPECT_TRUE(is(metro[2],
                 {{47.4940, 19.0600}, {47.4970, 19.0540}, {47.5050, 19.0630}}));

  EXPECT_ANY_THROW(ep("/api/busz/rail-network?modes=RAIL"));
  EXPECT_ANY_THROW(ep("/api/busz/rail-network?modes=SUBWAY,RAIL"));
}
