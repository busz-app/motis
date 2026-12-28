#include "motis/busz/endpoints/nearby.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "date/tz.h"

#include "utl/verify.h"

#include "geo/latlng.h"

#include "net/bad_request_exception.h"

#include "nigiri/routing/clasz_mask.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "motis/adr_extend_tt.h"
#include "motis/busz/search.h"
#include "motis/endpoints/stop_times.h"
#include "motis/journey_to_response.h"
#include "motis/parse_location.h"
#include "motis/place.h"
#include "motis/tag_lookup.h"
#include "motis/timetable/clasz_to_mode.h"

namespace n = nigiri;

namespace motis::busz::ep {

namespace {

constexpr auto kApiVersion = 6U;
constexpr auto kMaxRadius = 1000.0;
constexpr auto kMaxN = std::int64_t{20};
constexpr auto kNoLimit = std::size_t{999888777U};

struct stop {
  n::location_idx_t l_;
  double distance_;
};

// The stops within radius of the centre anything calls at, nearest first.
std::vector<stop> stops_around(point_rtree<n::location_idx_t> const& rtree,
                               n::timetable const& tt,
                               tag_lookup const& tags,
                               n::rt_timetable const* rtt,
                               geo::latlng const& center,
                               double const radius) {
  auto out = std::vector<stop>{};
  rtree.in_radius(center, radius, [&](n::location_idx_t const l) {
    if (tt.location_routes_[l].empty() &&
        (rtt == nullptr || rtt->location_rt_transports_[l].empty())) {
      return;  // a station's parent, an entrance
    }
    out.push_back({l, geo::distance(center, tt.locations_.coordinates_[l])});
  });
  std::ranges::sort(out, [&](stop const& a, stop const& b) {
    return std::tuple{a.distance_, tags.id(tt, a.l_)} <
           std::tuple{b.distance_, tags.id(tt, b.l_)};
  });
  return out;
}

geo::latlng parse_center(std::string const& center) {
  auto const pos = parse_location(center);
  utl::verify<net::bad_request_exception>(pos.has_value(),
                                          "center: lat,lon expected");
  return pos->pos_;
}

double clamp_radius(std::optional<double> const radius) {
  auto const r = radius.value_or(500.0);
  utl::verify<net::bad_request_exception>(r > 0.0, "radius must be positive");
  return std::min(r, kMaxRadius);
}

// Line numbers in numeric order, then as text: 2, 4, 4Y, 10, 104, M10.
bool less_line(std::string_view a, std::string_view b) {
  auto const number = [](std::string_view s) -> std::optional<long> {
    auto x = 0L;
    auto const [end, ec] = std::from_chars(s.data(), s.data() + s.size(), x);
    return ec == std::errc{} && end == s.data() + s.size() ? std::optional{x}
                                                           : std::nullopt;
  };
  auto const na = number(a);
  auto const nb = number(b);
  if (na.has_value() && nb.has_value()) {
    return *na < *nb;
  }
  return a < b;
}

// The end of the service day: the next 04:00 where the stop is. The night
// buses of the day before are still running until then, the first of the
// next day starting about then.
n::unixtime_t end_of_service_day(date::time_zone const* tz,
                                 n::unixtime_t const now) {
  auto const zone = tz != nullptr ? tz : date::locate_zone("Europe/Budapest");
  auto const local = zone->to_local(now);
  auto day = std::chrono::floor<date::days>(local);
  if (local - day >= std::chrono::hours{4}) {
    day += date::days{1};
  }
  return std::chrono::time_point_cast<n::unixtime_t::duration>(
      zone->to_sys(day + std::chrono::hours{4}, date::choose::latest));
}

motis::ep::stop_times as_stop_times(auto const& x) {
  return motis::ep::stop_times{x.config_, x.w_,    x.pl_, x.matches_,
                               x.t_,      x.ae_,   x.tz_, x.loc_rtree_,
                               x.tt_,     x.tags_, x.rt_};
}

}  // namespace

api::buszNearbyStops_response nearby_stops::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszNearbyStops_params{url.params()};
  auto const center = parse_center(query.center_);
  auto const radius = clamp_radius(query.radius_);
  auto const count = std::clamp(query.n_, std::int64_t{1}, kMaxN);
  auto const& lang = query.language_;
  auto const now = n::unixtime_t{std::chrono::duration_cast<n::i32_minutes>(
      query.time_.value_or(openapi::now())->time_since_epoch())};

  auto const rt = std::atomic_load(&rt_);
  auto const rtt = rt->rtt_.get();
  auto const st = as_stop_times(*this);

