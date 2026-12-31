#include "motis/busz/rail_network.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <numbers>
#include <string_view>
#include <tuple>
#include <utility>

#include "fmt/format.h"

#include "geo/latlng.h"
#include "geo/polyline.h"

#include "nigiri/shapes_storage.h"
#include "nigiri/timetable.h"

#include "motis/busz/patterns.h"
#include "motis/polyline.h"
#include "motis/tag_lookup.h"
#include "motis/types.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

// The classes the app draws as trains: MOTIS's RAIL without the metro.
bool is_train(n::clasz const c) {
  switch (c) {
    case n::clasz::kHighSpeed:
    case n::clasz::kLongDistance:
    case n::clasz::kNight:
    case n::clasz::kRegional:
    case n::clasz::kSuburban: return true;
    default: return false;
  }
}

// A leg some other train runs past stations is left out only when that
// train's way round is no longer than this against the straight line: a
// longer one is another line that meets this one at both ends.
constexpr auto kMaxDetour = 1.3;

// Points closer than this to the line kept are dropped: a few metres, about
// what the map draws a line's width as close in.
constexpr auto kSimplify = 5.0;  // metres

// Douglas-Peucker, in metres on the plane around the line's first point,
// which over a country is near enough.
geo::polyline simplify(geo::polyline const& line) {
  if (line.size() < 3U) {
    return line;
  }
  auto constexpr kMetresPerDegree = 111'320.0;
  auto const k = std::cos(line.front().lat() * std::numbers::pi / 180.0);
  auto const xy = [&](geo::latlng const& p) {
    return std::pair{p.lng() * k * kMetresPerDegree,
                     p.lat() * kMetresPerDegree};
  };
  auto const off = [&](geo::latlng const& p, geo::latlng const& a,
                       geo::latlng const& b) {
    auto const [px, py] = xy(p);
    auto const [ax, ay] = xy(a);
    auto const [bx, by] = xy(b);
    auto const dx = bx - ax;
    auto const dy = by - ay;
    auto const len = dx * dx + dy * dy;
    auto const t =
        len == 0.0
            ? 0.0
            : std::clamp(((px - ax) * dx + (py - ay) * dy) / len, 0.0, 1.0);
    return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
  };

  auto keep = std::vector<bool>(line.size(), false);
  keep.front() = keep.back() = true;
  auto todo = std::vector<std::pair<std::size_t, std::size_t>>{
      {0U, line.size() - 1U}};
  while (!todo.empty()) {
    auto const [from, to] = todo.back();
    todo.pop_back();
    auto farthest = from;
    auto most = 0.0;
    for (auto i = from + 1U; i < to; ++i) {
      auto const d = off(line[i], line[from], line[to]);
      if (d > most) {
        most = d;
        farthest = i;
      }
    }
    if (most > kSimplify) {
      keep[farthest] = true;
      todo.emplace_back(from, farthest);
      todo.emplace_back(farthest, to);
    }
  }
  auto out = geo::polyline{};
  for (auto i = 0U; i != line.size(); ++i) {
    if (keep[i]) {
      out.push_back(line[i]);
    }
  }
  return out;
}

n::location_idx_t station_of(n::timetable const& tt, n::location_idx_t l) {
  for (auto p = tt.locations_.parents_[l]; p != n::location_idx_t::invalid();
       p = tt.locations_.parents_[l]) {
    l = p;
  }
  return l;
}

std::uint64_t pair_key(n::location_idx_t const a, n::location_idx_t const b) {
  auto const x = to_idx(a);
  auto const y = to_idx(b);
  return (static_cast<std::uint64_t>(std::min(x, y)) << 32U) | std::max(x, y);
}

// A pattern's stations in order, a station called at twice in a row (two
// platforms of one) once, each with its first and last stop index.
struct call {
  n::location_idx_t station_;
  n::stop_idx_t first_, last_;
};

struct run {
  pattern const* pattern_;
  std::vector<call> calls_;
};

run to_run(n::timetable const& tt, pattern const& p) {
  auto out = run{&p, {}};
  auto& calls = out.calls_;
  for (auto i = n::stop_idx_t{0U}; i != p.stops_.size(); ++i) {
    auto const s = station_of(tt, p.stops_[i]);
    if (!calls.empty() && calls.back().station_ == s) {
      calls.back().last_ = i;
    } else {
      calls.push_back({s, i, i});
    }
  }
  return out;
}

// A run's way from its k-th station to the next, by its shape. Empty
// without one.
geo::polyline shape_of_leg(n::shapes_storage const* shapes,
                           run const& r,
                           std::size_t const k) {
  if (shapes == nullptr || !r.pattern_->shape_trip_.has_value()) {
    return {};
  }
  auto const part = shapes->get_shape(
      *r.pattern_->shape_trip_,
      n::interval{r.calls_[k].last_,
                  static_cast<n::stop_idx_t>(r.calls_[k + 1U].first_ + 1U)});
  return part.size() < 2U ? geo::polyline{}
                          : geo::polyline{begin(part), end(part)};
}

