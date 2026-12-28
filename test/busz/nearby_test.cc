#include "gtest/gtest.h"

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "fmt/format.h"

#include "utl/init_from.h"

#ifdef NO_DATA
#undef NO_DATA
#endif
#include "gtfsrt/gtfs-realtime.pb.h"

#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"

#include "motis/busz/endpoints/nearby.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/endpoints/map/stops.h"
#include "motis/import.h"

using namespace std::chrono_literals;
using namespace date;
using namespace motis;
namespace n = nigiri;
namespace tr = transit_realtime;

namespace {

// P is 45 m from the centre, Q 345 m and Z 3.3 km. The 1 leaves P every
// 20 minutes for Z, passing Q, and turns once from Q signed otherwise; the
// 5 leaves Q once, at noon. The 7 only sets down at P: once at its end,
// once on its way to Q, where it ends. Past Z, it only sets down at V and
// ends at W.
constexpr auto const kGTFS = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
P,Petőfi utca,46.0700,18.2000,0,
Q,Quittner tér,46.0727,18.2000,0,
Z,Zsolnay,46.1000,18.2000,0,
V,Vince utca,46.1100,18.2000,0,
W,Wass utca,46.1130,18.2000,0,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type,route_color,route_text_color
R1,TUKE,1,Petőfi utca - Zsolnay,3,2fb457,FFFFFF
R5,TUKE,5,,3,,
R7,TUKE,7,,3,E3000F,ffffff

# trips.txt
route_id,service_id,trip_id,trip_headsign
R1,S,A1,Zsolnay
R1,S,A2,Zsolnay
R1,S,A3,Zsolnay
R1,S,B1,Zalom
R5,S,C1,Zsolnay
R7,S,D1,Petőfi utca
R7,S,E1,Quittner tér
R7,S,F1,Wass utca

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,pickup_type
A1,10:00:00,10:00:00,P,1,0
A1,10:02:00,10:02:00,Q,2,0
A1,10:10:00,10:10:00,Z,3,0
A2,10:20:00,10:20:00,P,1,0
A2,10:22:00,10:22:00,Q,2,0
A2,10:30:00,10:30:00,Z,3,0
A3,10:40:00,10:40:00,P,1,0
A3,10:42:00,10:42:00,Q,2,0
A3,10:50:00,10:50:00,Z,3,0
B1,10:05:00,10:05:00,Q,1,0
B1,10:12:00,10:12:00,Z,2,0
C1,12:00:00,12:00:00,Q,1,0
C1,12:08:00,12:08:00,Z,2,0
D1,09:50:00,09:50:00,Z,1,0
D1,10:15:00,10:15:00,P,2,0
E1,09:55:00,09:55:00,Z,1,0
E1,10:11:00,10:11:00,P,2,1
E1,10:13:00,10:13:00,Q,3,0
F1,11:00:00,11:00:00,Z,1,0
F1,11:05:00,11:05:00,V,2,1
F1,11:08:00,11:08:00,W,3,0

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
S,20261218,1

# stop_bearings.txt
stop_id,bearing
P,90
)";

constexpr auto kCenter = "center=46.0696,18.2000&time=2026-12-17T08:00:00Z";

std::string hhmm(openapi::date_time_t const& t) {
  // UTC; Pécs is an hour ahead in December.
  return date::format("%H:%M", std::chrono::floor<std::chrono::minutes>(*t));
}

}  // namespace

