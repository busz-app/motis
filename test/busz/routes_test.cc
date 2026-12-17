#include "gtest/gtest.h"

#include <algorithm>

#include "utl/init_from.h"

#ifdef NO_DATA
#undef NO_DATA
#endif
#include "gtfsrt/gtfs-realtime.pb.h"

#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"

#include "motis/busz/endpoints/routes.h"
#include "motis/busz/patterns.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/endpoints/stop_times.h"
#include "motis/import.h"

using namespace std::chrono_literals;
using namespace date;
using namespace motis;
namespace n = nigiri;
namespace tr = transit_realtime;

namespace {

// The 2 runs A-B-C twice and C-B-A once, and turns at B once; the 3, of
// another agency, stops at B too.
constexpr auto const kGTFS = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest
OTHER,Other,https://example.com,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
A,Uránváros,46.0658,18.1881,0,
B,Mecsek Áruház,46.0652,18.1985,0,
C,Főpályaudvar,46.0661,18.2245,0,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type,route_color,route_text_color
R2,TUKE,2,Uránváros - Főpályaudvar,3,0055A5,FFFFFF
R3,OTHER,3,,3,,

# trips.txt
route_id,service_id,trip_id,trip_headsign,direction_id
R2,S,T2,Főpályaudvar,0
R2,S,T1,Főpályaudvar,0
R2,S,T3,Uránváros,1
R2,S,T4,Mecsek Áruház,0
R3,S,X1,Uránváros,0

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
T1,10:00:00,10:00:00,A,1
T1,10:05:00,10:05:00,B,2
T1,10:15:00,10:15:00,C,3
T2,11:00:00,11:00:00,A,1
T2,11:05:00,11:05:00,B,2
T2,11:15:00,11:15:00,C,3
T3,12:00:00,12:00:00,C,1
T3,12:10:00,12:10:00,B,2
T3,12:15:00,12:15:00,A,3
T4,13:00:00,13:00:00,A,1
T4,13:05:00,13:05:00,B,2
X1,10:20:00,10:20:00,C,1
X1,10:30:00,10:30:00,B,2
X1,10:35:00,10:35:00,A,3

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

// 10:00 in Pécs is 09:00 UTC in December.
date::sys_seconds at(int const h, int const m) {
  return date::sys_days{2026_y / December / 17} + std::chrono::hours{h - 1} +
         std::chrono::minutes{m};
}

}  // namespace

