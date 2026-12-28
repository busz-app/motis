#include "gtest/gtest.h"

#include <string>
#include <vector>

#include "utl/init_from.h"

#include "motis/busz/endpoints/search.h"
#include "motis/busz/search.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/import.h"

using namespace date;
using namespace motis;

namespace {

// Two 4s, Pécs's and Budapest's, a 40 and a 3 to Kertváros in Pécs, IC 803
// from Pécs to Budapest, and Volánbusz's 1135/37 the same way and a 1/1 in
// each town, Budapest's the earlier.
constexpr auto const kGTFS = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest
BKK,BKK,https://bkk.hu,Europe/Budapest
MAV,MÁV,https://mav.hu,Europe/Budapest
VOLAN,Volánbusz,https://volanbusz.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
P1,Árkád,46.0727,18.2323,0,
P2,Kertváros,46.0560,18.2000,0,
B1,Deák Ferenc tér,47.4979,19.0540,0,
B2,Astoria,47.4935,19.0603,0,
PV,Pécs,46.0700,18.2200,0,
BV,Budapest-Déli,47.5000,19.0250,0,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
T4,TUKE,4,Uránváros - Mártírok útja,3
T40,TUKE,40,Főpályaudvar - Malomvölgyi út,3
T3,TUKE,3,Kertváros - Árkád,3
B4,BKK,4,,0
IC,MAV,IC,Pécs - Budapest,102
V1135,VOLAN,1135,Budapest - Pécs,200
VP,VOLAN,1,,3
VB,VOLAN,1,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,trip_short_name
T4,S,X4,Mártírok útja,
T40,S,X40,Malomvölgyi út,
T3,S,X3,Árkád,
B4,S,Y4,Astoria,
IC,S,Z803,Budapest-Déli,803 MECSEK InterCity
V1135,S,V37,Budapest,1135/37
VP,S,VP1,Kertváros,1/1
VB,S,VB1,Astoria,1/1

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
X4,10:00:00,10:00:00,P1,1
X4,10:10:00,10:10:00,P2,2
X40,10:00:00,10:00:00,P2,1
X40,10:10:00,10:10:00,P1,2
X3,10:00:00,10:00:00,P2,1
X3,10:10:00,10:10:00,P1,2
Y4,10:00:00,10:00:00,B1,1
Y4,10:05:00,10:05:00,B2,2
Z803,14:12:00,14:12:00,PV,1
Z803,17:05:00,17:05:00,BV,2
V37,15:00:00,15:00:00,P1,1
V37,18:30:00,18:30:00,B1,2
VP1,12:00:00,12:00:00,P1,1
VP1,12:10:00,12:10:00,P2,2
VB1,11:00:00,11:00:00,B1,1
VB1,11:10:00,11:10:00,B2,2

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

constexpr auto kPecs = "&place=46.0727,18.2323&time=2026-12-17T08:00:00Z";
constexpr auto kBudapest = "&place=47.4979,19.0402&time=2026-12-17T08:00:00Z";

}  // namespace

TEST(busz, fold) {
  EXPECT_EQ("kertvaros", busz::fold("Kertváros"));
  EXPECT_EQ("arpadteto oo uu", busz::fold("ÁRPÁDTETŐ õö ûü"));
}

TEST(busz, search) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_search", ec);

  auto c = config{
      .timetable_ = config::timetable{.first_day_ = "2026-12-16",
                                      .num_days_ = 3,
                                      .datasets_ = {{"hu", {.path_ = kGTFS}}}},
      .street_routing_ = false};
  import(c, "test/data_busz_search");
  auto d = data{"test/data_busz_search", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});

  auto const search = utl::init_from<busz::ep::search>(d).value();
  auto const routes = [&](std::string const& q) {
    auto out = std::vector<std::string>{};
    for (auto const& r : search("/api/busz/search?text=" + q).routes_) {
      out.push_back(r.id_);
    }
    return out;
  };

  // The exact number first, the nearest first among those, then the
  // numbers it begins.
  EXPECT_EQ((std::vector<std::string>{"hu_T4", "hu_B4", "hu_T40"}),
            routes(std::string{"4"} + kPecs));
  EXPECT_EQ((std::vector<std::string>{"hu_B4", "hu_T4", "hu_T40"}),
            routes(std::string{"4"} + kBudapest));

  // Long names, without their accents.
  EXPECT_EQ(std::vector<std::string>{"hu_T3"},
            routes(std::string{"kertvaros"} + kPecs));
  // 160 km off, Pécs's routes don't serve Budapest's Kertváros.
  EXPECT_TRUE(routes(std::string{"kertvaros"} + kBudapest).empty());

  {
    auto const res =
        search(std::string{"/api/busz/search?text=ic%20803"} + kBudapest);
    ASSERT_EQ(1U, res.trips_.size());
    auto const& t = res.trips_[0];
    EXPECT_EQ("20261217_14:12_hu_Z803", t.tripId_);
    EXPECT_EQ("803 MECSEK InterCity", t.tripShortName_);
    EXPECT_EQ("IC", t.routeShortName_);
    EXPECT_EQ("Pécs", t.from_.name_);
    EXPECT_EQ("Budapest-Déli", t.to_.name_);
    EXPECT_FALSE(res.places_.has_value());  // no geocoder here
  }
  EXPECT_EQ(
      1U,
      search(std::string{"/api/busz/search?text=803"} + kPecs).trips_.size());
  // Another category's number, and a train already arrived.
  EXPECT_TRUE(search(std::string{"/api/busz/search?text=Sz803"} + kPecs)
                  .trips_.empty());
  EXPECT_TRUE(search("/api/busz/search?text=803&time=2026-12-17T17:00:00Z")
                  .trips_.empty());

  // A bus by its whole number, not by the start of one.
  {
    auto const res =
        search(std::string{"/api/busz/search?text=1135/37"} + kPecs);
    ASSERT_EQ(1U, res.trips_.size());
    auto const& t = res.trips_[0];
    EXPECT_EQ("20261217_15:00_hu_V37", t.tripId_);
    EXPECT_EQ("1135/37", t.tripShortName_);
    EXPECT_EQ("1135", t.routeShortName_);
  }
  EXPECT_TRUE(search(std::string{"/api/busz/search?text=1135/3"} + kPecs)
                  .trips_.empty());

  // Of the buses with one number, those near the map first.
  auto const trips = [&](std::string const& q) {
    auto out = std::vector<std::string>{};
    for (auto const& t : search("/api/busz/search?text=" + q).trips_) {
      out.push_back(t.tripId_);
    }
    return out;
  };
  EXPECT_EQ((std::vector<std::string>{"20261217_12:00_hu_VP1",
                                      "20261217_11:00_hu_VB1"}),
            trips(std::string{"1/1"} + kPecs));
  EXPECT_EQ((std::vector<std::string>{"20261217_11:00_hu_VB1",
                                      "20261217_12:00_hu_VP1"}),
            trips(std::string{"1/1"} + kBudapest));
}
