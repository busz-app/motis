#include "gtest/gtest.h"

#include <algorithm>

#include "utl/init_from.h"

#include "geo/polyline_format.h"

#ifdef NO_DATA
#undef NO_DATA
#endif
#include "gtfsrt/gtfs-realtime.pb.h"

#include "busz.pb.h"

#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"

#include "motis/busz/endpoints/vehicles.h"
#include "motis/busz/vehicles.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/endpoints/map/trips.h"
#include "motis/endpoints/trip.h"
#include "motis/import.h"
#include "motis/railviz.h"

using namespace std::chrono_literals;
using namespace date;
using namespace motis;
namespace n = nigiri;
namespace tr = transit_realtime;

namespace {

constexpr auto const kGTFS = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
A,Uránváros,46.0658,18.1881,0,
B,Mecsek Áruház,46.0652,18.1985,0,
C,Főpályaudvar,46.0661,18.2245,0,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type,route_color,route_text_color
R2,TUKE,2,,3,0055A5,FFFFFF

# trips.txt
route_id,service_id,trip_id,trip_headsign
R2,S,T1,Főpályaudvar
R2,S,T2,Főpályaudvar

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign
T1,10:00:00,10:00:00,A,1,Főpályaudvar
T1,10:05:00,10:05:00,B,2,Főpályaudvar
T1,10:15:00,10:15:00,C,3,
T2,11:00:00,11:00:00,A,1,Főpályaudvar
T2,11:05:00,11:05:00,B,2,Főpályaudvar
T2,11:15:00,11:15:00,C,3,

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

// 10:00 in Pécs is 09:00 UTC in December.
date::sys_seconds at(int const h, int const m, int const s = 0) {
  return date::sys_days{2026_y / December / 17} + std::chrono::hours{h - 1} +
         std::chrono::minutes{m} + std::chrono::seconds{s};
}

tr::FeedMessage message(date::sys_seconds const t) {
  auto msg = tr::FeedMessage{};
  auto& h = *msg.mutable_header();
  h.set_gtfs_realtime_version("2.0");
  h.set_timestamp(static_cast<std::uint64_t>(t.time_since_epoch().count()));
  return msg;
}

tr::VehiclePosition& add_vehicle(tr::FeedMessage& msg,
                                 std::string const& id,
                                 double const lat,
                                 double const lon,
                                 date::sys_seconds const t) {
  auto& e = *msg.add_entity();
  e.set_id(id);
  auto& vp = *e.mutable_vehicle();
  vp.mutable_vehicle()->set_id(id);
  vp.mutable_position()->set_latitude(static_cast<float>(lat));
  vp.mutable_position()->set_longitude(static_cast<float>(lon));
  vp.set_timestamp(static_cast<std::uint64_t>(t.time_since_epoch().count()));
  return vp;
}

}  // namespace

