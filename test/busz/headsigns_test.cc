#include "gtest/gtest.h"

#include <algorithm>
#include <string>
#include <vector>

#include "utl/init_from.h"

#include "motis/busz/endpoints/routes.h"
#include "motis/busz/headsigns.h"
#include "motis/busz/patterns.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/endpoints/stop_times.h"
#include "motis/endpoints/trip.h"
#include "motis/import.h"

using namespace date;
using namespace motis;

namespace {

// The 3's display changes at Árkád. The 24 shows one place all the way and
// is named after two. N names no headsign.
constexpr auto const kTuke = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
A,Uránváros,46.0658,18.1881
B,Árkád,46.0652,18.1985
C,Kertváros,46.0661,18.2245

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
R3,TUKE,3,,3
R24,TUKE,24,,3
RN,TUKE,900,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign
R3,S,H1,"Árkád ▶︎ Kertváros"
R24,S,H2,Árkád ▶︎ Fagyöngy utca
RN,S,H3,

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign
H1,10:00:00,10:00:00,A,1,Árkád
H1,10:05:00,10:05:00,B,2,Kertváros
H1,10:15:00,10:15:00,C,3,Kertváros
H2,11:00:00,11:00:00,A,1,Fagyöngy utca
H2,11:05:00,11:05:00,B,2,Fagyöngy utca
H2,11:15:00,11:15:00,C,3,Fagyöngy utca
H3,12:00:00,12:00:00,A,1,Árkád ▶︎ Kertváros
H3,12:05:00,12:05:00,B,2,Kertváros
H3,12:15:00,12:15:00,C,3,

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

// Without stop_headsign, like Volán's and MÁV's.
constexpr auto const kVolan = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
V,Volánbusz,https://volanbusz.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
A,Budapest,47.5,19.0
B,Balassagyarmat,48.0,19.3

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
R,V,1010,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign
R,S,V1,Budapest-M2-Rétság-Budapest-Balassagyarmat
R,S,V2,

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
V1,10:00:00,10:00:00,A,1
V1,12:00:00,12:00:00,B,2
V2,11:00:00,11:00:00,A,1
V2,13:00:00,13:00:00,B,2

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

}  // namespace

TEST(busz, join_places) {
  EXPECT_EQ("", busz::join_places({}));
  EXPECT_EQ("Árkád ▶︎ Kertváros",
            busz::join_places({"Árkád", "Árkád", "Kertváros"}));
  // Each place once, whatever is joined, and with the arrow's text glyph
  // or without.
  EXPECT_EQ("Csontváry utca ▶︎ Finn utca ▶︎ Uránváros",
            busz::join_places({"Csontváry utca ▶︎ Finn utca",
                               "Finn utca ▶ Uránváros", "", "Uránváros"}));
  EXPECT_EQ(
      "Uránváros (igény esetén Patacs)",
      busz::join_places({"Uránváros (igény esetén Patacs)", "Uránváros"}));
}

TEST(busz, headsigns) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_headsigns", ec);

  auto const c =
      config{.timetable_ =
                 config::timetable{.first_day_ = "2026-12-16",
                                   .num_days_ = 3,
                                   .datasets_ = {{"tuke", {.path_ = kTuke}},
                                                 {"volan", {.path_ = kVolan}}}},
             .street_routing_ = false};
  import(c, "test/data_busz_headsigns");
  auto d = data{"test/data_busz_headsigns", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});

  auto const trip_ep = utl::init_from<ep::trip>(d).value();
  auto const trip = [&](std::string const& id) {
    auto const res = trip_ep("/api/v6/trip?tripId=20261217_" + id);
    EXPECT_EQ(1U, res.legs_.size());
    return res.legs_.at(0).headsign_;
  };
  EXPECT_EQ("Árkád ▶︎ Kertváros", trip("10%3A00_tuke_H1"));
  EXPECT_EQ("Árkád ▶︎ Fagyöngy utca", trip("11%3A00_tuke_H2"));
  EXPECT_EQ("Árkád ▶︎ Kertváros", trip("12%3A00_tuke_H3"));
  EXPECT_EQ("Budapest-M2-Rétság-Budapest-Balassagyarmat",
            trip("10%3A00_volan_V1"));
  EXPECT_EQ("Balassagyarmat", trip("11%3A00_volan_V2"));  // its last stop

  // Only what differs from the displays is kept, and nothing of a feed
  // without any.
  EXPECT_EQ(2U, d.busz_patterns_->headsigns_.published_.size());

  auto const route = utl::init_from<busz::ep::route>(d).value();
  auto const pattern = [&](std::string const& id) {
    auto const res = route("/api/busz/route?id=" + id);
    EXPECT_EQ(1U, res.patterns_.size());
    return res.patterns_.at(0).headsign_;
  };
  EXPECT_EQ("Árkád ▶︎ Kertváros", pattern("tuke_R3"));
  EXPECT_EQ("Árkád ▶︎ Fagyöngy utca", pattern("tuke_R24"));
  EXPECT_EQ("Budapest-M2-Rétság-Budapest-Balassagyarmat", pattern("volan_R"));

  // A stop's departures still say what the bus shows there.
  auto const stop_times = utl::init_from<ep::stop_times>(d).value();
  auto const shown = [&](std::string const& stop) {
    auto out = std::vector<std::string>{};
    for (auto const& x :
         stop_times("/api/v6/stoptimes?stopId=" + stop +
                    "&time=2026-12-17T08:00:00Z&window=14400&n=10")
             .stopTimes_) {
      out.push_back(x.headsign_);
    }
    return out;
  };
  EXPECT_EQ(
      (std::vector<std::string>{"Árkád", "Fagyöngy utca", "Árkád ▶︎ Kertváros"}),
      shown("tuke_A"));
  EXPECT_EQ(
      (std::vector<std::string>{"Kertváros", "Fagyöngy utca", "Kertváros"}),
      shown("tuke_B"));
}
