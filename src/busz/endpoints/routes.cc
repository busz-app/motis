#include "motis/busz/endpoints/routes.h"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

#include "date/date.h"
#include "fmt/format.h"

#include "utl/verify.h"

#include "net/bad_request_exception.h"
#include "net/not_found_exception.h"

#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/shapes_storage.h"
#include "nigiri/timetable.h"

#include "motis/busz/layout.h"
#include "motis/busz/patterns.h"
#include "motis/data.h"
#include "motis/place.h"
#include "motis/polyline.h"
#include "motis/tag_lookup.h"
#include "motis/timetable/clasz_to_mode.h"

namespace n = nigiri;

namespace motis::busz::ep {

namespace {

// The API version whose mode names /api/busz/ answers with.
constexpr auto kApiVersion = 6U;

api::BuszRoute to_api(n::timetable const& tt,
                      tag_lookup const& tags,
                      n::source_idx_t const src,
                      n::route_id_idx_t const r,
                      n::lang_t const& lang) {
  auto const& routes = tt.route_ids_[src];
  auto const& agency = tt.providers_[routes.route_id_provider_[r]];
  auto out = api::BuszRoute{};
  out.id_ = fmt::format("{}_{}", tags.get_tag(src), routes.ids_.get(r));
  out.shortName_ =
      std::string{tt.translate(lang, routes.route_id_short_names_[r])};
  out.longName_ =
      std::string{tt.translate(lang, routes.route_id_long_names_[r])};
  out.routeType_ = static_cast<std::int64_t>(to_idx(routes.route_id_type_[r]));
  out.color_ = n::to_str(routes.route_id_colors_[r].color_);
  out.textColor_ = n::to_str(routes.route_id_colors_[r].text_color_);
  out.agencyId_ = std::string{tt.strings_.try_get(agency.id_).value_or("?")};
  out.agencyName_ = std::string{tt.translate(lang, agency.name_)};

  auto const trips = routes.route_id_trips_[r];
  if (!trips.empty() && !tt.trip_transport_ranges_[trips[0]].empty()) {
    auto const t = tt.trip_transport_ranges_[trips[0]][0].first;
    out.mode_ = to_mode(tt.route_clasz_[tt.transport_route_[t]], kApiVersion);
  }
  return out;
}

std::optional<std::pair<n::source_idx_t, n::route_id_idx_t>> find_route(
    n::timetable const& tt, tag_lookup const& tags, std::string_view id) {
  auto const split = id.find('_');
  if (split == std::string_view::npos) {
    return std::nullopt;
  }
  auto const tag = id.substr(0U, split);
  if (!tags.tag_to_src_.contains(n::string{tag})) {
    return std::nullopt;
  }
  auto const src = tags.get_src(tag);
  if (to_idx(src) >= tt.route_ids_.size()) {
    return std::nullopt;
  }
  return tt.route_ids_[src]
      .ids_.find(id.substr(split + 1U))
      .transform([&](n::route_id_idx_t const r) { return std::pair{src, r}; });
}

api::BuszStopRef to_api(n::timetable const& tt,
                        tag_lookup const& tags,
                        n::location_idx_t const l,
                        n::lang_t const& lang) {
  return {.stopId_ = tags.id(tt, l),
          .name_ = std::string{tt.translate(lang, tt.locations_.names_[l])}};
}

api::BuszVariation to_api(n::timetable const& tt,
                          tag_lookup const& tags,
                          variation const& v,
                          n::lang_t const& lang) {
  auto const end = [&](variation::end const& e) {
    auto out = api::BuszVariationEnd{};
    auto const stop = to_api(tt, tags, e.stop_, lang);
    out.stopId_ = stop.stopId_;
    out.name_ = stop.name_;
    switch (e.kind_) {
      case variation::end_kind::kEarlier:
        out.kind_ = api::BuszVariationEndKindEnum::EARLIER;
        break;
      case variation::end_kind::kBeyond:
        out.kind_ = api::BuszVariationEndKindEnum::BEYOND;
        break;
      case variation::end_kind::kElsewhere:
        out.kind_ = api::BuszVariationEndKindEnum::ELSEWHERE;
        break;
    }
    return out;
  };
  auto out = api::BuszVariation{};
  out.start_ = v.start_.transform(end);
  out.end_ = v.end_.transform(end);
  for (auto const l : v.via_) {
    out.via_.emplace_back(to_api(tt, tags, l, lang));
  }
  for (auto const l : v.skips_) {
    out.skips_.emplace_back(to_api(tt, tags, l, lang));
  }
  out.loop_ = v.loop_;
  return out;
}

api::BuszGroupMember to_api(n::timetable const& tt,
                            tag_lookup const& tags,
                            patterns const& ps,
                            member const& x,
                            n::lang_t const& lang) {
  auto const& p = ps.patterns_[x.pattern_];
  auto const& routes = tt.route_ids_[p.src_];
  auto out = api::BuszGroupMember{};
  out.patternId_ = p.id_;
  out.routeId_ =
      fmt::format("{}_{}", tags.get_tag(p.src_), routes.ids_.get(p.route_));
  out.line_ =
      std::string{tt.translate(lang, routes.route_id_short_names_[p.route_])};
  if (!x.letter_.empty()) {
    out.letter_ = x.letter_;
  }
  if (!x.note_.empty()) {
    out.note_ = x.note_;
  }
  out.variation_ = x.variation_.transform(
      [&](variation const& v) { return to_api(tt, tags, v, lang); });
  return out;
}

geo::polyline pattern_line(n::timetable const& tt,
                           n::shapes_storage const* shapes,
                           pattern const& p) {
  if (shapes != nullptr && p.shape_trip_.has_value()) {
    auto const shape = shapes->get_shape(*p.shape_trip_);
    if (shape.size() >= 2U) {
      return geo::polyline{begin(shape), end(shape)};
    }
  }
  auto line = geo::polyline{};
  for (auto const l : p.stops_) {
    line.push_back(tt.locations_.coordinates_[l]);
  }
  return line;
}

std::optional<date::sys_days> parse_day(std::string const& s) {
  auto day = date::sys_days{};
  auto in = std::istringstream{s};
  in >> date::parse("%Y-%m-%d", day);
  return in.fail() ? std::nullopt : std::optional{day};
}

}  // namespace

api::BuszRoute route_summary(n::timetable const& tt,
                             tag_lookup const& tags,
                             n::source_idx_t const src,
                             n::route_id_idx_t const r,
                             n::lang_t const& lang) {
  return to_api(tt, tags, src, r, lang);
}

api::buszRoutes_response routes::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszRoutes_params{url.params()};

