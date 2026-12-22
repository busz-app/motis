#include "gtest/gtest.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "utl/init_from.h"

#ifdef NO_DATA
#undef NO_DATA
#endif
#include "gtfsrt/gtfs-realtime.pb.h"

#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"

#include "motis/busz/endpoints/vehicles.h"
#include "motis/busz/search.h"
#include "motis/busz/vehicles.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/endpoints/trip.h"
#include "motis/import.h"
#include "motis/tag_lookup.h"

using namespace std::chrono_literals;
using namespace date;
using namespace motis;
namespace n = nigiri;
namespace tr = transit_realtime;

namespace {

// One bus runs the 51 from Fagyöngy utca to Kertváros and goes on as the 62
// round to Fagyöngy utca: one block, so one transport. The 6 runs apart, on
// the 51's stops.
constexpr auto const kGTFS = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
F,Fagyöngy utca,46.0400,18.2000
D,Déri Miksa utca,46.0400,18.2100
K,Kertváros,46.0400,18.2200
G,Gadó utca,46.0300,18.2100

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
R51,TUKE,51,,3
R62,TUKE,62,,3
R6,TUKE,6,,3

# trips.txt
route_id,service_id,trip_id,block_id,trip_headsign
R51,S,P1,b1,Kertváros
R62,S,P2,b1,Gadó utca ▶︎ Fagyöngy utca
R6,S,Q,,Déri Miksa utca

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign
P1,10:00:00,10:00:00,F,0,Kertváros
P1,10:05:00,10:05:00,D,1,Kertváros
P1,10:10:00,10:10:00,K,2,Kertváros
P2,10:12:00,10:12:00,K,0,Gadó utca
P2,10:20:00,10:20:00,G,1,Fagyöngy utca
P2,10:30:00,10:30:00,F,2,Fagyöngy utca
Q,10:00:00,10:00:00,F,0,
Q,10:05:00,10:05:00,D,1,

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

// 10:00 in Pécs is 09:00 UTC in December.
date::sys_seconds at(int const h, int const m) {
  return date::sys_days{2026_y / December / 17} + std::chrono::hours{h - 1} +
         std::chrono::minutes{m};
}

tr::FeedMessage message(date::sys_seconds const t) {
  auto msg = tr::FeedMessage{};
  auto& h = *msg.mutable_header();
  h.set_gtfs_realtime_version("2.0");
  h.set_timestamp(static_cast<std::uint64_t>(t.time_since_epoch().count()));
  return msg;
}

}  // namespace

TEST(busz, in_seat) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_in_seat", ec);

  auto const c =
      config{.timetable_ =
                 config::timetable{.first_day_ = "2026-12-16",
                                   .num_days_ = 3,
                                   .datasets_ = {{"tuke", {.path_ = kGTFS}}}},
             .street_routing_ = false};
  import(c, "test/data_busz_in_seat");
  auto d = data{"test/data_busz_in_seat", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});

  auto const trip_ep = utl::init_from<ep::trip>(d).value();
  auto const legs = [&](std::string const& id, bool const joined = false) {
    return trip_ep("/api/v6/trip?tripId=20261217_" + id +
                   "&joinInterlinedLegs=" + (joined ? "true" : "false"))
        .legs_;
  };

  {
    // Each leg by its own trip's headsign.
    auto const x = legs("10%3A12_tuke_P2");
    ASSERT_EQ(2U, x.size());
    EXPECT_EQ("Kertváros", x[0].headsign_);
    EXPECT_EQ("Gadó utca ▶︎ Fagyöngy utca", x[1].headsign_);
  }

  {
    // Which lines call where: the 51 and the 62 only at their own stops,
    // both where one becomes the other and at the ends of the round.
    auto const lines = [&](std::string const& stop) {
      auto out = std::vector<std::string>{};
      for (auto const& r : busz::stop_routes(
               *d.tt_, d.tags_->get_location(*d.tt_, "tuke_" + stop), {})) {
        out.push_back(r.shortName_);
      }
      return out;
    };
    EXPECT_EQ((std::vector<std::string>{"6", "51", "62"}), lines("F"));
    EXPECT_EQ((std::vector<std::string>{"6", "51"}), lines("D"));
    EXPECT_EQ((std::vector<std::string>{"51", "62"}), lines("K"));
    EXPECT_EQ((std::vector<std::string>{"62"}), lines("G"));
  }

  // One vehicle on `trip`.
  auto const run = [&](std::string const& trip, std::string const& stop,
                       date::sys_seconds const t) {
    auto msg = message(t);
    auto& e = *msg.add_entity();
    e.set_id("183");
    auto& vp = *e.mutable_vehicle();
    vp.mutable_vehicle()->set_id("183");
    vp.mutable_trip()->set_trip_id(trip);
    vp.mutable_trip()->set_start_date("20261217");
    vp.mutable_position()->set_latitude(46.04F);
    vp.mutable_position()->set_longitude(18.219F);
    vp.set_timestamp(static_cast<std::uint64_t>(t.time_since_epoch().count()));
    if (!stop.empty()) {
      vp.set_stop_id(stop);
    }
    auto vs = std::make_unique<busz::vehicles>();
    vs->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke", msg, t,
            120s);
    vs->finish(*d.tt_, *d.rt_->rtt_, nullptr);
    d.rt_->vehicles_ = std::move(vs);
  };

  {
    // On the second trip: on its leg, whichever trip is asked for.
    run("P2", "G", at(10, 15));
    for (auto const& id : {"10%3A00_tuke_P1", "10%3A12_tuke_P2"}) {
      auto const x = legs(id);
      ASSERT_EQ(2U, x.size());
      EXPECT_FALSE(x[0].vehicle_.has_value());
      EXPECT_FALSE(x[0].vehicles_.has_value());
      ASSERT_TRUE(x[1].vehicle_.has_value());
      EXPECT_EQ("tuke_183", x[1].vehicle_->id_);
      EXPECT_EQ(x[1].tripId_, x[1].vehicle_->tripId_);
      ASSERT_TRUE(x[1].vehicles_.has_value());
      EXPECT_EQ(1U, x[1].vehicles_->size());
    }

    // Joined, there is one leg to put it on.
    auto const joined = legs("10%3A12_tuke_P2", true);
    ASSERT_EQ(1U, joined.size());
    EXPECT_TRUE(joined[0].vehicle_.has_value());
  }

  // Still on the first trip, reaching the change, by the feed's stop, or,
  // when it names none, late by the time: on the first leg.
  for (auto const& [stop, t] : {std::pair{std::string{"K"}, at(10, 9)},
                                std::pair{std::string{}, at(10, 13)}}) {
    run("P1", stop, t);
    auto const x = legs("10%3A12_tuke_P2");
    ASSERT_EQ(2U, x.size());
    ASSERT_TRUE(x[0].vehicle_.has_value());
    EXPECT_FALSE(x[1].vehicle_.has_value());
    EXPECT_EQ("20261217_10:00_tuke_P1", x[0].vehicle_->tripId_);
    EXPECT_EQ("51", x[0].vehicle_->routeShortName_);
    EXPECT_EQ("Kertváros", x[0].vehicle_->headsign_);
  }
}
