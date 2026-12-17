#include "motis/busz/endpoints/routes.h"

#include <algorithm>
#include <sstream>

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
  out.shortName_ = std::string{tt.translate(lang, routes.route_id_short_names_[r])};
  out.longName_ = std::string{tt.translate(lang, routes.route_id_long_names_[r])};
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

}  // namespace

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
          tt_.strings_
                  .try_get(tt_.providers_[routes.route_id_provider_[r]].id_)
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

  auto res = api::BuszRouteDetails{};
  res.route_ = to_api(tt_, tags_, src, r, query.language_);
  for (auto const idx : *of_route) {
    auto const& p = patterns_.patterns_[idx];

    auto out = api::BuszPattern{};
    out.id_ = p.id_;
    out.directionId_ = p.direction_ ? 1 : 0;
    out.headsign_ = std::string{
        p.headsign_ == n::translation_idx_t::invalid()
            ? tt_.translate(query.language_,
                            tt_.locations_.names_[p.stops_.back()])
            : tt_.translate(query.language_, p.headsign_)};
    out.tripCount_ = static_cast<std::int64_t>(p.trips_.size());

    auto line = geo::polyline{};
    for (auto const l : p.stops_) {
      out.stops_.emplace_back(to_place(&tt_, &tags_, w_, pl_, matches_, ae_,
                                       tz_, query.language_, tt_location{l}));
      line.push_back(tt_.locations_.coordinates_[l]);
    }
    if (shapes_ != nullptr && p.shape_trip_.has_value()) {
      auto const shape = shapes_->get_shape(*p.shape_trip_);
      if (shape.size() >= 2U) {
        line = geo::polyline{begin(shape), end(shape)};
      }
    }
    out.polyline_ = to_polyline<6>(line);
    res.patterns_.emplace_back(std::move(out));
  }
  return res;
}

api::BuszPatternTimetable pattern_timetable::operator()(
    boost::urls::url_view const& url) const {
  auto const query = api::buszPatternTimetable_params{url.params()};
  auto const* p = patterns_.find(query.id_);
  utl::verify<net::not_found_exception>(p != nullptr, "no pattern {}",
                                        query.id_);

  auto day = date::sys_days{};
  {
    auto in = std::istringstream{query.date_};
    in >> date::parse("%Y-%m-%d", day);
    utl::verify<net::bad_request_exception>(!in.fail(),
                                            "date not YYYY-MM-DD: {}",
                                            query.date_);
  }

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
          auto const n_stops =
              static_cast<n::stop_idx_t>(r.stop_range_.size());

          auto out = api::BuszTimetableTrip{};
          out.tripId_ = tags_.id(tt_, fr[0], n::event_type::kDep);
          out.realTime_ = fr.is_rt();
          out.cancelled_ = fr.is_cancelled();
          for (auto i = n::stop_idx_t{0U}; i != n_stops; ++i) {
            auto const s = fr[i];
            auto const ev = i + 1U == n_stops ? n::event_type::kArr
                                              : n::event_type::kDep;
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

}  // namespace motis::busz::ep