  auto res = api::buszRoutes_response{};
  for (auto src = n::source_idx_t{0U}; src != tt_.route_ids_.size(); ++src) {
    auto const& routes = tt_.route_ids_[src];
    for (auto r = n::route_id_idx_t{0U}; r != routes.route_id_trips_.size();
         ++r) {
      if (patterns_.of_route(src, r) == nullptr) {
        continue;  // runs nothing
      }
      if (query.agency_.has_value() &&
          tt_.strings_.try_get(tt_.providers_[routes.route_id_provider_[r]].id_)
                  .value_or("") != *query.agency_) {
        continue;
      }
      res.emplace_back(to_api(tt_, tags_, src, r, query.language_));
    }
  }
  return res;
}

api::BuszRouteDetails route::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszRoute_params{url.params()};
  auto const found = find_route(tt_, tags_, query.id_);
  utl::verify<net::not_found_exception>(found.has_value(), "no route {}",
                                        query.id_);
  auto const [src, r] = *found;
  auto const* of_route = patterns_.of_route(src, r);
  utl::verify<net::not_found_exception>(of_route != nullptr,
                                        "route {} runs nothing", query.id_);
  auto const& lang = query.language_;
  auto const place = [&](n::location_idx_t const l) {
    return to_place(&tt_, &tags_, w_, pl_, matches_, ae_, tz_, lang,
                    tt_location{l});
  };

  auto res = api::BuszRouteDetails{};
  res.route_ = to_api(tt_, tags_, src, r, lang);
  for (auto const idx : *of_route) {
    auto const& p = patterns_.patterns_[idx];

    auto out = api::BuszPattern{};
    out.id_ = p.id_;
    if (auto const* name = layouts_.name(idx); name != nullptr) {
      out.name_ = *name;
    }
    out.directionId_ = p.direction_ ? 1 : 0;
    out.headsign_ = std::string{
        p.headsign_ == n::translation_idx_t::invalid()
            ? tt_.translate(lang, tt_.locations_.names_[p.stops_.back()])
            : tt_.translate(lang, p.headsign_)};
    out.tripCount_ = static_cast<std::int64_t>(p.trips_.size());
    for (auto const l : p.stops_) {
      out.stops_.emplace_back(place(l));
    }
    out.polyline_ = to_polyline<6>(pattern_line(tt_, shapes_, p));
    res.patterns_.emplace_back(std::move(out));
  }

  auto const* layout = layouts_.find(src, r);
  if (layout == nullptr) {
    return res;
  }
  res.notes_ = layout->notes_;
  for (auto const& g : layout->groups_) {
    auto out = api::BuszRouteGroup{};
    out.id_ = g.id_;
    for (auto const& m : g.mains_) {
      auto const& routes = tt_.route_ids_[m.src_];
      auto main = api::BuszMainPath{};
      main.id_ = m.id_;
      if (m.pattern_.has_value()) {
        main.patternId_ = patterns_.patterns_[*m.pattern_].id_;
      }
      main.routeId_ = fmt::format("{}_{}", tags_.get_tag(m.src_),
                                  routes.ids_.get(m.route_));
      main.line_ = m.line_.empty()
                       ? std::string{tt_.translate(
                             lang, routes.route_id_short_names_[m.route_])}
                       : m.line_;
      main.color_ = n::to_str(routes.route_id_colors_[m.route_].color_);
      main.textColor_ =
          n::to_str(routes.route_id_colors_[m.route_].text_color_);
      if (!m.name_.empty()) {
        main.name_ = m.name_;
      }
      for (auto const l : m.stops_) {
        main.stops_.emplace_back(place(l));
      }
      main.polyline_ = to_polyline<6>(
          !m.polyline_.empty() || !m.pattern_.has_value()
              ? geo::polyline{begin(m.polyline_), end(m.polyline_)}
              : pattern_line(tt_, shapes_, patterns_.patterns_[*m.pattern_]));
      out.mainPaths_.emplace_back(std::move(main));
    }
    for (auto const& x : g.members_) {
      out.members_.emplace_back(to_api(tt_, tags_, patterns_, x, lang));
    }
    res.groups_.emplace_back(std::move(out));
  }
  return res;
}