TEST(busz, routes) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_routes", ec);

  auto const c = config{
      .timetable_ = config::timetable{.first_day_ = "2026-12-16",
                                      .num_days_ = 3,
                                      .datasets_ = {{"tuke", {.path_ = kGTFS}}}},
      .street_routing_ = false};
  import(c, "test/data_busz_routes");
  auto d = data{"test/data_busz_routes", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});
  ASSERT_NE(nullptr, d.busz_patterns_);

  // T1 runs three minutes late.
  auto tu = tr::FeedMessage{};
  tu.mutable_header()->set_gtfs_realtime_version("2.0");
  tu.mutable_header()->set_timestamp(static_cast<std::uint64_t>(
      at(10, 3).time_since_epoch().count()));
  {
    auto& u = *tu.add_entity()->mutable_trip_update();
    tu.mutable_entity(0)->set_id("tu");
    u.mutable_trip()->set_trip_id("T1");
    u.mutable_trip()->set_start_date("20261217");
    auto& s = *u.add_stop_time_update();
    s.set_stop_sequence(1);
    s.mutable_departure()->set_delay(180);
  }
  ASSERT_EQ(1U, n::rt::gtfsrt_update_msg(*d.tt_, *d.rt_->rtt_,
                                         n::source_idx_t{0}, "tuke", tu)
                    .total_entities_success_);

  {
    auto const routes = utl::init_from<busz::ep::routes>(d).value();
    auto const all = routes("/api/busz/routes");
    ASSERT_EQ(2U, all.size());

    auto const tuke = routes("/api/busz/routes?agency=TUKE");
    ASSERT_EQ(1U, tuke.size());
    auto const& r = tuke.front();
    EXPECT_EQ("tuke_R2", r.id_);
    EXPECT_EQ("2", r.shortName_);
    EXPECT_EQ("Uránváros - Főpályaudvar", r.longName_);
    EXPECT_EQ(api::ModeEnum::BUS, r.mode_);
    EXPECT_EQ(3, r.routeType_);
    EXPECT_EQ("0055a5", r.color_);
    EXPECT_EQ("TUKE", r.agencyId_);
    EXPECT_EQ("Tüke Busz", r.agencyName_);
  }

  {
    // The legacy server's ids, with the dataset's tag in front; direction
    // 0 first, the busiest first.
    auto const route = utl::init_from<busz::ep::route>(d).value();
    auto const res = route("/api/busz/route?id=tuke_R2");
    EXPECT_EQ("tuke_R2", res.route_.id_);
    ASSERT_EQ(3U, res.patterns_.size());

    auto const& main = res.patterns_[0];
    EXPECT_EQ("tuke_R2-726abf1d", main.id_);
    EXPECT_EQ(0, main.directionId_);
    EXPECT_EQ("Főpályaudvar", main.headsign_);
    EXPECT_EQ(2, main.tripCount_);
    ASSERT_EQ(3U, main.stops_.size());
    EXPECT_EQ("tuke_A", main.stops_[0].stopId_);
    EXPECT_EQ("Főpályaudvar", main.stops_[2].name_);
    EXPECT_EQ(3, main.polyline_.length_);

    EXPECT_EQ("tuke_R2-bcfd80d6", res.patterns_[1].id_);
    EXPECT_EQ(1, res.patterns_[1].tripCount_);
    EXPECT_EQ("tuke_R2-604b1f1d", res.patterns_[2].id_);
    EXPECT_EQ(1, res.patterns_[2].directionId_);
    EXPECT_EQ("Uránváros", res.patterns_[2].headsign_);

    EXPECT_ANY_THROW(route("/api/busz/route?id=tuke_R9"));
    EXPECT_ANY_THROW(route("/api/busz/route?id=nope"));
  }

  {
    auto const timetable =
        utl::init_from<busz::ep::pattern_timetable>(d).value();
    auto const res = timetable(
        "/api/busz/pattern-timetable?id=tuke_R2-726abf1d&date=2026-12-17");
    EXPECT_EQ("2026-12-17", res.date_);
    ASSERT_EQ(3U, res.stops_.size());
    ASSERT_EQ(2U, res.trips_.size());

    auto const& t1 = res.trips_[0];
    EXPECT_EQ("20261217_10:00_tuke_T1", t1.tripId_);
    EXPECT_TRUE(t1.realTime_);
    EXPECT_FALSE(t1.cancelled_);
    ASSERT_EQ(3U, t1.times_.size());
    EXPECT_EQ(at(10, 0), t1.times_[0].scheduledTime_.time_);
    EXPECT_EQ(at(10, 15), t1.times_[2].scheduledTime_.time_);
    ASSERT_TRUE(t1.times_[0].time_.has_value());
    EXPECT_EQ(at(10, 3), t1.times_[0].time_->time_);

    auto const& t2 = res.trips_[1];
    EXPECT_EQ("20261217_11:00_tuke_T2", t2.tripId_);
    EXPECT_FALSE(t2.realTime_);
    EXPECT_FALSE(t2.times_[0].time_.has_value());

    EXPECT_TRUE(timetable("/api/busz/pattern-timetable"
                          "?id=tuke_R2-726abf1d&date=2026-12-18")
                    .trips_.empty());
    EXPECT_ANY_THROW(timetable(
        "/api/busz/pattern-timetable?id=tuke_R2-726abf1d&date=17.12.2026"));
  }

  {
    // The 2's departures at Mecsek Áruház all day, and not the 3's.
    auto const stop_times = utl::init_from<ep::stop_times>(d).value();
    auto const all = stop_times(
        "/api/v6/stoptimes?stopId=tuke_B&time=2026-12-16T23:00:00Z"
        "&window=86400");
    auto const only_2 = stop_times(
        "/api/v6/stoptimes?stopId=tuke_B&time=2026-12-16T23:00:00Z"
        "&window=86400&routeId=tuke_R2");
    EXPECT_GT(all.stopTimes_.size(), only_2.stopTimes_.size());
    ASSERT_EQ(3U, only_2.stopTimes_.size());  // T4 ends there
    for (auto const& st : only_2.stopTimes_) {
      EXPECT_EQ("tuke_R2", st.routeId_);
    }
  }
}
