#include "motis/busz/endpoints/search.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "boost/url/url.hpp"

#include "date/tz.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include "geo/latlng.h"

#include "nigiri/logging.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "motis/busz/endpoints/routes.h"
#include "motis/busz/patterns.h"
#include "motis/busz/search.h"
#include "motis/config.h"
#include "motis/data.h"
#include "motis/endpoints/adr/geocode.h"
#include "motis/parse_location.h"
#include "motis/place.h"
#include "motis/tag_lookup.h"
#include "motis/timetable/clasz_to_mode.h"

namespace n = nigiri;

namespace motis::busz::ep {

namespace {

constexpr auto kApiVersion = 6U;
constexpr auto kMaxRoutes = std::size_t{15U};
constexpr auto kMaxTrains = std::size_t{10U};

bool all_digits(std::string_view const s) {
  return !s.empty() && std::ranges::all_of(s, [](char const c) {
    return c >= '0' && c <= '9';
  });
}

// Line numbers in numeric order, then as text.
bool less_line(std::string_view a, std::string_view b) {
  auto const number = [](std::string_view s) -> std::optional<long> {
    auto x = 0L;
    auto const [end, ec] = std::from_chars(s.data(), s.data() + s.size(), x);
    return ec == std::errc{} && end == s.data() + s.size() ? std::optional{x}
                                                           : std::nullopt;
  };
  auto const na = number(a);
  auto const nb = number(b);
  return na.has_value() && nb.has_value() ? *na < *nb : a < b;
}

// "IC 803", "ic803", "803": the category letters, if any, and the number.
std::optional<std::pair<std::string, std::uint32_t>> train_query(
    std::string const& folded) {
  auto s = std::string{};
  for (auto const c : folded) {
    if (c != ' ') {
      s.push_back(c);
    }
  }
  auto const digits = s.find_first_of("0123456789");
  if (digits == std::string::npos || s.size() - digits < 2U ||
      s.size() - digits > 6U || !all_digits(s.substr(digits)) ||
      !std::ranges::all_of(s.substr(0U, digits),
                           [](char const c) { return c >= 'a' && c <= 'z'; })) {
    return std::nullopt;
  }
  auto number = std::uint32_t{0U};
  std::from_chars(s.data() + digits, s.data() + s.size(), number);
  return std::pair{s.substr(0U, digits), number};
}

}  // namespace

api::BuszSearch search::operator()(boost::urls::url_view const& url) const {
  auto const query = api::buszSearch_params{url.params()};
  auto const& lang = query.language_;
  auto text = std::string_view{query.text_};
  while (!text.empty() && text.front() == ' ') {
    text.remove_prefix(1U);
  }
  while (!text.empty() && text.back() == ' ') {
    text.remove_suffix(1U);
  }
  auto const q = fold(text);
  auto const place = query.place_.and_then(
      [](std::string const& x) { return parse_location(x); });

  auto res = api::BuszSearch{};
  if (q.empty()) {
    return res;
  }

  // Routes: an exact line number first, then those it begins, then those
  // whose long name holds the words; the nearest to the map's centre first
  // within each, as "4" is Pécs's 4 in Pécs and Budapest's in Budapest.
  {
    struct match {
      int rank_;
      double distance_;
      std::string short_name_;
      n::source_idx_t src_;
      n::route_id_idx_t r_;
    };
    auto const digits = all_digits(q);
    auto matches = std::vector<match>{};
    for (auto src = n::source_idx_t{0U}; src != tt_.route_ids_.size(); ++src) {
      auto const& routes = tt_.route_ids_[src];
      for (auto r = n::route_id_idx_t{0U}; r != routes.route_id_trips_.size();
           ++r) {
        if (busz_patterns_.of_route(src, r) == nullptr) {
          continue;
        }
        auto short_name =
            std::string{tt_.translate(lang, routes.route_id_short_names_[r])};
        auto const s = fold(short_name);
        auto rank = 0;
        if (s == q) {
          rank = 0;
        } else if (s.starts_with(q)) {
          rank = 1;
        } else if (!digits && q.size() >= 3U &&
                   fold(tt_.translate(lang, routes.route_id_long_names_[r]))
                           .find(q) != std::string::npos) {
          rank = 2;
        } else {
          continue;
        }
        matches.push_back({rank, 0.0, std::move(short_name), src, r});
      }
    }
    if (place.has_value()) {
      for (auto& m : matches) {
        m.distance_ = std::numeric_limits<double>::max();
        for (auto const idx : *busz_patterns_.of_route(m.src_, m.r_)) {
          for (auto const l : busz_patterns_.patterns_[idx].stops_) {
            m.distance_ = std::min(
                m.distance_,
                geo::distance(place->pos_, tt_.locations_.coordinates_[l]));
          }
        }
      }
    }
    if (place.has_value()) {
      // A long name's words are places, so routes far from the map that
      // serve another town's Széchenyi tér are left out.
      std::erase_if(matches, [](match const& m) {
        return m.rank_ == 2 && m.distance_ > 50'000.0;
      });
    }
    std::ranges::sort(matches, [](match const& a, match const& b) {
      if (a.rank_ != b.rank_) {
        return a.rank_ < b.rank_;
      }
      if (a.distance_ != b.distance_) {
        return a.distance_ < b.distance_;
      }
      if (a.short_name_ != b.short_name_) {
        return less_line(a.short_name_, b.short_name_);
      }
      return std::tie(a.src_, a.r_) < std::tie(b.src_, b.r_);
    });
    matches.resize(std::min(matches.size(), kMaxRoutes));
    for (auto const& m : matches) {
      res.routes_.emplace_back(route_summary(tt_, tags_, m.src_, m.r_, lang));
    }
  }

  // Trains by number: the runs of yesterday, today and tomorrow (in
  // Hungary) not yet arrived and leaving within a day, the earliest first.
  if (auto const train = train_query(q); train.has_value()) {
    auto const* trips = busz_trains_.find(train->second);
    if (trips != nullptr) {
      auto const rt = std::atomic_load(&rt_);
      auto const rtt = rt->rtt_.get();
      auto const now = n::unixtime_t{std::chrono::duration_cast<n::i32_minutes>(
          query.time_.value_or(openapi::now())->time_since_epoch())};
      auto const today = date::sys_days{
          std::chrono::floor<date::days>(
              date::locate_zone("Europe/Budapest")->to_local(now))
              .time_since_epoch()};
      auto found = std::vector<std::pair<n::unixtime_t, api::BuszTrain>>{};
      for (auto const trip : *trips) {
        for (auto const day :
             {today - date::days{1}, today, today + date::days{1}}) {
          n::rt::resolve_trip(
              day, tt_, trip, day, std::nullopt,
              [&](n::rt::run const& r, n::trip_idx_t) {
                auto const fr = n::rt::frun{tt_, rtt, r};
                auto const first = fr[0];
                auto const last =
                    fr[static_cast<n::stop_idx_t>(r.stop_range_.size() - 1U)];
                auto const dep = first.time(n::event_type::kDep);
                if (last.time(n::event_type::kArr) < now ||
                    dep > now + std::chrono::hours{24}) {
                  return utl::continue_t::kBreak;
                }
                // The category asked for: IC, or the name's own words.
                auto const name = std::string{
                    first.trip_short_name(n::event_type::kDep, lang)};
                auto const category =
                    fold(first.route_short_name(n::event_type::kDep, lang));
                auto words = std::string{};
                for (auto const c : fold(name)) {
                  if (c != ' ') {
                    words.push_back(c);
                  }
                }
                if (!category.starts_with(train->first) &&
                    words.find(train->first) == std::string::npos) {
                  return utl::continue_t::kBreak;
                }

                auto out = api::BuszTrain{};
                out.tripId_ = tags_.id(tt_, first, n::event_type::kDep);
                out.tripShortName_ = name;
                out.routeId_ = tags_.route_id(first, n::event_type::kDep);
                out.routeShortName_ = std::string{
                    first.route_short_name(n::event_type::kDep, lang)};
                out.headsign_ =
                    std::string{first.direction(lang, n::event_type::kDep)};
                out.mode_ =
                    to_mode(first.get_clasz(n::event_type::kDep), kApiVersion);
                out.from_ = to_place(&tt_, &tags_, w_, pl_, matches_, ae_, tz_,
                                     lang, first);
                out.from_.scheduledDeparture_ =
                    first.scheduled_time(n::event_type::kDep);
                out.from_.departure_ = dep;
                out.to_ = to_place(&tt_, &tags_, w_, pl_, matches_, ae_, tz_,
                                   lang, last);
                out.to_.scheduledArrival_ =
                    last.scheduled_time(n::event_type::kArr);
                out.to_.arrival_ = last.time(n::event_type::kArr);
                out.realTime_ = fr.is_rt();
                out.cancelled_ = fr.is_cancelled();
                found.emplace_back(dep, std::move(out));
                return utl::continue_t::kBreak;
              });
        }
      }
      std::ranges::stable_sort(found, [](auto const& a, auto const& b) {
        return a.first < b.first;
      });
      for (auto& [_, t] : found) {
        if (res.trains_.size() == kMaxTrains) {
          break;
        }
        res.trains_.emplace_back(std::move(t));
      }
    }
  }

  // Stops and places from the geocoder, biased to the map's centre hard
  // enough that Pécs's Széchenyi tér beats the other towns'. Without them
  // if it fails: the rest still answers.
  if (t_ != nullptr && f_ != nullptr && tc_ != nullptr) {
    try {
      auto u = boost::urls::url{"/api/v1/geocode"};
      u.params().append({"text", std::string{text}});
      if (query.place_.has_value()) {
        u.params().append({"place", *query.place_});
      }
      u.params().append({"placeBias", "10"});
      if (lang.has_value() && !lang->empty()) {
        u.params().append(
            {"language", fmt::format("{}", fmt::join(*lang, ","))});
      }
      res.places_ = motis::ep::geocode{config_, w_,  pl_, matches_, &tt_,
                                       &tags_,  *t_, *f_, *tc_,     ae_}(u);
    } catch (std::exception const& e) {
      n::log(n::log_lvl::error, "motis.busz", "search: geocoding failed: {}",
             e.what());
    }
  }
  return res;
}

api::BuszClient client::operator()(boost::urls::url_view const&) const {
  auto res = api::BuszClient{};
  res.minimumVersion_ =
      config_.server_.has_value()
          ? config_.server_->busz_min_client_version_.value_or("0.0.0")
          : "0.0.0";
  return res;
}

}  // namespace motis::busz::ep
