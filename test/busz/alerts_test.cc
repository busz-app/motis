#include "gtest/gtest.h"

#include <string>
#include <vector>

#include "utl/init_from.h"

#ifdef NO_DATA
#undef NO_DATA
#endif
#include "gtfsrt/gtfs-realtime.pb.h"

#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"

#include "motis/busz/endpoints/alerts.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/import.h"

using namespace date;
using namespace motis;
namespace n = nigiri;
namespace tr = transit_realtime;

namespace {

// The 1 runs in Pécs, the 2 in Budapest.
constexpr auto const kGTFS = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
TUKE,Tüke Busz,https://tukebusz.hu,Europe/Budapest
BKK,BKK,https://bkk.hu,Europe/Budapest

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
P1,Árkád,46.0727,18.2323,0,
P2,Kertváros,46.0560,18.2000,0,
B1,Deák Ferenc tér,47.4979,19.0540,0,
B2,Astoria,47.4935,19.0603,0,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
R1,TUKE,1,,3
R2,BKK,2,,0

# trips.txt
route_id,service_id,trip_id,trip_headsign
R1,S,T1,Kertváros
R2,S,T2,Astoria

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
T1,10:00:00,10:00:00,P1,1
T1,10:10:00,10:10:00,P2,2
T2,10:00:00,10:00:00,B1,1
T2,10:05:00,10:05:00,B2,2

# calendar_dates.txt
service_id,date,exception_type
S,20261217,1
)";

constexpr auto kNow = std::uint64_t{1797498000U};  // 2026-12-17 09:00Z

void add(tr::FeedMessage& m,
         std::string const& id,
         std::string const& header_hu,
         std::string const& header_en,
         std::uint64_t const start,
         std::uint64_t const end,
         auto&& inform) {
  auto& e = *m.add_entity();
  e.set_id(id);
  auto& a = *e.mutable_alert();
  auto& p = *a.add_active_period();
  p.set_start(start);
  p.set_end(end);
  auto* hu = a.mutable_header_text()->add_translation();
  hu->set_text(header_hu);
  hu->set_language("hu");
  auto* en = a.mutable_header_text()->add_translation();
  en->set_text(header_en);
  en->set_language("en");
  auto* d = a.mutable_description_text()->add_translation();
  d->set_text("**Figyelem:** " + header_hu);
  d->set_language("hu");
  inform(*a.add_informed_entity());
}

}  // namespace

TEST(busz, alerts) {
  auto ec = std::error_code{};
  std::filesystem::remove_all("test/data_busz_alerts", ec);

  auto const c = config{
      .timetable_ = config::timetable{.first_day_ = "2026-12-16",
                                      .num_days_ = 3,
                                      .datasets_ = {{"hu", {.path_ = kGTFS}}}},
      .street_routing_ = false};
  import(c, "test/data_busz_alerts");
  auto d = data{"test/data_busz_alerts", c};
  d.init_rtt(date::sys_days{2026_y / December / 17});

  auto m = tr::FeedMessage{};
  m.mutable_header()->set_gtfs_realtime_version("2.0");
  m.mutable_header()->set_timestamp(kNow);
  constexpr auto kDay = std::uint64_t{86400U};
  add(m, "news", "Menetrendváltozás", "Timetable change", kNow - kDay,
      kNow + 30 * kDay, [](tr::EntitySelector& x) { x.set_agency_id("TUKE"); });
  add(m, "route", "Terelés", "Detour", kNow - 2 * kDay, kNow + kDay,
      [](tr::EntitySelector& x) { x.set_route_id("R1"); });
  add(m, "bkk", "Pótlóbusz", "Replacement bus", kNow - 3 * kDay, kNow + kDay,
      [](tr::EntitySelector& x) { x.set_stop_id("B1"); });
  add(m, "train", "Késés", "Delay", kNow - kDay, kNow + kDay,
      [](tr::EntitySelector& x) {
        x.mutable_trip()->set_trip_id("T1");
        x.mutable_trip()->set_start_date("20261217");
      });
  add(m, "old", "Régi", "Old", kNow - 50 * kDay, kNow - 40 * kDay,
      [](tr::EntitySelector& x) { x.set_agency_id("TUKE"); });
  add(m, "ended", "Véget ért", "Ended", kNow - 20 * kDay, kNow - 10 * kDay,
      [](tr::EntitySelector& x) { x.set_agency_id("TUKE"); });
  n::rt::gtfsrt_update_msg(*d.tt_, *d.rt_->rtt_, n::source_idx_t{0}, "hu", m);

  auto const alerts = utl::init_from<busz::ep::alerts>(d).value();
  auto const headers = [&](std::string const& q) {
    auto out = std::vector<std::string>{};
    for (auto const& a :
         alerts("/api/busz/alerts?time=2026-12-17T09:00:00Z&" + q)) {
      out.push_back(a.alert_.headerText_);
    }
    return out;
  };

  // Newest first; the note on a trip and the long ended one left out.
  EXPECT_EQ((std::vector<std::string>{"Timetable change", "Detour",
                                      "Replacement bus", "Ended"}),
            headers("language=en"));
  EXPECT_EQ(
      (std::vector<std::string>{"Menetrendváltozás", "Terelés", "Véget ért"}),
      headers("near=46.0727,18.2323&language=hu"));
  EXPECT_EQ(std::vector<std::string>{"Pótlóbusz"},
            headers("agency=BKK&language=hu"));
  EXPECT_TRUE(headers("near=47.0,21.0").empty());

  auto const all = alerts("/api/busz/alerts?time=2026-12-17T09:00:00Z");
  ASSERT_EQ(4U, all.size());
  EXPECT_EQ(std::vector<std::string>{"TUKE"}, all[0].agencyIds_);
  EXPECT_EQ(std::vector<std::string>{"hu_R1"}, all[1].routeIds_);
  EXPECT_EQ(std::vector<std::string>{"hu_B1"}, all[2].stopIds_);
  EXPECT_EQ("**Figyelem:** Menetrendváltozás", all[0].alert_.descriptionText_);
  EXPECT_EQ(8U, all[0].id_.size());
  EXPECT_EQ(all[0].id_, alerts("/api/busz/alerts?time=2026-12-17T09:00:00Z")
                            .front()
                            .id_);  // the same alert keeps it
}