TEST(busz, vehicles) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz", ec);

  auto const c = config{
      .timetable_ = config::timetable{.first_day_ = "2026-12-16",
                                      .num_days_ = 3,
                                      .datasets_ = {{"tuke", {.path_ = kGTFS}}}},
      .street_routing_ = false};
  import(c, "test/data_busz");
  auto d = data{"test/data_busz", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});

  // T1 runs three minutes late.
  auto tu = message(at(10, 3));
  {
    auto& e = *tu.add_entity();
    e.set_id("tu");
    auto& u = *e.mutable_trip_update();
    u.mutable_trip()->set_trip_id("T1");
    u.mutable_trip()->set_start_date("20261217");
    auto& s = *u.add_stop_time_update();
    s.set_stop_sequence(1);
    s.mutable_departure()->set_delay(180);
  }
  {
    // T2 a minute late.
    auto& e = *tu.add_entity();
    e.set_id("tu2");
    auto& u = *e.mutable_trip_update();
    u.mutable_trip()->set_trip_id("T2");
    u.mutable_trip()->set_start_date("20261217");
    auto& s = *u.add_stop_time_update();
    s.set_stop_sequence(1);
    s.mutable_departure()->set_delay(60);
  }
  auto const stats = n::rt::gtfsrt_update_msg(*d.tt_, *d.rt_->rtt_,
                                              n::source_idx_t{0}, "tuke", tu);
  ASSERT_EQ(2U, stats.total_entities_success_);

  auto vp = message(at(10, 4));
  {
    // Running T1, between Uránváros and Mecsek Áruház.
    auto& v = add_vehicle(vp, "312", 46.0655, 18.1930, at(10, 4));
    v.mutable_trip()->set_trip_id("T1");
    v.mutable_trip()->set_start_date("20261217");
    v.mutable_position()->set_bearing(90.0F);
    v.set_current_status(tr::VehiclePosition_VehicleStopStatus_IN_TRANSIT_TO);
    v.set_stop_id("B");
    v.mutable_vehicle()->set_label("312");
    v.mutable_vehicle()->set_license_plate("ABC-312");
    auto& ext = *v.mutable_vehicle()->MutableExtension(::busz::vehicle);
    ext.set_vehicle_model("Mercedes-Benz O530 Citaro");
    ext.set_air_conditioned(true);
    ext.set_in_service(true);
    ext.set_assignment(::busz::VehicleDescriptor_Assignment_MATCHED);
  }
  {
    // Parked at the depot, out of service.
    auto& v = add_vehicle(vp, "401", 46.0700, 18.2000, at(10, 4));
    v.mutable_vehicle()->MutableExtension(::busz::vehicle)->set_in_service(
        false);
  }
  {
    // Out of service, but naming its route.
    auto& v = add_vehicle(vp, "402", 46.0705, 18.2005, at(10, 4));
    v.mutable_trip()->set_route_id("R2");
  }
  {
    // Sent without a position, on T1, which 312 has a fix for: dropped.
    auto& e = *vp.add_entity();
    e.set_id("V43");
    e.mutable_vehicle()->mutable_vehicle()->set_id("V43");
    e.mutable_vehicle()->mutable_trip()->set_trip_id("T1");
    e.mutable_vehicle()->mutable_trip()->set_start_date("20261217");
  }
  {
    // Last heard of five minutes ago.
    add_vehicle(vp, "500", 46.0660, 18.2100, at(9, 59));
  }

  auto vehicles = std::make_unique<motis::busz::vehicles>();
  vehicles->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke", vp,
                at(10, 4, 30), 120s);
  vehicles->finish(*d.tt_, *d.rt_->rtt_, nullptr);
  ASSERT_EQ(3U, vehicles->size());
  d.rt_->vehicles_ = std::move(vehicles);

  auto const vehicles_ep = utl::init_from<motis::busz::ep::vehicles>(d).value();

  {
    auto const res = vehicles_ep("?min=46.0,18.1&max=46.1,18.3");
    ASSERT_EQ(1U, res.size());
    auto const& v = res.front();
    EXPECT_EQ("tuke_312", v.id_);
    EXPECT_EQ("312", v.label_);
    EXPECT_EQ("ABC-312", v.licensePlate_);
    EXPECT_EQ(90.0, v.bearing_);
    EXPECT_EQ(api::BuszVehicleStatusEnum::IN_TRANSIT_TO, v.currentStatus_);
    EXPECT_EQ("tuke_B", v.stopId_);
    EXPECT_EQ("Mercedes-Benz O530 Citaro", v.model_);
    EXPECT_EQ(true, v.airConditioned_);
    EXPECT_TRUE(v.inService_);
    EXPECT_FALSE(v.estimated_);
    EXPECT_EQ(api::BuszAssignmentEnum::MATCHED, v.assignment_);
    EXPECT_EQ(at(10, 4), *v.timestamp_);  // to the second
    EXPECT_EQ("20261217_10:00_tuke_T1", v.tripId_);
    EXPECT_EQ("tuke_R2", v.routeId_);
    EXPECT_EQ("2", v.routeShortName_);
    EXPECT_EQ("0055a5", v.routeColor_);
    EXPECT_EQ(api::ModeEnum::BUS, v.mode_);
    EXPECT_EQ("Főpályaudvar", v.headsign_);
    EXPECT_EQ(180, v.delay_);
    EXPECT_EQ(3, v.vehicleType_);  // the route's, the registry's being unset
  }

  {
    // Out of service only from the zoom the request names.
    EXPECT_EQ(1U, vehicles_ep("?min=46.0,18.1&max=46.1,18.3&zoom=14").size());
    EXPECT_EQ(1U, vehicles_ep("?min=46.0,18.1&max=46.1,18.3&zoom=14"
                              "&outOfServiceZoom=15")
                      .size());
    auto const res = vehicles_ep(
        "?min=46.0,18.1&max=46.1,18.3&zoom=15&outOfServiceZoom=15");
    ASSERT_EQ(3U, res.size());
    auto const parked = std::ranges::find(res, std::string{"tuke_401"},
                                          &api::BuszVehicle::id_);
    ASSERT_NE(end(res), parked);
    EXPECT_FALSE(parked->inService_);
    EXPECT_FALSE(parked->tripId_.has_value());
    EXPECT_FALSE(parked->routeId_.has_value());

    auto const on_route = std::ranges::find(res, std::string{"tuke_402"},
                                            &api::BuszVehicle::id_);
    ASSERT_NE(end(res), on_route);
    EXPECT_FALSE(on_route->inService_);
    EXPECT_FALSE(on_route->tripId_.has_value());
    EXPECT_EQ("tuke_R2", on_route->routeId_);
    EXPECT_EQ("2", on_route->routeShortName_);
    EXPECT_EQ("0055a5", on_route->routeColor_);
    EXPECT_EQ(3, on_route->vehicleType_);
  }

  {
    // Only the modes asked for: the 2 is a bus.
    EXPECT_EQ(1U, vehicles_ep("?min=46.0,18.1&max=46.1,18.3&modes=BUS").size());
    EXPECT_EQ(1U, vehicles_ep("?min=46.0,18.1&max=46.1,18.3&modes=RAIL,BUS")
                      .size());
    EXPECT_TRUE(vehicles_ep("?min=46.0,18.1&max=46.1,18.3&modes=RAIL").empty());

    // Out of service, by the route it names; one naming none is left out.
    auto const res = vehicles_ep(
        "?min=46.0,18.1&max=46.1,18.3&zoom=15&outOfServiceZoom=15&modes=BUS");
    ASSERT_EQ(2U, res.size());
    EXPECT_EQ(end(res), std::ranges::find(res, std::string{"tuke_401"},
                                          &api::BuszVehicle::id_));
  }

  {
    // Outside the box.
    EXPECT_TRUE(vehicles_ep("?min=47.0,19.0&max=47.1,19.1").empty());
  }

  {
    // The trip carries its vehicle.
    auto const trip_ep = utl::init_from<ep::trip>(d).value();
    auto const res = trip_ep("?tripId=20261217_10%3A00_tuke_T1");
    ASSERT_EQ(1U, res.legs_.size());
    ASSERT_TRUE(res.legs_[0].vehicle_.has_value());
    EXPECT_EQ("tuke_312", res.legs_[0].vehicle_->id_);
  }

  {
    // The map draws T1 from its fix, at the fix's time, to Mecsek Áruház,
    // and no longer from Uránváros, which it has left.
    d.rt_->railviz_rt_ =
        std::make_unique<railviz_rt_index>(*d.tt_, *d.rt_->rtt_);
    auto const trips_ep = utl::init_from<ep::trips>(d).value();
    auto const segments = trips_ep(
        "/api/v5/map/trips?zoom=18&min=46.0,18.1&max=46.1,18.3"
        "&startTime=2026-12-17T09:00:00Z&endTime=2026-12-17T09:30:00Z"
        "&precision=6");
    auto drawn = std::vector<std::string>{};
    for (auto const& s : segments) {
      drawn.push_back(fmt::format(
          "{} -> {}: {:%H:%M:%S}-{:%H:%M:%S}", s.from_.name_, s.to_.name_,
          std::chrono::sys_seconds{s.departure_},
          std::chrono::sys_seconds{s.arrival_}));
    }
    std::ranges::sort(drawn);
    EXPECT_EQ((std::vector<std::string>{
                  "Mecsek Áruház -> Főpályaudvar: 09:08:00-09:18:00",
                  "Uránváros -> Mecsek Áruház: 09:04:00-09:08:00"}),
              drawn);

    auto const from_fix = std::ranges::find(segments, std::string{"Uránváros"},
                                            [](api::TripSegment const& s) {
                                              return s.from_.name_;
                                            });
    ASSERT_NE(end(segments), from_fix);
    auto const line = geo::decode_polyline<6>(from_fix->polyline_);
    ASSERT_GE(line.size(), 2U);
    EXPECT_NEAR(46.0655, line.front().lat_, 1e-4);
    EXPECT_NEAR(18.1930, line.front().lng_, 1e-4);
    EXPECT_NEAR(46.0652, line.back().lat_, 1e-4);
    EXPECT_NEAR(18.1985, line.back().lng_, 1e-4);
    EXPECT_TRUE(from_fix->realTime_);

    // Seen short of Mecsek Áruház after it was due to leave it: drawn
    // reaching the stop first, and leaving it only then, so never twice.
    auto late = message(at(10, 8, 30));
    {
      auto& v = add_vehicle(late, "312", 46.0653, 18.1975, at(10, 8, 30));
      v.mutable_trip()->set_trip_id("T1");
      v.mutable_trip()->set_start_date("20261217");
    }
    auto late_vehicles = std::make_unique<motis::busz::vehicles>();
    late_vehicles->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke", late,
                       at(10, 8, 40), 120s);
    late_vehicles->finish(*d.tt_, *d.rt_->rtt_, nullptr);
    d.rt_->vehicles_ = std::move(late_vehicles);

    auto const later = trips_ep(
        "/api/v5/map/trips?zoom=18&min=46.0,18.1&max=46.1,18.3"
        "&startTime=2026-12-17T09:00:00Z&endTime=2026-12-17T09:30:00Z"
        "&precision=6");
    ASSERT_EQ(2U, later.size());
    auto const& to_b = later[0].to_.name_ == "Mecsek Áruház" ? later[0] : later[1];
    auto const& to_c = later[0].to_.name_ == "Mecsek Áruház" ? later[1] : later[0];
    EXPECT_EQ("Főpályaudvar", to_c.to_.name_);
    auto const fix_time = std::chrono::sys_seconds{to_b.departure_};
    auto const reach_b = std::chrono::sys_seconds{to_b.arrival_};
    EXPECT_EQ(at(10, 8, 30), fix_time);
    EXPECT_GT(reach_b, at(10, 8, 30));  // due at 10:08, but not there yet
    EXPECT_LT(reach_b, at(10, 9, 30));
    EXPECT_EQ(reach_b, std::chrono::sys_seconds{to_c.departure_});
    EXPECT_EQ(10min, std::chrono::sys_seconds{to_c.arrival_} - reach_b);
  }

  {
    // Trains sent without a position, at 11:05:30. T2 left Uránváros at
    // 11:01 and is due at Mecsek Áruház at 11:06: four fifths of the way
    // there. T1 has arrived, and isn't placed.
    auto trains = message(at(11, 5, 30));
    for (auto const& [id, trip] :
         {std::pair{"V43", "T1"}, std::pair{"V44", "T2"}}) {
      auto& e = *trains.add_entity();
      e.set_id(id);
      e.mutable_vehicle()->mutable_vehicle()->set_id(id);
      e.mutable_vehicle()->mutable_trip()->set_trip_id(trip);
      e.mutable_vehicle()->mutable_trip()->set_start_date("20261217");
    }
    auto estimated = std::make_unique<motis::busz::vehicles>();
    estimated->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke",
                   trains, at(11, 5, 30), 120s);
    estimated->finish(*d.tt_, *d.rt_->rtt_, nullptr);
    d.rt_->vehicles_ = std::move(estimated);

    auto const res = vehicles_ep("?min=46.0,18.1&max=46.1,18.3");
    ASSERT_EQ(1U, res.size());
    auto const& v = res.front();
    EXPECT_EQ("tuke_V44", v.id_);
    EXPECT_TRUE(v.estimated_);
    EXPECT_TRUE(v.inService_);
    EXPECT_EQ("20261217_11:00_tuke_T2", v.tripId_);
    EXPECT_NEAR(46.0658 + (46.0652 - 46.0658) * 0.8, v.lat_, 1e-4);
    EXPECT_NEAR(18.1881 + (18.1985 - 18.1881) * 0.8, v.lon_, 1e-4);
    ASSERT_TRUE(v.bearing_.has_value());
    EXPECT_NEAR(95.0, *v.bearing_, 5.0);  // a little south of east
  }

  {
    // Three coaches on T2 at 11:03, which its trip update has a minute
    // late and names V7 for. V8 is a fifth of the way from Uránváros to
    // Mecsek Áruház, which the timetable has it pass at 11:01: two minutes
    // late. V9 waits at Mecsek Áruház, due to leave at 11:05: on time.
    auto const along = [](double const f) {
      return std::pair{46.0658 + (46.0652 - 46.0658) * f,
                       18.1881 + (18.1985 - 18.1881) * f};
    };
    auto coaches = message(at(11, 3));
    for (auto const& [id, f] : {std::pair{"V7", 0.4}, std::pair{"V8", 0.2},
                                std::pair{"V9", 1.0}}) {
      auto const [lat, lon] = along(f);
      auto& v = add_vehicle(coaches, id, lat, lon, at(11, 3));
      v.mutable_trip()->set_trip_id("T2");
      v.mutable_trip()->set_start_date("20261217");
    }
    auto named = message(at(11, 3));
    {
      auto& e = *named.add_entity();
      e.set_id("tu2");
      auto& u = *e.mutable_trip_update();
      u.mutable_trip()->set_trip_id("T2");
      u.mutable_trip()->set_start_date("20261217");
      u.mutable_vehicle()->set_id("V7");
      u.add_stop_time_update()->set_stop_sequence(1);
    }

    // The vehicles' feed comes before the trip updates' here.
    auto vs = std::make_unique<motis::busz::vehicles>();
    vs->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke",
            coaches, at(11, 3, 10), 120s);
    vs->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke", named,
            at(11, 3, 10), 120s);
    vs->finish(*d.tt_, *d.rt_->rtt_, nullptr);
    d.rt_->vehicles_ = std::move(vs);

    auto const res = vehicles_ep("?min=46.0,18.1&max=46.1,18.3");
    ASSERT_EQ(3U, res.size());
    auto const get = [&](std::string const& id) {
      auto const it = std::ranges::find(res, id, &api::BuszVehicle::id_);
      EXPECT_NE(end(res), it);
      return *it;
    };
    auto const v7 = get("tuke_V7");
    EXPECT_EQ(60, v7.delay_);  // the trip update's
    EXPECT_FALSE(v7.delayEstimated_.has_value());

    auto const v8 = get("tuke_V8");
    ASSERT_TRUE(v8.delay_.has_value());
    EXPECT_NEAR(120, *v8.delay_, 3);
    EXPECT_EQ(true, v8.delayEstimated_);
    EXPECT_EQ("20261217_11:00_tuke_T2", v8.tripId_);

    auto const v9 = get("tuke_V9");
    EXPECT_EQ(0, v9.delay_);
    EXPECT_EQ(true, v9.delayEstimated_);

    // The trip carries all three, the one its trip update names first.
    auto const trip_ep = utl::init_from<ep::trip>(d).value();
    auto const trip = trip_ep("?tripId=20261217_11%3A00_tuke_T2");
    ASSERT_EQ(1U, trip.legs_.size());
    auto const& leg = trip.legs_[0];
    ASSERT_TRUE(leg.vehicle_.has_value());
    EXPECT_EQ("tuke_V7", leg.vehicle_->id_);
    ASSERT_TRUE(leg.vehicles_.has_value());
    ASSERT_EQ(3U, leg.vehicles_->size());
    EXPECT_EQ("tuke_V7", leg.vehicles_->front().id_);
  }

  {
    // Two coaches on T2 whose trip update names neither: the realtime is
    // neither's for sure, so both are estimated.
    auto coaches = message(at(11, 3));
    for (auto const& id : {"V7", "V8"}) {
      auto& v = add_vehicle(coaches, id, 46.0656, 18.1916, at(11, 3));
      v.mutable_trip()->set_trip_id("T2");
      v.mutable_trip()->set_start_date("20261217");
    }
    auto vs = std::make_unique<motis::busz::vehicles>();
    vs->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke",
            coaches, at(11, 3, 10), 120s);
    vs->finish(*d.tt_, *d.rt_->rtt_, nullptr);
    d.rt_->vehicles_ = std::move(vs);

    auto const res = vehicles_ep("?min=46.0,18.1&max=46.1,18.3");
    ASSERT_EQ(2U, res.size());
    for (auto const& v : res) {
      EXPECT_EQ(true, v.delayEstimated_);
    }
  }
}