TEST(busz, nearby) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_nearby", ec);

  auto const c =
      config{.timetable_ =
                 config::timetable{.first_day_ = "2026-12-16",
                                   .num_days_ = 4,
                                   .datasets_ = {{"tuke", {.path_ = kGTFS}}}},
             .street_routing_ = false};
  import(c, "test/data_busz_nearby");
  auto d = data{"test/data_busz_nearby", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});

  auto const nearby_lines = utl::init_from<busz::ep::nearby_lines>(d).value();
  auto const nearby_stops = utl::init_from<busz::ep::nearby_stops>(d).value();
  auto const lines_at = [&](std::string const& q) {
    auto out = std::vector<std::pair<std::string, std::string>>{};
    for (auto const& l : nearby_lines("/api/busz/nearby/lines?" + q)) {
      out.emplace_back(l.routeShortName_ + " " + l.headsign_, l.stop_.name_);
    }
    return out;
  };

  // Each line at the nearest stop it boards at, the one leaving first
  // first: the 1 at P, not again at Q, but its turn at Q, signed apart;
  // the 5 although P has more departures. The 7 boards nowhere.
  EXPECT_EQ((std::vector<std::pair<std::string, std::string>>{
                {"1 Zsolnay", "Petőfi utca"},
                {"1 Zalom", "Quittner tér"},
                {"5 Zsolnay", "Quittner tér"}}),
            lines_at(kCenter));

  // Within 70 minutes, the 5 doesn't leave; 5 km is cut to 1 km, so Z is
  // never near.
  EXPECT_EQ((std::vector<std::pair<std::string, std::string>>{
                {"1 Zsolnay", "Petőfi utca"}, {"1 Zalom", "Quittner tér"}}),
            lines_at(std::string{kCenter} + "&window=4200&radius=5000"));

  {
    // To the end of the service day: today's three, not tomorrow's.
    auto const all =
        nearby_lines(std::string{"/api/busz/nearby/lines?"} + kCenter + "&n=0");
    ASSERT_EQ(3U, all.size());
    EXPECT_EQ(3U, all[0].departures_.size());
    EXPECT_EQ("tuke_R1", all[0].routeId_);
    EXPECT_EQ("tuke_P", all[0].stop_.stopId_);
    EXPECT_EQ(90.0, all[0].stop_.bearing_);
    EXPECT_NEAR(44.5, all[0].distance_, 1.0);
    EXPECT_EQ(1U, nearby_lines(std::string{"/api/busz/nearby/lines?"} +
                               kCenter + "&n=1")[0]
                      .departures_.size());
  }

  // A1 leaves P ten minutes late: the turn at Q, at 10:05, now leaves
  // first.
  auto tu = tr::FeedMessage{};
  tu.mutable_header()->set_gtfs_realtime_version("2.0");
  tu.mutable_header()->set_timestamp(1797498000U);  // 2026-12-17 09:00Z
  {
    auto& e = *tu.add_entity();
    e.set_id("tu");
    auto& u = *e.mutable_trip_update();
    u.mutable_trip()->set_trip_id("A1");
    u.mutable_trip()->set_start_date("20261217");
    auto& s = *u.add_stop_time_update();
    s.set_stop_sequence(1);
    s.mutable_departure()->set_delay(600);
  }
  ASSERT_EQ(1U, n::rt::gtfsrt_update_msg(*d.tt_, *d.rt_->rtt_,
                                         n::source_idx_t{0}, "tuke", tu)
                    .total_entities_success_);
  {
    auto const lines =
        nearby_lines(std::string{"/api/busz/nearby/lines?"} + kCenter);
    ASSERT_EQ(3U, lines.size());
    EXPECT_EQ("Zalom", lines[0].headsign_);
    auto const& a1 = lines[1].departures_.front();
    EXPECT_EQ("20261217_10:00_tuke_A1", a1.tripId_);
    EXPECT_EQ("09:00", hhmm(a1.scheduledTime_));
    ASSERT_TRUE(a1.time_.has_value());
    EXPECT_EQ("09:10", hhmm(*a1.time_));
    EXPECT_TRUE(a1.realTime_);
    EXPECT_FALSE(a1.cancelled_);
    EXPECT_FALSE(lines[1].departures_[1].realTime_);
  }

  {
    // Every stop anything calls at, nearest first, with what happens there
    // as stoptimes lists it: the 7 setting down at P, and ending there.
    auto const stops = nearby_stops(std::string{"/api/busz/nearby/stops?"} +
                                    kCenter + "&radius=5000&n=3");
    ASSERT_EQ(2U, stops.size());
    EXPECT_EQ("tuke_P", stops[0].place_.stopId_);
    EXPECT_EQ(90.0, stops[0].place_.bearing_);
    EXPECT_EQ("tuke_Q", stops[1].place_.stopId_);
    EXPECT_FALSE(stops[1].place_.bearing_.has_value());

    auto trips = std::vector<std::string>{};
    for (auto const& t : stops[0].stopTimes_) {
      trips.push_back(t.tripId_);
      if (t.tripId_ == "20261217_09:55_tuke_E1") {
        EXPECT_EQ(api::PickupDropoffTypeEnum::NOT_ALLOWED,
                  t.pickupDropoffType_);
      }
      if (t.tripId_ == "20261217_09:50_tuke_D1") {
        EXPECT_FALSE(t.place_.scheduledDeparture_.has_value());
        EXPECT_EQ("09:15", hhmm(*t.place_.scheduledArrival_));
      }
    }
    std::ranges::sort(trips);
    EXPECT_EQ((std::vector<std::string>{"20261217_09:50_tuke_D1",
                                        "20261217_09:55_tuke_E1",
                                        "20261217_10:00_tuke_A1"}),
              trips);
  }

  {
    // The map's stops with the lines calling there and their colours,
    // setting down included; the 5 has none.
    auto const map_stops = utl::init_from<ep::stops>(d).value();
    auto const stops = map_stops(
        "/api/v6/map/stops?min=46.06,18.19&max=46.08,18.21&withRoutes=true");
    auto got = std::map<std::string, std::vector<std::string>>{};
    for (auto const& s : stops) {
      for (auto const& r :
           s.routes_.value_or(std::vector<api::BuszStopRoute>{})) {
        got[s.stopId_.value()].emplace_back(
            fmt::format("{} {}/{}", r.shortName_, r.color_.value_or("-"),
                        r.textColor_.value_or("-")));
      }
    }
    EXPECT_EQ((std::map<std::string, std::vector<std::string>>{
                  {"tuke_P", {"1 2fb457/ffffff", "7 e3000f/ffffff"}},
                  {"tuke_Q",
                   {"1 2fb457/ffffff", "5 -/-", "7 e3000f/ffffff"}}}),
              got);
    EXPECT_FALSE(map_stops("/api/v6/map/stops?min=46.06,18.19&max=46.08,18.21")
                     .front()
                     .routes_.has_value());

    // Nobody can board where trips only set down or end; the 1 and its turn
    // both end at Z, but the 7 leaves from it.
    auto closed = std::vector<std::string>{};
    for (auto const& s :
         map_stops("/api/v6/map/stops?min=46.06,18.19&max=46.12,18.21"
                   "&withRoutes=true")) {
      if (s.pickupType_ == api::PickupDropoffTypeEnum::NOT_ALLOWED) {
        closed.push_back(*s.stopId_);
      } else {
        EXPECT_FALSE(s.pickupType_.has_value());
      }
    }
    std::ranges::sort(closed);
    EXPECT_EQ((std::vector<std::string>{"tuke_V", "tuke_W"}), closed);

    auto const near_v = nearby_stops(
        "/api/busz/nearby/stops?center=46.1100,18.2000"
        "&time=2026-12-17T08:00:00Z&n=1");
    ASSERT_EQ(2U, near_v.size());
    EXPECT_EQ(api::PickupDropoffTypeEnum::NOT_ALLOWED,
              near_v[0].place_.pickupType_);
    EXPECT_EQ((std::vector<api::ModeEnum>{api::ModeEnum::BUS}),
              near_v[0].place_.modes_);
  }
}