api::BuszPatternTimetable pattern_timetable::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszPatternTimetable_params{url.params()};
  auto const* p = patterns_.find(query.id_);
  utl::verify<net::not_found_exception>(p != nullptr, "no pattern {}",
                                        query.id_);

  auto const parsed = parse_day(query.date_);
  utl::verify<net::bad_request_exception>(
      parsed.has_value(), "date not YYYY-MM-DD: {}", query.date_);
  auto const day = *parsed;

  auto const rt = std::atomic_load(&rt_);
  auto const rtt = rt == nullptr ? nullptr : rt->rtt_.get();

  auto res = api::BuszPatternTimetable{};
  res.patternId_ = p->id_;
  res.date_ = query.date_;
  for (auto const l : p->stops_) {
    res.stops_.emplace_back(to_place(&tt_, &tags_, w_, pl_, matches_, ae_, tz_,
                                     query.language_, tt_location{l}));
  }

  for (auto const trip : p->trips_) {
    n::rt::resolve_trip(
        day, tt_, trip, day, std::nullopt,
        [&](n::rt::run const& r, n::trip_idx_t) {
          auto const fr = n::rt::frun{tt_, rtt, r};
          auto const n_stops = static_cast<n::stop_idx_t>(r.stop_range_.size());

          auto out = api::BuszTimetableTrip{};
          out.tripId_ = tags_.id(tt_, fr[0], n::event_type::kDep);
          out.realTime_ = fr.is_rt();
          out.cancelled_ = fr.is_cancelled();
          for (auto i = n::stop_idx_t{0U}; i != n_stops; ++i) {
            auto const s = fr[i];
            auto const ev =
                i + 1U == n_stops ? n::event_type::kArr : n::event_type::kDep;
            auto time = api::BuszTimetableTime{};
            time.scheduledTime_ = s.scheduled_time(ev);
            if (fr.is_rt()) {
              time.time_ = s.time(ev);
              time.cancelled_ = s.is_cancelled();
            }
            out.times_.emplace_back(std::move(time));
          }
          res.trips_.emplace_back(std::move(out));
          return utl::continue_t::kBreak;
        });
  }
  auto const first = [](api::BuszTimetableTrip const& t) {
    return t.times_.empty() ? std::chrono::sys_seconds{}
                            : t.times_.front().scheduledTime_.time_;
  };
  std::ranges::stable_sort(res.trips_, [&](api::BuszTimetableTrip const& a,
                                           api::BuszTimetableTrip const& b) {
    return first(a) < first(b);
  });
  return res;
}