namespace {

// Round past Uránváros and through it again, each stop showing what it is:
// its stop_sequences are no indices.
constexpr auto const kLoop = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
A,Uránváros,46.0658,18.1881
B,Mecsek Áruház,46.0652,18.1985
C,Főpályaudvar,46.0661,18.2245
D,Árkád,46.0700,18.2300

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
R2,TUKE,2,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign
R2,S,L,Főpályaudvar

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign
L,10:00:00,10:00:00,A,10,first
L,10:05:00,10:05:00,B,20,second
L,10:10:00,10:10:00,A,35,third
L,10:20:00,10:20:00,C,40,

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

}  // namespace

TEST(busz, vehicle_next_stop) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_next_stop", ec);

  auto const c = config{
      .timetable_ = config::timetable{.first_day_ = "2026-12-16",
                                      .num_days_ = 3,
                                      .datasets_ = {{"tuke", {.path_ = kLoop}}}},
      .street_routing_ = false};
  import(c, "test/data_busz_next_stop");
  auto d = data{"test/data_busz_next_stop", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});

  // Two minutes early from its second call at Uránváros on; nothing on the
  // stops before.
  auto tu = message(at(10, 3));
  {
    auto& e = *tu.add_entity();
    e.set_id("tu");
    auto& u = *e.mutable_trip_update();
    u.mutable_trip()->set_trip_id("L");
    u.mutable_trip()->set_start_date("20261217");
    auto& s = *u.add_stop_time_update();
    s.set_stop_sequence(35);
    s.mutable_arrival()->set_delay(-120);
    s.mutable_departure()->set_delay(-120);
  }
  ASSERT_EQ(1U, n::rt::gtfsrt_update_msg(*d.tt_, *d.rt_->rtt_,
                                         n::source_idx_t{0}, "tuke", tu)
                    .total_entities_success_);

  struct report {
    std::optional<unsigned> sequence_;
    std::string stop_;
    date::sys_seconds at_;
    bool fix_{true};
  };
  auto const vehicles_ep = utl::init_from<motis::busz::ep::vehicles>(d).value();
  auto const get = [&](report const& r) {
    auto msg = message(r.at_);
    auto& v = add_vehicle(msg, "183", 46.0655, 18.1930, r.at_);
    v.mutable_trip()->set_trip_id("L");
    v.mutable_trip()->set_start_date("20261217");
    if (!r.fix_) {
      v.clear_position();
    }
    if (r.sequence_.has_value()) {
      v.set_current_stop_sequence(*r.sequence_);
    }
    if (!r.stop_.empty()) {
      v.set_stop_id(r.stop_);
      v.set_current_status(
          tr::VehiclePosition_VehicleStopStatus_IN_TRANSIT_TO);
    }
    auto vs = std::make_unique<motis::busz::vehicles>();
    vs->add(*d.tt_, *d.rt_->rtt_, nullptr, n::source_idx_t{0}, "tuke", msg,
            r.at_, 120s);
    vs->finish(*d.tt_, *d.rt_->rtt_, nullptr);
    d.rt_->vehicles_ = std::move(vs);
    auto const res = vehicles_ep("?min=46.0,18.1&max=46.1,18.3");
    EXPECT_EQ(1U, res.size());
    return std::pair{res.at(0).headsign_.value_or(""), res.at(0).delay_};
  };
  using result = std::pair<std::string, std::optional<std::int64_t>>;

  // Past Mecsek Áruház two minutes before its time there: the feed knows.
  EXPECT_EQ((result{"third", -120}), get({35, "A", at(10, 3)}));
  EXPECT_EQ((result{"third", -120}), get({35, "", at(10, 3)}));
  // By the stop alone, the call there nearer in time.
  EXPECT_EQ((result{"third", -120}), get({{}, "A", at(10, 6)}));
  EXPECT_EQ("first", get({{}, "A", at(10, 1)}).first);
  // A sequence that is none of the trip's, or another stop's, gives way to
  // the stop.
  EXPECT_EQ("second", get({0, "B", at(10, 12)}).first);
  EXPECT_EQ("second", get({99, "B", at(10, 12)}).first);
  EXPECT_EQ("second", get({35, "B", at(10, 12)}).first);

  // Nothing to go by but the time, which has it short of Mecsek Áruház: a
  // stop the trip doesn't call at or the timetable lacks, a 0, nothing, or
  // no fix. The delay is the first there is from there on.
  EXPECT_EQ((result{"second", -120}), get({35, "D", at(10, 3)}));
  EXPECT_EQ((result{"second", -120}), get({35, "Z", at(10, 3)}));
  EXPECT_EQ((result{"second", -120}), get({0, "", at(10, 3)}));
  EXPECT_EQ((result{"second", -120}), get({{}, "", at(10, 3)}));
  EXPECT_EQ((result{"second", -120}), get({10, "A", at(10, 3), false}));
}
