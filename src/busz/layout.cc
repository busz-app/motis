#include "motis/busz/layout.h"

#include <algorithm>
#include <map>
#include <ranges>
#include <set>
#include <string_view>
#include <tuple>

#include "fmt/format.h"

#include "rfl.hpp"
#include "rfl/yaml.hpp"

#include "utl/enumerate.h"
#include "utl/read_file.h"
#include "utl/verify.h"

#include "nigiri/logging.h"
#include "nigiri/shapes_storage.h"
#include "nigiri/timetable.h"

#include "motis/busz/feed_file.h"
#include "motis/busz/patterns.h"
#include "motis/config.h"
#include "motis/tag_lookup.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

// --- the overrides file ---------------------------------------------------

struct ov_main {
  std::optional<std::string> route;  // whose pattern, and colours
  std::optional<std::string> line;
  std::optional<std::string> name;
  std::vector<std::string> stops;
};

struct ov_member {
  std::string route;
  std::vector<std::string> stops;
  std::optional<std::string> letter;
  std::optional<std::string> note;
  std::optional<std::vector<std::string>> shapes;
};

struct ov_group {
  std::string id;
  std::vector<ov_main> mains;
  std::optional<std::vector<ov_member>> members;
};

struct ov_route {
  std::optional<std::vector<std::string>> notes;
  std::optional<std::vector<ov_group>> groups;
};

struct ov_name {
  std::string route;
  std::vector<std::string> stops;
  std::string name;
};

struct overrides {
  std::optional<std::map<std::string, ov_route>> routes;
  std::optional<std::vector<ov_name>> names;
};

// --- helpers --------------------------------------------------------------

std::uint64_t route_key(n::source_idx_t const src,
                        n::route_id_idx_t const r) {
  return (static_cast<std::uint64_t>(to_idx(src)) << 32U) | to_idx(r);
}

std::string_view name_of(n::timetable const& tt, n::location_idx_t const l) {
  return tt.get_default_translation(tt.locations_.names_[l]);
}

bool is_loop(n::timetable const& tt,
             std::vector<n::location_idx_t> const& stops) {
  return stops.size() > 2U &&
         name_of(tt, stops.front()) == name_of(tt, stops.back());
}

// What the timetable lacks of a layout: all counted, the first few named.
struct unmatched {
  template <typename... Args>
  void add(fmt::format_string<Args...> const f, Args&&... args) {
    if (count_++ < kNamed) {
      names_ += names_.empty() ? ": " : ", ";
      names_ += fmt::format(f, std::forward<Args>(args)...);
    }
  }

  static constexpr auto kNamed = 5U;
  unsigned count_{0U};
  std::string names_;
};

// Whether a's names are a run of b's.
bool is_run_of(n::timetable const& tt,
               std::vector<n::location_idx_t> const& a,
               std::vector<n::location_idx_t> const& b) {
  if (a.size() > b.size()) {
    return false;
  }
  for (auto i = 0U; i + a.size() <= b.size(); ++i) {
    auto all = true;
    for (auto j = 0U; j != a.size() && all; ++j) {
      all = name_of(tt, a[j]) == name_of(tt, b[i + j]);
    }
    if (all) {
      return true;
    }
  }
  return false;
}

std::string letter(std::size_t i) {
  auto out = std::string{};
  do {
    out.insert(out.begin(), static_cast<char>('A' + i % 26U));
    i = i / 26U;
  } while (i-- != 0U);
  return out;
}

constexpr auto kMaxListed = 3U;