api::BuszGroupTimetable group_timetable::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszGroupTimetable_params{url.params()};
  auto const& lang = query.language_;
  auto const found = find_route(tt_, tags_, query.route_);
  utl::verify<net::not_found_exception>(found.has_value(), "no route {}",
                                        query.route_);
  auto const* layout = layouts_.find(found->first, found->second);
  utl::verify<net::not_found_exception>(layout != nullptr,
                                        "route {} runs nothing", query.route_);
  auto const g = std::ranges::find(layout->groups_, query.group_, &group::id_);
  utl::verify<net::not_found_exception>(g != end(layout->groups_),
                                        "route {} has no group {}",
                                        query.route_, query.group_);
  auto const stop = tags_.find_location(tt_, query.stop_);
  utl::verify<net::not_found_exception>(stop.has_value(), "no stop {}",
                                        query.stop_);
  auto const parsed = parse_day(query.date_);
  utl::verify<net::bad_request_exception>(
      parsed.has_value(), "date not YYYY-MM-DD: {}", query.date_);
  auto const day = *parsed;

  // The main path picked, whose own departures are printed unmarked.
  auto main = g->mains_.empty() ? nullptr : &g->mains_.front();
  if (query.main_.has_value()) {
    auto const it = std::ranges::find(g->mains_, *query.main_, &main_path::id_);
    utl::verify<net::not_found_exception>(it != end(g->mains_),
                                          "group {} has no main path {}",
                                          query.group_, *query.main_);
    main = &*it;
  }

  auto const rt = std::atomic_load(&rt_);
  auto const rtt = rt == nullptr ? nullptr : rt->rtt_.get();

  auto res = api::BuszGroupTimetable{};
  res.routeId_ = query.route_;
  res.groupId_ = g->id_;
  res.stopId_ = tags_.id(tt_, *stop);
  res.date_ = query.date_;

  // Which member lists each trip: the one naming it, else the pattern's
  // member naming none.
  auto lines = std::map<std::string, std::set<std::string>>{};
  // A letter's note is its earliest departure's member's: the website gives
  // one letter different notes on different shapes now and then.
  auto noted = std::map<std::string,
                        std::pair<std::chrono::sys_seconds, member const*>>{};
  auto done = std::set<std::uint32_t>{};
  for (auto const& first : g->members_) {
    if (!done.insert(first.pattern_).second) {
      continue;
    }
    auto const& p = patterns_.patterns_[first.pattern_];
    auto named = std::map<n::trip_idx_t, member const*>{};
    auto rest = static_cast<member const*>(nullptr);
    for (auto const& x : g->members_) {
      if (x.pattern_ != first.pattern_) {
        continue;
      }
      for (auto const t : x.trips_) {
        named.emplace(t, &x);
      }
      if (x.trips_.empty() && rest == nullptr) {
        rest = &x;
      }
    }

    for (auto i = 0U; i + 1U < p.stops_.size(); ++i) {
      if (p.stops_[i] != *stop) {
        continue;
      }
      for (auto const trip : p.trips_) {
        auto const it = named.find(trip);
        auto const* x = it != end(named) ? it->second : rest;
        if (x == nullptr) {
          continue;
        }
        // The main path's own trips go unmarked; those of its pattern the
        // layout letters apart keep their letter.
        auto const letter = main != nullptr && main->pattern_ == x->pattern_ &&
                                    x->trips_.empty()
                                ? std::string{}
                                : x->letter_;
        n::rt::resolve_trip(
            day, tt_, trip, day, std::nullopt,
            [&](n::rt::run const& r, n::trip_idx_t) {
              auto const fr = n::rt::frun{tt_, rtt, r};
              auto const s = fr[static_cast<n::stop_idx_t>(i)];
              if (!s.get_scheduled_stop().in_allowed()) {
                return utl::continue_t::kBreak;  // nobody boards here
              }
              auto out = api::BuszGroupDeparture{};
              out.tripId_ = tags_.id(tt_, s, n::event_type::kDep);
              out.routeShortName_ =
                  std::string{s.route_short_name(n::event_type::kDep, lang)};
              out.scheduledTime_ = s.scheduled_time(n::event_type::kDep);
              out.realTime_ = fr.is_rt();
              out.cancelled_ = fr.is_rt() && s.is_cancelled();
              if (fr.is_rt()) {
                out.time_ = s.time(n::event_type::kDep);
              }
              if (!letter.empty()) {
                out.letter_ = letter;
                lines[letter].insert(out.routeShortName_);
                auto const at = out.scheduledTime_.time_;
                auto const [n, fresh] = noted.try_emplace(letter, at, x);
                if (!fresh && at < n->second.first) {
                  n->second = {at, x};
                }
              }
              res.departures_.emplace_back(std::move(out));
              return utl::continue_t::kBreak;
            });
      }
    }
  }
  std::ranges::sort(res.departures_, [](api::BuszGroupDeparture const& a,
                                        api::BuszGroupDeparture const& b) {
    // The feed's own trip id breaks a tie, as the legacy server's did.
    return std::tuple{a.scheduledTime_.time_,
                      split_trip_id(a.tripId_).trip_id_} <
           std::tuple{b.scheduledTime_.time_,
                      split_trip_id(b.tripId_).trip_id_};
  });

  for (auto const& [letter, ls] : lines) {
    auto const* x = noted.at(letter).second;
    auto note = api::BuszTimetableNote{};
    note.letter_ = letter;
    note.lines_ = {begin(ls), end(ls)};
    if (!x->note_.empty()) {
      note.note_ = x->note_;
    }
    note.variation_ = x->variation_.transform(
        [&](variation const& v) { return to_api(tt_, tags_, v, lang); });
    res.notes_.emplace_back(std::move(note));
  }
  return res;
}

}  // namespace motis::busz::ep