// Adds a leg to the line it goes on from, their joint once.
void append(geo::polyline& line, auto const from, auto const to) {
  auto const start = line.size();
  line.insert(end(line), from, to);
  if (start != 0U && line[start - 1U] == line[start]) {
    line.erase(begin(line) + static_cast<std::ptrdiff_t>(start));
  }
}

api::BuszRailLine to_line(geo::polyline const& line) {
  auto const x = to_polyline<6>(line);
  auto out = api::BuszRailLine{};
  out.points_ = x.points_;
  out.precision_ = x.precision_;
  out.length_ = x.length_;
  return out;
}

// Tells whether one of some runs goes from a station to another with
// stations between, and no long way round.
struct ways {
  ways(n::timetable const& tt, std::vector<run> const& runs)
      : tt_{tt}, runs_{runs} {
    for (auto r = 0U; r != runs.size(); ++r) {
      for (auto const& c : runs[r].calls_) {
        auto& list = at_[c.station_];
        if (list.empty() || list.back() != r) {
          list.push_back(r);
        }
      }
    }
  }

  bool covered(n::location_idx_t const from, n::location_idx_t const to) const {
    auto const pos = [&](n::location_idx_t const l) {
      return tt_.locations_.coordinates_[l];
    };
    auto const direct = geo::distance(pos(from), pos(to));
    auto const it = at_.find(from);
    if (it == end(at_)) {
      return false;
    }
    for (auto const r : it->second) {
      auto const& calls = runs_[r].calls_;
      for (auto i = 0U; i != calls.size(); ++i) {
        if (calls[i].station_ != from) {
          continue;
        }
        for (auto j = 0U; j != calls.size(); ++j) {
          if (calls[j].station_ != to || (i > j ? i - j : j - i) < 2U) {
            continue;
          }
          auto way = 0.0;
          for (auto k = std::min(i, j); k != std::max(i, j); ++k) {
            way += geo::distance(pos(calls[k].station_),
                                 pos(calls[k + 1U].station_));
          }
          if (way <= kMaxDetour * direct) {
            return true;
          }
        }
      }
    }
    return false;
  }

  n::timetable const& tt_;
  std::vector<run> const& runs_;
  hash_map<n::location_idx_t, std::vector<std::size_t>> at_;
};

// One route's lines: its longest run whole, then of the others, longest
// first, the stretches none before has. A run back the other way, or one
// turning short, has none. Simplified leg by leg, so that two routes sharing
// a stretch draw it alike.
//
// Stops of one name are one station here: some of the HÉV's have a platform
// for each direction and no station over them, and the way back would be a
// second line beside the first.
std::vector<geo::polyline> route_lines(n::timetable const& tt,
                                       n::shapes_storage const* shapes,
                                       std::vector<run> runs) {
  auto by_name = std::map<std::string_view, n::location_idx_t>{};
  for (auto& r : runs) {
    for (auto& c : r.calls_) {
      auto const name =
          tt.get_default_translation(tt.locations_.names_[c.station_]);
      c.station_ = by_name.emplace(name, c.station_).first->second;
    }
  }
  // Of two as long, the one with a shape for more of its legs, then the
  // busier. A shape nigiri can't tell the stops of apart is all in one leg.
  auto const rank = [&](run const& r) {
    auto shaped = 0U;
    for (auto k = 0U; k + 1U < r.calls_.size(); ++k) {
      shaped += shape_of_leg(shapes, r, k).empty() ? 0U : 1U;
    }
    return std::tuple{r.calls_.size(), shaped, r.pattern_->trips_.size()};
  };
  std::ranges::stable_sort(runs, std::greater<>{}, rank);
  auto const all = ways{tt, runs};
  auto drawn = hash_set<std::uint64_t>{};
  auto out = std::vector<geo::polyline>{};
  for (auto const& r : runs) {
    auto line = geo::polyline{};
    auto const finish = [&]() {
      if (!line.empty()) {
        out.push_back(std::exchange(line, {}));
      }
    };
    for (auto k = 0U; k + 1U < r.calls_.size(); ++k) {
      auto const a = r.calls_[k].station_;
      auto const b = r.calls_[k + 1U].station_;
      if (all.covered(a, b) || !drawn.insert(pair_key(a, b)).second) {
        finish();
        continue;
      }
      auto leg = shape_of_leg(shapes, r, k);
      if (leg.empty()) {
        leg = {tt.locations_.coordinates_[a], tt.locations_.coordinates_[b]};
      }
      leg = simplify(leg);
      append(line, begin(leg), end(leg));
    }
    finish();
  }
  return out;
}

struct leg {
  n::location_idx_t from_, to_;
  geo::polyline line_;  // from `from_` to `to_`
  bool shaped_{false};
  bool dropped_{false};
};

}  // namespace