variation describe(n::timetable const& tt,
                   std::vector<n::location_idx_t> const& p,
                   std::vector<n::location_idx_t> const& m) {
  auto const names = [&](std::vector<n::location_idx_t> const& stops) {
    auto out = std::vector<std::string_view>{};
    for (auto const l : stops) {
      out.push_back(name_of(tt, l));
    }
    return out;
  };
  auto const pn = names(p);
  auto const mn = names(m);
  auto const in = [](std::vector<std::string_view> const& xs,
                     std::string_view const x) {
    return std::ranges::find(xs, x) != end(xs);
  };

  auto v = variation{};
  if (pn.front() != mn.front()) {
    v.start_ = variation::end{
        .stop_ = p.front(),
        .kind_ = in(mn, pn.front())   ? variation::end_kind::kEarlier
                 : in(pn, mn.front()) ? variation::end_kind::kBeyond
                                      : variation::end_kind::kElsewhere};
  }
  if (pn.back() != mn.back()) {
    v.end_ = variation::end{
        .stop_ = p.back(),
        .kind_ = in(mn, pn.back())   ? variation::end_kind::kEarlier
                 : in(pn, mn.back()) ? variation::end_kind::kBeyond
                                     : variation::end_kind::kElsewhere};
  }

  // Between the first and the last stop both serve.
  auto first = pn.size();
  auto last = std::size_t{0U};
  for (auto i = 0U; i != pn.size(); ++i) {
    if (in(mn, pn[i])) {
      first = std::min(first, std::size_t{i});
      last = i;
    }
  }
  if (first < last) {
    auto seen = std::set<std::string_view>{};
    for (auto i = first + 1U; i < last && v.via_.size() < kMaxListed; ++i) {
      if (!in(mn, pn[i]) && seen.insert(pn[i]).second) {
        v.via_.push_back(p[i]);
      }
    }
    auto const mf = static_cast<std::size_t>(
        std::ranges::find(mn, pn[first]) - begin(mn));
    auto const ml = static_cast<std::size_t>(
        mn.rend() - std::ranges::find(mn.rbegin(), mn.rend(), pn[last]) - 1);
    seen.clear();
    for (auto i = mf + 1U; i < ml && v.skips_.size() < kMaxListed; ++i) {
      if (!in(pn, mn[i]) && seen.insert(mn[i]).second) {
        v.skips_.push_back(m[i]);
      }
    }
  }
  v.loop_ = is_loop(tt, p) && !is_loop(tt, m);
  return v;
}

// The main path a member is described against: the one sharing most of its
// stops' names, the first on a tie.
std::vector<n::location_idx_t> const* closest_main(
    n::timetable const& tt,
    std::vector<main_path> const& mains,
    std::vector<n::location_idx_t> const& p) {
  auto best = static_cast<std::vector<n::location_idx_t> const*>(nullptr);
  auto best_shared = -1;
  auto names = std::set<std::string_view>{};
  for (auto const l : p) {
    names.insert(name_of(tt, l));
  }
  for (auto const& m : mains) {
    auto shared = 0;
    for (auto const l : m.stops_) {
      shared += names.contains(name_of(tt, l)) ? 1 : 0;
    }
    if (shared > best_shared) {
      best = &m.stops_;
      best_shared = shared;
    }
  }
  return best;
}

main_path to_main(patterns const& ps, std::uint32_t const idx) {
  auto const& p = ps.patterns_[idx];
  return main_path{.id_ = p.id_,
                   .pattern_ = idx,
                   .src_ = p.src_,
                   .route_ = p.route_,
                   .stops_ = p.stops_};
}

}  // namespace

route_layout derive_layout(n::timetable const& tt,
                           patterns const& ps,
                           std::vector<std::uint32_t> const& route_patterns) {
  auto const all_loops = std::ranges::all_of(
      route_patterns,
      [&](std::uint32_t const p) { return is_loop(tt, ps.patterns_[p].stops_); });

  // route_patterns come by direction, then busiest first.
  auto by_group = std::vector<std::pair<std::string, std::vector<std::uint32_t>>>{};
  for (auto const idx : route_patterns) {
    auto const id = all_loops ? std::string{"0"}
                              : std::string{ps.patterns_[idx].direction_ ? "1"
                                                                         : "0"};
    if (by_group.empty() || by_group.back().first != id) {
      by_group.emplace_back(id, std::vector<std::uint32_t>{});
    }
    by_group.back().second.push_back(idx);
  }
  if (all_loops) {
    std::ranges::stable_sort(by_group.front().second, [&](auto a, auto b) {
      return ps.patterns_[a].trips_.size() > ps.patterns_[b].trips_.size();
    });
  }

  auto out = route_layout{};
  for (auto const& [id, pats] : by_group) {
    auto g = group{.id_ = id};
    auto const& busiest = ps.patterns_[pats.front()];
    g.mains_.push_back(to_main(ps, pats.front()));

    auto lettered = std::vector<std::uint32_t>{};
    for (auto const idx : pats | std::views::drop(1)) {
      auto const& p = ps.patterns_[idx];
      auto const ends = [&](std::vector<n::location_idx_t> const& s) {
        return std::pair{name_of(tt, s.front()), name_of(tt, s.back())};
      };
      auto const main =
          p.trips_.size() * 2U >= busiest.trips_.size() &&
          std::ranges::none_of(g.mains_, [&](main_path const& m) {
            return ends(m.stops_) == ends(p.stops_) ||
                   is_run_of(tt, p.stops_, m.stops_);
          });
      if (main) {
        g.mains_.push_back(to_main(ps, idx));
      } else {
        lettered.push_back(idx);
      }
    }

    for (auto const& m : g.mains_) {
      g.members_.push_back(member{.pattern_ = *m.pattern_});
    }
    std::ranges::sort(lettered, [&](std::uint32_t const a, std::uint32_t const b) {
      auto const& x = ps.patterns_[a];
      auto const& y = ps.patterns_[b];
      return std::tie(x.first_dep_, x.stops_) < std::tie(y.first_dep_, y.stops_);
    });
    for (auto const [i, idx] : utl::enumerate(lettered)) {
      auto const& stops = ps.patterns_[idx].stops_;
      g.members_.push_back(member{
          .pattern_ = idx,
          .letter_ = letter(i),
          .variation_ = describe(tt, stops, *closest_main(tt, g.mains_, stops))});
    }
    out.groups_.push_back(std::move(g));
  }
  return out;
}

