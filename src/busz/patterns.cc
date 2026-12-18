#include "motis/busz/patterns.h"

#include <algorithm>
#include <map>
#include <tuple>

#include "fmt/format.h"

#include "nigiri/shapes_storage.h"
#include "nigiri/timetable.h"

#include "motis/tag_lookup.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

std::uint64_t route_key(n::source_idx_t const src,
                        n::route_id_idx_t const r) {
  return (static_cast<std::uint64_t>(to_idx(src)) << 32U) | to_idx(r);
}

// FNV-1a over the stop ids, each ended by a NUL: the legacy server's.
std::uint32_t stops_hash(n::timetable const& tt,
                         std::vector<n::location_idx_t> const& stops) {
  auto h = std::uint32_t{2166136261U};
  auto const add = [&](char const c) {
    h ^= static_cast<std::uint8_t>(c);
    h *= 16777619U;
  };
  for (auto const l : stops) {
    for (auto const c : tt.locations_.ids_[l].view()) {
      add(c);
    }
    add('\0');
  }
  return h;
}

// The most common value, ties going to the smallest.
template <typename T>
T dominant(std::vector<T> const& xs) {
  auto counts = std::map<T, unsigned>{};
  for (auto const& x : xs) {
    ++counts[x];
  }
  auto best = counts.begin();
  for (auto it = counts.begin(); it != counts.end(); ++it) {
    if (it->second > best->second) {
      best = it;
    }
  }
  return best->first;
}

struct trip_info {
  n::trip_idx_t trip_;
  n::duration_t first_dep_;  // in the feed's own times
  std::string_view id_;
  n::translation_idx_t headsign_;
  n::scoped_shape_idx_t shape_;
  bool direction_;
};

}  // namespace

patterns::patterns(n::timetable const& tt,
                   tag_lookup const& tags,
                   n::shapes_storage const* shapes) {
  auto const has_direction = [&](n::trip_idx_t const t) {
    return to_idx(t) < tt.trip_direction_id_.size() &&
           tt.trip_direction_id_.test(t);
  };

  for (auto src = n::source_idx_t{0U}; src != tt.route_ids_.size(); ++src) {
    auto const& routes = tt.route_ids_[src];
    for (auto r = n::route_id_idx_t{0U}; r != routes.route_id_trips_.size();
         ++r) {
      auto by_stops = std::map<std::vector<n::location_idx_t>,
                               std::vector<trip_info>>{};
      for (auto const trip : routes.route_id_trips_[r]) {
        auto const ranges = tt.trip_transport_ranges_[trip];
        if (ranges.empty()) {
          continue;
        }
        auto const [t, stop_range] = ranges.front();
        auto const seq = tt.route_location_seq_[tt.transport_route_[t]];

        auto stops = std::vector<n::location_idx_t>{};
        for (auto i = stop_range.from_; i != stop_range.to_; ++i) {
          stops.push_back(n::stop{seq[i]}.location_idx());
        }

        auto const [first_dep_offset, tz_offset] =
            tt.transport_first_dep_offset_[t].to_offset();
        auto const first_dep =
            tt.event_mam(t, stop_range.from_, n::event_type::kDep)
                .as_duration() +
            std::chrono::duration_cast<n::duration_t>(first_dep_offset) +
            tz_offset;

        auto headsign = n::translation_idx_t::invalid();
        auto const sections = tt.transport_section_directions_[t];
        if (!sections.empty()) {
          auto const h = sections.size() == 1U ? sections[0]
                                               : sections[stop_range.from_];
          if (h != n::kEmptyTranslation) {
            headsign = h;
          }
        }

        by_stops[std::move(stops)].push_back(trip_info{
            .trip_ = trip,
            .first_dep_ = first_dep,
            .id_ = tt.trip_id_strings_[tt.trip_ids_[trip].front()].view(),
            .headsign_ = headsign,
            .shape_ = shapes == nullptr ? n::scoped_shape_idx_t::invalid()
                                        : shapes->get_shape_idx(trip),
            .direction_ = has_direction(trip)});
      }

      auto route_patterns = std::vector<std::uint32_t>{};
      auto const route_id = fmt::format("{}_{}", tags.get_tag(src),
                                        routes.ids_.get(r));
      for (auto& [stops, trips] : by_stops) {
        std::ranges::sort(trips, [](trip_info const& a, trip_info const& b) {
          return std::tie(a.first_dep_, a.id_) < std::tie(b.first_dep_, b.id_);
        });

        auto p = pattern{.src_ = src,
                         .route_ = r,
                         .stops_ = stops,
                         .first_dep_ = trips.front().first_dep_};
        auto headsigns = std::vector<n::translation_idx_t>{};
        auto shaped = std::vector<n::scoped_shape_idx_t>{};
        auto directions = std::vector<bool>{};
        for (auto const& x : trips) {
          p.trips_.push_back(x.trip_);
          headsigns.push_back(x.headsign_);
          directions.push_back(x.direction_);
          if (x.shape_ != n::scoped_shape_idx_t::invalid()) {
            shaped.push_back(x.shape_);
          }
        }
        p.headsign_ = dominant(headsigns);
        p.direction_ = dominant(directions);
        if (!shaped.empty()) {
          auto const shape = dominant(shaped);
          p.shape_trip_ = std::ranges::find(trips, shape, &trip_info::shape_)
                              ->trip_;
        }

        auto id = fmt::format("{}-{:x}", route_id, stops_hash(tt, stops));
        for (auto i = 2U; by_id_.contains(id); ++i) {
          id = fmt::format("{}-{:x}-{}", route_id, stops_hash(tt, stops), i);
        }
        p.id_ = id;

        auto const idx = static_cast<std::uint32_t>(patterns_.size());
        by_id_.emplace(std::move(id), idx);
        for (auto const t : p.trips_) {
          by_trip_.emplace(t, idx);
        }
        route_patterns.push_back(idx);
        patterns_.push_back(std::move(p));
      }

      if (route_patterns.empty()) {
        continue;
      }
      std::ranges::sort(route_patterns, [&](std::uint32_t const a,
                                            std::uint32_t const b) {
        auto const& x = patterns_[a];
        auto const& y = patterns_[b];
        return std::tuple{x.direction_, -static_cast<long>(x.trips_.size()),
                          std::string_view{x.id_}} <
               std::tuple{y.direction_, -static_cast<long>(y.trips_.size()),
                          std::string_view{y.id_}};
      });
      by_route_.emplace(route_key(src, r), std::move(route_patterns));
    }
  }
}

pattern const* patterns::find(std::string_view const id) const {
  auto const it = by_id_.find(std::string{id});
  return it == end(by_id_) ? nullptr : &patterns_[it->second];
}

std::vector<std::uint32_t> const* patterns::of_route(
    n::source_idx_t const src, n::route_id_idx_t const r) const {
  auto const it = by_route_.find(route_key(src, r));
  return it == end(by_route_) ? nullptr : &it->second;
}

std::optional<std::uint32_t> patterns::of_trip(n::trip_idx_t const t) const {
  auto const it = by_trip_.find(t);
  return it == end(by_trip_) ? std::nullopt : std::optional{it->second};
}

}  // namespace motis::busz