  auto out = api::buszNearbyStops_response{};
  for (auto const& x :
       stops_around(loc_rtree_, tt_, tags_, rtt, center, radius)) {
    auto stop = api::BuszNearbyStop{};
    stop.place_ = to_place(&tt_, &tags_, w_, pl_, matches_, ae_, tz_, lang,
                           tt_location{x.l_});
    // What calls at this stop, as the map's stops have it, not at any stop of
    // its station: a bus bay over a metro station is no metro platform.
    auto mask = n::routing::clasz_mask_t{0};
    for (auto const r : tt_.location_routes_[x.l_]) {
      mask |= n::routing::to_mask(tt_.route_clasz_[r]);
    }
    if (mask != 0U) {
      stop.place_.modes_ = to_modes(mask, 5);
    }
    if (!can_board(tt_, x.l_)) {
      stop.place_.pickupType_ = api::PickupDropoffTypeEnum::NOT_ALLOWED;
    }
    stop.distance_ = x.distance_;
    {
      auto events = motis::ep::get_events(
          {x.l_}, tt_, rtt, now, std::nullopt, n::direction::kForward,
          static_cast<std::size_t>(count), kNoLimit,
          n::routing::all_clasz_allowed(), false, std::nullopt);
      events.resize(std::min(events.size(), static_cast<std::size_t>(count)));
      for (auto const& r : events) {
        auto const fr = n::rt::frun{tt_, rtt, r};
        auto const ev = fr.stop_range_.from_ == fr.size() - 1U
                            ? n::event_type::kArr
                            : n::event_type::kDep;
        stop.stopTimes_.emplace_back(st.to_stop_time(
            fr, ev, lang, query.withAlerts_, false, kApiVersion));
      }
    }
    out.emplace_back(std::move(stop));
  }
  return out;
}

api::buszNearbyLines_response nearby_lines::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszNearbyLines_params{url.params()};
  auto const center = parse_center(query.center_);
  auto const radius = clamp_radius(query.radius_);
  auto const count = std::clamp(query.n_, std::int64_t{0}, kMaxN);
  auto const& lang = query.language_;
  auto const now = n::unixtime_t{std::chrono::duration_cast<n::i32_minutes>(
      query.time_.value_or(openapi::now())->time_since_epoch())};

  auto const rt = std::atomic_load(&rt_);
  auto const rtt = rt->rtt_.get();
  auto const stops = stops_around(loc_rtree_, tt_, tags_, rtt, center, radius);
  if (stops.empty()) {
    return {};
  }
  auto const until =
      query.window_.has_value()
          ? now +
                std::chrono::duration_cast<n::duration_t>(std::chrono::seconds{
                    std::clamp(*query.window_, std::int64_t{0},
                               std::int64_t{24 * 3600})})
          : end_of_service_day(get_tz(tt_, ae_, tz_, stops.front().l_), now);

  using key_t = std::pair<std::string, std::string>;  // route id, headsign
  auto seen = std::set<key_t>{};
  auto out = api::buszNearbyLines_response{};
  for (auto const& x : stops) {
    auto here = std::vector<api::BuszNearbyLine>{};
    auto index = std::map<key_t, std::size_t>{};
    auto const events = motis::ep::get_events(
        {x.l_}, tt_, rtt, now, n::event_type::kDep, n::direction::kForward, 0U,
        kNoLimit, n::routing::all_clasz_allowed(), false, until - now);
    for (auto const& r : events) {
      auto const fr = n::rt::frun{tt_, rtt, r};
      auto const s = fr[0];
      if (!s.get_scheduled_stop().in_allowed()) {
        continue;  // sets down only
      }
      auto key = key_t{tags_.route_id(s, n::event_type::kDep),
                       std::string{s.direction(lang, n::event_type::kDep)}};
      if (seen.contains(key)) {
        continue;
      }
      auto [it, fresh] = index.try_emplace(key, here.size());
      if (fresh) {
        auto line = api::BuszNearbyLine{};
        line.routeId_ = key.first;
        line.headsign_ = key.second;
        line.routeShortName_ =
            std::string{s.route_short_name(n::event_type::kDep, lang)};
        line.routeLongName_ =
            std::string{s.route_long_name(n::event_type::kDep, lang)};
        auto const color = s.get_route_color(n::event_type::kDep);
        line.routeColor_ = to_str(color.color_);
        line.routeTextColor_ = to_str(color.text_color_);
        line.mode_ = to_mode(s.get_clasz(n::event_type::kDep), kApiVersion);
        line.stop_ = to_place(&tt_, &tags_, w_, pl_, matches_, ae_, tz_, lang,
                              tt_location{x.l_});
        line.distance_ = x.distance_;
        here.emplace_back(std::move(line));
      }
      auto& line = here[it->second];
      if (count != 0 &&
          line.departures_.size() >= static_cast<std::size_t>(count)) {
        continue;
      }
      auto dep = api::BuszLineDeparture{};
      dep.tripId_ = tags_.id(tt_, s, n::event_type::kDep);
      dep.scheduledTime_ = s.scheduled_time(n::event_type::kDep);
      dep.realTime_ = fr.is_rt();
      dep.cancelled_ = fr.is_rt() && !s.in_allowed();
      if (fr.is_rt()) {
        dep.time_ = s.time(n::event_type::kDep);
      }
      line.departures_.emplace_back(std::move(dep));
    }
    std::ranges::stable_sort(here, [](auto const& a, auto const& b) {
      if (a.routeShortName_ != b.routeShortName_) {
        return less_line(a.routeShortName_, b.routeShortName_);
      }
      return a.headsign_ < b.headsign_;
    });
    for (auto& line : here) {
      seen.emplace(line.routeId_, line.headsign_);
      out.emplace_back(std::move(line));
    }
  }

  // Lines leaving together keep their order: nearest stop first, then by
  // line number and headsign.
  auto const next = [](api::BuszNearbyLine const& l) {
    auto const& d = l.departures_.front();
    return d.time_.value_or(d.scheduledTime_).time_;
  };
  std::ranges::stable_sort(
      out, [&](auto const& a, auto const& b) { return next(a) < next(b); });
  return out;
}

}  // namespace motis::busz::ep