layouts::layouts(n::timetable const& tt,
                 tag_lookup const& tags,
                 n::shapes_storage const* shapes,
                 patterns const& ps,
                 config const& c) {
  for (auto const& [key, route_patterns] : ps.by_route_) {
    routes_.emplace(key, derive_layout(tt, ps, route_patterns));
  }

  if (!c.timetable_.has_value()) {
    return;
  }
  for (auto const& [tag, d] : c.timetable_->datasets_) {
    if (!d.busz_layout_.has_value()) {
      continue;
    }
    auto const content = utl::read_file(d.busz_layout_->c_str());
    utl::verify(content.has_value(), "busz layout {}: cannot read {}", tag,
                *d.busz_layout_);
    auto const ov =
        rfl::yaml::read<overrides, rfl::DefaultIfMissing>(*content).value();
    auto const src = tags.get_src(tag);
    auto missing = unmatched{};

    // nigiri doesn't keep the feed's shape ids.
    auto shape_ids = hash_map<n::trip_idx_t, std::string>{};
    read_feed_trips(tt, src, d.path_, [&](feed_trip const& x) {
      if (!x.shape_id_.empty()) {
        shape_ids.emplace(x.trip_, x.shape_id_);
      }
    });

    auto const find_stops = [&](std::vector<std::string> const& ids) {
      auto out = std::vector<n::location_idx_t>{};
      for (auto const& id : ids) {
        if (auto const l = tags.find_location(tt, fmt::format("{}_{}", tag, id));
            l.has_value()) {
          out.push_back(*l);
        } else {
          missing.add("stop {}", id);
        }
      }
      return out;
    };
    auto const find_route = [&](std::string const& id) {
      return tt.route_ids_[src].ids_.find(id);
    };
    auto const find_pattern =
        [&](n::route_id_idx_t const r,
            std::vector<n::location_idx_t> const& stops)
        -> std::optional<std::uint32_t> {
      auto const* of_route = ps.of_route(src, r);
      if (of_route == nullptr) {
        return std::nullopt;
      }
      auto const it = std::ranges::find_if(*of_route, [&](std::uint32_t const p) {
        return ps.patterns_[p].stops_ == stops;
      });
      return it == end(*of_route) ? std::nullopt : std::optional{*it};
    };

    // Shapes between consecutive stops, for a main path no pattern runs.
    auto legs = hash_map<std::uint64_t, std::pair<n::trip_idx_t, n::stop_idx_t>>{};
    auto const leg_key = [](n::location_idx_t const a, n::location_idx_t const b) {
      return (static_cast<std::uint64_t>(to_idx(a)) << 32U) | to_idx(b);
    };
    auto const draw = [&](std::vector<n::location_idx_t> const& stops) {
      if (legs.empty() && shapes != nullptr) {
        for (auto const& p : ps.patterns_) {
          if (p.src_ != src || !p.shape_trip_.has_value()) {
            continue;
          }
          for (auto i = 0U; i + 1U < p.stops_.size(); ++i) {
            legs.emplace(leg_key(p.stops_[i], p.stops_[i + 1U]),
                         std::pair{*p.shape_trip_, static_cast<n::stop_idx_t>(i)});
          }
        }
      }
      auto line = std::vector<geo::latlng>{};
      for (auto i = 0U; i + 1U < stops.size(); ++i) {
        auto const it = legs.find(leg_key(stops[i], stops[i + 1U]));
        if (it != end(legs)) {
          auto const [trip, from] = it->second;
          auto const part = shapes->get_shape(
              trip, n::interval{from, static_cast<n::stop_idx_t>(from + 2U)});
          if (part.size() >= 2U) {
            line.insert(end(line), begin(part), end(part));
            continue;
          }
        }
        line.push_back(tt.locations_.coordinates_[stops[i]]);
        line.push_back(tt.locations_.coordinates_[stops[i + 1U]]);
      }
      return line;
    };

    for (auto const& x : ov.names.value_or(std::vector<ov_name>{})) {
      auto const r = find_route(x.route);
      auto const p = r.and_then(
          [&](n::route_id_idx_t const ri) { return find_pattern(ri, find_stops(x.stops)); });
      if (p.has_value()) {
        names_[*p] = x.name;
      } else {
        missing.add("route {}'s pattern named {}", x.route, x.name);
      }
    }

    for (auto const& [route_id, x] : ov.routes.value_or(std::map<std::string, ov_route>{})) {
      auto const r = find_route(route_id);
      if (!r.has_value()) {
        missing.add("route {}", route_id);
        continue;
      }
      auto& layout = routes_[route_key(src, *r)];
      layout.notes_ = x.notes.value_or(std::vector<std::string>{});

      auto groups = std::vector<group>{};
      for (auto const& og : x.groups.value_or(std::vector<ov_group>{})) {
        auto g = group{.id_ = og.id};
        for (auto const& om : og.mains) {
          auto const mr = om.route.has_value() ? find_route(*om.route) : r;
          auto stops = find_stops(om.stops);
          if (!mr.has_value() || stops.size() < 2U) {
            missing.add("route {} group {}'s main path {}", route_id, og.id,
                        om.name.value_or(""));
            continue;
          }
          auto m = main_path{.src_ = src,
                             .route_ = *mr,
                             .line_ = om.line.value_or(""),
                             .name_ = om.name.value_or(""),
                             .stops_ = stops};
          m.pattern_ = find_pattern(*mr, stops);
          if (m.pattern_.has_value()) {
            m.id_ = ps.patterns_[*m.pattern_].id_;
          } else {
            auto h = std::uint32_t{2166136261U};
            for (auto const l : stops) {
              for (auto const ch : tt.locations_.ids_[l].view()) {
                h = (h ^ static_cast<std::uint8_t>(ch)) * 16777619U;
              }
              h = (h ^ 0U) * 16777619U;
            }
            m.id_ = fmt::format("{}_{}-main-{:x}", tag, route_id, h);
            m.polyline_ = draw(stops);
          }
          g.mains_.push_back(std::move(m));
        }
        for (auto const& om : og.members.value_or(std::vector<ov_member>{})) {
          auto const mr = find_route(om.route);
          auto const p = mr.and_then([&](n::route_id_idx_t const ri) {
            return find_pattern(ri, find_stops(om.stops));
          });
          if (!p.has_value()) {
            missing.add("route {} group {}'s member {} of route {}", route_id,
                        og.id, om.letter.value_or("without a letter"),
                        om.route);
            continue;
          }
          auto mem = member{.pattern_ = *p,
                            .letter_ = om.letter.value_or(""),
                            .note_ = om.note.value_or("")};
          if (om.shapes.has_value()) {
            auto run = std::set<std::string_view>{};
            for (auto const t : ps.patterns_[*p].trips_) {
              auto const shape = shape_ids.find(t);
              if (shape != end(shape_ids) &&
                  std::ranges::contains(*om.shapes, shape->second)) {
                mem.trips_.push_back(t);
                run.insert(shape->second);
              }
            }
            for (auto const& shape : *om.shapes) {
              if (!run.contains(shape)) {
                missing.add("shape {} in route {} group {}", shape, route_id,
                            og.id);
              }
            }
            if (mem.trips_.empty()) {
              continue;
            }
          }
          if (!mem.letter_.empty() && mem.note_.empty() && !g.mains_.empty()) {
            auto const& stops = ps.patterns_[*p].stops_;
            mem.variation_ = describe(tt, stops, *closest_main(tt, g.mains_, stops));
          }
          g.members_.push_back(std::move(mem));
        }
        if (!g.mains_.empty()) {
          groups.push_back(std::move(g));
        }
      }
      if (!groups.empty()) {
        layout.groups_ = std::move(groups);
        layout.overridden_ = true;
      }
    }

    n::log(missing.count_ == 0U ? n::log_lvl::info : n::log_lvl::error,
           "motis.busz",
           "{}: layout from {}: {} routes, {} names, {} entries not found{}{}",
           tag, *d.busz_layout_,
           ov.routes.transform([](auto const& x) { return x.size(); }).value_or(0U),
           ov.names.transform([](auto const& x) { return x.size(); }).value_or(0U),
           missing.count_, missing.names_,
           missing.count_ > unmatched::kNamed ? ", …" : "");
  }
}

route_layout const* layouts::find(n::source_idx_t const src,
                                  n::route_id_idx_t const r) const {
  auto const it = routes_.find(route_key(src, r));
  return it == end(routes_) ? nullptr : &it->second;
}

std::string const* layouts::name(std::uint32_t const pattern) const {
  auto const it = names_.find(pattern);
  return it == end(names_) ? nullptr : &it->second;
}

}  // namespace motis::busz
