#include "motis/busz/endpoints/alerts.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "fmt/format.h"

#include "utl/verify.h"

#include "geo/latlng.h"

#include "net/bad_request_exception.h"

#include "nigiri/rt/rt_timetable.h"
#include "nigiri/rt/service_alert.h"
#include "nigiri/timetable.h"

#include "motis/busz/patterns.h"
#include "motis/data.h"
#include "motis/parse_location.h"
#include "motis/tag_lookup.h"
#include "motis/to_alert.h"

namespace n = nigiri;

namespace motis::busz::ep {

namespace {

// The feed's ended alerts are kept this long, as rttransit keeps them.
constexpr auto kEndedFor = std::chrono::days{30};

std::uint32_t fnv1a(std::string_view const s, std::uint32_t h = 2166136261U) {
  for (auto const c : s) {
    h ^= static_cast<unsigned char>(c);
    h *= 16777619U;
  }
  return h;
}

// What an alert names: its datasets' routes, stops and agencies.
struct informed {
  std::set<std::pair<n::source_idx_t, n::route_id_idx_t>> routes_;
  std::set<n::location_idx_t> stops_;
  std::set<n::provider_idx_t> agencies_;
  bool route_types_{false};  // a dataset's whole route type
  std::set<n::source_idx_t> sources_;
};

}  // namespace

api::buszAlerts_response alerts::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszAlerts_params{url.params()};
  auto const rt = std::atomic_load(&rt_);
  if (rt->rtt_ == nullptr) {
    return {};
  }
  auto const& al = rt->rtt_->alerts_;
  auto const n_alerts = al.cause_.size();
  auto const now = n::unixtime_t{std::chrono::duration_cast<n::i32_minutes>(
      query.time_.value_or(openapi::now())->time_since_epoch())};
  auto const near = query.near_.transform([](std::string const& x) {
    auto const pos = parse_location(x);
    utl::verify<net::bad_request_exception>(pos.has_value(),
                                            "near: lat,lon expected");
    return pos->pos_;
  });
  auto const radius = query.radius_.value_or(30'000.0);

  // Who each alert names, gathered from the store's indices.
  auto names = std::vector<informed>(n_alerts);
  for (auto src = n::source_idx_t{0U}; src != al.route_id_.size(); ++src) {
    auto const& by_route = al.route_id_[src];
    for (auto r = n::route_id_idx_t{0U}; r != by_route.size(); ++r) {
      for (auto const& a : by_route[r]) {
        names[to_idx(a.alert_)].routes_.emplace(src, r);
        names[to_idx(a.alert_)].sources_.insert(src);
        if (a.l_ != n::location_idx_t::invalid()) {
          names[to_idx(a.alert_)].stops_.insert(a.l_);
        }
      }
    }
  }
  for (auto p = n::provider_idx_t{0U}; p != al.agency_.size(); ++p) {
    for (auto const& a : al.agency_[p]) {
      names[to_idx(a.alert_)].agencies_.insert(p);
      names[to_idx(a.alert_)].sources_.insert(tt_.providers_[p].src_);
      if (a.l_ != n::location_idx_t::invalid()) {
        names[to_idx(a.alert_)].stops_.insert(a.l_);
      }
    }
  }
  for (auto src = n::source_idx_t{0U}; src != al.route_type_.size(); ++src) {
    for (auto const& entries : al.route_type_[src]) {
      for (auto const& a : entries) {
        names[to_idx(a.alert_)].route_types_ = true;
        names[to_idx(a.alert_)].sources_.insert(src);
      }
    }
  }
  for (auto l = n::location_idx_t{0U}; l != al.location_.size(); ++l) {
    for (auto const a : al.location_[l]) {
      names[to_idx(a)].stops_.insert(l);
      names[to_idx(a)].sources_.insert(tt_.locations_.src_[l]);
    }
  }

  // Near: whether a route, an agency or a stop the alert names is within
  // the radius. Agencies are the slow ones, so asked once each.
  auto const stop_near = [&](n::location_idx_t const l) {
    return geo::distance(*near, tt_.locations_.coordinates_[l]) <= radius;
  };
  auto const route_near = [&](n::source_idx_t const src,
                              n::route_id_idx_t const r) {
    auto const* of_route = busz_patterns_.of_route(src, r);
    if (of_route == nullptr) {
      return false;
    }
    for (auto const idx : *of_route) {
      if (std::ranges::any_of(busz_patterns_.patterns_[idx].stops_,
                              stop_near)) {
        return true;
      }
    }
    return false;
  };
  auto agency_near_cache = std::map<n::provider_idx_t, bool>{};
  auto const agency_near = [&](n::provider_idx_t const p) {
    if (auto const it = agency_near_cache.find(p);
        it != end(agency_near_cache)) {
      return it->second;
    }
    auto const src = tt_.providers_[p].src_;
    auto const& routes = tt_.route_ids_[src];
    auto found = false;
    for (auto r = n::route_id_idx_t{0U};
         !found && r != routes.route_id_provider_.size(); ++r) {
      found = routes.route_id_provider_[r] == p && route_near(src, r);
    }
    return agency_near_cache[p] = found;
  };

  auto route_agencies_cache = std::map<n::route_idx_t, std::set<std::string>>{};
  auto const route_agencies =
      [&](n::route_idx_t const r) -> std::set<std::string> const& {
    auto const [it, fresh] = route_agencies_cache.try_emplace(r);
    if (fresh) {
      for (auto const t : tt_.route_transport_ranges_[r]) {
        for (auto const p : tt_.transport_section_providers_[t]) {
          it->second.emplace(
              tt_.strings_.try_get(tt_.providers_[p].id_).value_or(""));
        }
      }
    }
    return it->second;
  };

  struct listed {
    std::optional<n::unixtime_t> start_;
    std::string id_;
    api::BuszAlert alert_;
  };
  auto out = std::vector<listed>{};
  for (auto x = n::alert_idx_t{0U}; x != n_alerts; ++x) {
    auto const& name = names[to_idx(x)];
    if (name.routes_.empty() && name.agencies_.empty() && name.stops_.empty() &&
        !name.route_types_) {
      continue;  // a note on trips
    }

    auto const& periods = al.communication_period_[x].empty()
                              ? al.impact_period_[x]
                              : al.communication_period_[x];
    auto start = std::optional<n::unixtime_t>{};
    auto end = std::optional<n::unixtime_t>{};
    for (auto const& p : periods) {
      start = std::min(start.value_or(p.from_), p.from_);
      end = std::max(end.value_or(p.to_), p.to_);
    }
    if (end.has_value() && *end < now - kEndedFor) {
      continue;
    }

    auto agency_ids = std::set<std::string>{};
    for (auto const p : name.agencies_) {
      agency_ids.emplace(
          tt_.strings_.try_get(tt_.providers_[p].id_).value_or(""));
    }
    for (auto const& [src, r] : name.routes_) {
      auto const p = tt_.route_ids_[src].route_id_provider_[r];
      agency_ids.emplace(
          tt_.strings_.try_get(tt_.providers_[p].id_).value_or(""));
    }
    // A stop's alert is the agencies' calling there, each transport's:
    // nigiri files trips of several routes as one.
    for (auto const l : name.stops_) {
      for (auto const r : tt_.location_routes_[l]) {
        for (auto const& id : route_agencies(r)) {
          agency_ids.emplace(id);
        }
      }
    }
    if (query.agency_.has_value() && !agency_ids.contains(*query.agency_)) {
      continue;
    }
    if (near.has_value() && !std::ranges::any_of(name.stops_, stop_near) &&
        !std::ranges::any_of(
            name.routes_,
            [&](auto const& x) { return route_near(x.first, x.second); }) &&
        !std::ranges::any_of(name.agencies_, agency_near)) {
      continue;
    }

    // MOTIS keeps no entity id, and the store is built again each round, so
    // the id is the text's and the start's: the same alert keeps it, and an
    // edited one gets another.
    auto h = 2166136261U;
    for (auto const& t : al.header_text_[x]) {
      h = fnv1a(al.strings_.try_get(t.text_).value_or(""), h);
    }
    for (auto const& t : al.description_text_[x]) {
      h = fnv1a(al.strings_.try_get(t.text_).value_or(""), h);
    }
    h = fnv1a(fmt::format("{}", start.value_or(n::unixtime_t{})), h);

    auto a = api::BuszAlert{};
    a.id_ = fmt::format("{:08x}", h);
    a.alert_ = to_alert(al, x, query.language_);
    a.agencyIds_ = {begin(agency_ids), std::end(agency_ids)};
    for (auto const& [src, r] : name.routes_) {
      a.routeIds_.emplace_back(fmt::format("{}_{}", tags_.get_tag(src),
                                           tt_.route_ids_[src].ids_.get(r)));
    }
    for (auto const l : name.stops_) {
      a.stopIds_.emplace_back(tags_.id(tt_, l));
    }
    out.push_back({start, a.id_, std::move(a)});
  }

  // Newest first, those without a start last.
  std::ranges::sort(out, [](listed const& a, listed const& b) {
    if (a.start_.has_value() != b.start_.has_value()) {
      return a.start_.has_value();
    }
    if (a.start_ != b.start_) {
      return *a.start_ > *b.start_;
    }
    return a.id_ < b.id_;
  });
  auto res = api::buszAlerts_response{};
  for (auto& x : out) {
    if (!res.empty() && res.back().id_ == x.id_) {
      continue;  // the same alert sent twice
    }
    res.emplace_back(std::move(x.alert_));
  }
  return res;
}

}  // namespace motis::busz::ep
