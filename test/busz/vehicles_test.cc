#include "gtest/gtest.h"

#include <algorithm>

#include "utl/init_from.h"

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
#include "motis/endpoints/trip.h"
#include "motis/import.h"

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

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign
T1,10:00:00,10:00:00,A,1,Főpályaudvar
T1,10:05:00,10:05:00,B,2,Főpályaudvar
T1,10:15:00,10:15:00,C,3,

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
  auto const stats = n::rt::gtfsrt_update_msg(*d.tt_, *d.rt_->rtt_,
                                              n::source_idx_t{0}, "tuke", tu);
  ASSERT_EQ(1U, stats.total_entities_success_);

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
    // Last heard of five minutes ago.
    add_vehicle(vp, "500", 46.0660, 18.2100, at(9, 59));
  }

  auto vehicles = std::make_unique<motis::busz::vehicles>();
  vehicles->add(*d.tt_, *d.rt_->rtt_, n::source_idx_t{0}, "tuke", vp,
                at(10, 4, 30), 120s);
  vehicles->finish();
  ASSERT_EQ(2U, vehicles->size());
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
    ASSERT_EQ(2U, res.size());
    auto const parked = std::ranges::find(res, std::string{"tuke_401"},
                                          &api::BuszVehicle::id_);
    ASSERT_NE(end(res), parked);
    EXPECT_FALSE(parked->inService_);
    EXPECT_FALSE(parked->tripId_.has_value());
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
}