rail_network::rail_network(n::timetable const& tt,
                           tag_lookup const& tags,
                           n::shapes_storage const* shapes,
                           patterns const& ps) {
  auto const pos = [&](n::location_idx_t const l) {
    return tt.locations_.coordinates_[l];
  };

  auto const clasz_of = [&](pattern const& p) {
    auto const t = tt.trip_transport_ranges_[p.trips_.front()].front().first;
    return tt.route_clasz_[tt.transport_route_[t]];
  };

  // --- The feeds with trains other than suburban ones ---
  auto railways = hash_set<n::source_idx_t>{};
  for (auto const& p : ps.patterns_) {
    if (p.trips_.empty()) {
      continue;
    }
    if (auto const c = clasz_of(p); is_train(c) && c != n::clasz::kSuburban) {
      railways.insert(p.src_);
    }
  }

  // --- Every train pattern's calls, and by route the metro's and those of
  // the suburban lines with a network of their own ---
  using by_route =
      std::map<std::pair<n::source_idx_t, n::route_id_idx_t>, std::vector<run>>;
  auto runs = std::vector<run>{};
  auto metro = by_route{};
  auto suburban = by_route{};
  for (auto const& p : ps.patterns_) {
    if (p.trips_.empty() || p.stops_.size() < 2U) {
      continue;
    }
    auto const c = clasz_of(p);
    if (!is_train(c) && c != n::clasz::kSubway) {
      continue;
    }
    if (auto r = to_run(tt, p); r.calls_.size() >= 2U) {
      auto& list = c == n::clasz::kSubway      ? metro[{p.src_, p.route_}]
                   : railways.contains(p.src_) ? runs
                                               : suburban[{p.src_, p.route_}];
      list.push_back(std::move(r));
    }
  }

  auto const add_routes = [&](by_route& routes_runs,
                              std::vector<api::BuszRailLine>& out) {
    for (auto& [key, of_route] : routes_runs) {
      auto const [src, r] = key;
      auto const& routes = tt.route_ids_[src];
      for (auto const& x : route_lines(tt, shapes, std::move(of_route))) {
        auto line = to_line(x);
        line.routeId_ =
            fmt::format("{}_{}", tags.get_tag(src), routes.ids_.get(r));
        line.routeShortName_ = std::string{
            tt.get_default_translation(routes.route_id_short_names_[r])};
        line.routeColor_ = n::to_str(routes.route_id_colors_[r].color_);
        out.push_back(std::move(line));
      }
    }
  };
  add_routes(metro, metro_);
  add_routes(suburban, lines_);

  // --- One leg a pair of stations, by the shape where any train has one ---
  auto legs = std::vector<leg>{};
  auto by_pair = hash_map<std::uint64_t, std::size_t>{};
  for (auto const& r : runs) {
    for (auto k = 0U; k + 1U < r.calls_.size(); ++k) {
      auto const& a = r.calls_[k];
      auto const& b = r.calls_[k + 1U];
      auto line = shape_of_leg(shapes, r, k);
      auto const shaped = !line.empty();
      if (!shaped) {
        line = {pos(a.station_), pos(b.station_)};
      }

      auto const [it, added] =
          by_pair.emplace(pair_key(a.station_, b.station_), legs.size());
      if (added) {
        legs.push_back({a.station_, b.station_, std::move(line), shaped});
      } else if (shaped && !legs[it->second].shaped_) {
        legs[it->second] = {a.station_, b.station_, std::move(line), true};
      }
    }
  }

  // --- Leave out the legs another train runs with stations between ---
  auto const trains = ways{tt, runs};
  for (auto& l : legs) {
    l.dropped_ = trains.covered(l.from_, l.to_);
  }

  // --- Join the legs through every station only two of them meet at ---
  auto ends = hash_map<n::location_idx_t, std::vector<std::size_t>>{};
  for (auto i = 0U; i != legs.size(); ++i) {
    if (!legs[i].dropped_) {
      ends[legs[i].from_].push_back(i);
      ends[legs[i].to_].push_back(i);
    }
  }
  auto used = std::vector<bool>(legs.size(), false);
  auto const walk = [&](std::size_t const first, n::location_idx_t const from) {
    auto line = geo::polyline{};
    auto const follow = [&](std::size_t const i, n::location_idx_t const via) {
      auto const& l = legs[i];
      auto const forward = l.from_ == via;
      if (forward) {
        append(line, begin(l.line_), end(l.line_));
      } else {
        append(line, l.line_.rbegin(), l.line_.rend());
      }
      used[i] = true;
      return forward ? l.to_ : l.from_;
    };
    auto station = follow(first, from);
    while (true) {
      auto const it = ends.find(station);
      if (it == end(ends) || it->second.size() != 2U) {
        break;
      }
      auto const& here = it->second;
      auto const next = used[here[0]] ? here[1] : here[0];
      if (used[next]) {
        break;
      }
      station = follow(next, station);
    }
    lines_.push_back(to_line(simplify(line)));
  };
  // From every end and junction first, then round what is left: loops.
  for (auto const& [station, list] : ends) {
    if (list.size() == 2U) {
      continue;
    }
    for (auto const i : list) {
      if (!used[i]) {
        walk(i, station);
      }
    }
  }
  for (auto i = 0U; i != legs.size(); ++i) {
    if (!legs[i].dropped_ && !used[i]) {
      walk(i, legs[i].from_);
    }
  }
}

}  // namespace motis::busz
