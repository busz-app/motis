#include "motis/busz/rail_network.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

#include "geo/latlng.h"
#include "geo/polyline.h"

#include "nigiri/shapes_storage.h"
#include "nigiri/timetable.h"

#include "motis/busz/patterns.h"
#include "motis/polyline.h"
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

struct leg {
  n::location_idx_t from_, to_;
  geo::polyline line_;  // from `from_` to `to_`
  bool shaped_{false};
  bool dropped_{false};
};

}  // namespace

rail_network::rail_network(n::timetable const& tt,
                           n::shapes_storage const* shapes,
                           patterns const& ps) {
  auto const pos = [&](n::location_idx_t const l) {
    return tt.locations_.coordinates_[l];
  };

  // --- Every train pattern's calls ---
  auto runs = std::vector<std::pair<pattern const*, std::vector<call>>>{};
  for (auto const& p : ps.patterns_) {
    if (p.trips_.empty() || p.stops_.size() < 2U) {
      continue;
    }
    auto const t = tt.trip_transport_ranges_[p.trips_.front()].front().first;
    if (!is_train(tt.route_clasz_[tt.transport_route_[t]])) {
      continue;
    }
    auto calls = std::vector<call>{};
    for (auto i = n::stop_idx_t{0U}; i != p.stops_.size(); ++i) {
      auto const s = station_of(tt, p.stops_[i]);
      if (!calls.empty() && calls.back().station_ == s) {
        calls.back().last_ = i;
      } else {
        calls.push_back({s, i, i});
      }
    }
    if (calls.size() >= 2U) {
      runs.emplace_back(&p, std::move(calls));
    }
  }

  // --- One leg a pair of stations, by the shape where any train has one ---
  auto legs = std::vector<leg>{};
  auto by_pair = hash_map<std::uint64_t, std::size_t>{};
  for (auto const& [p, calls] : runs) {
    for (auto k = 0U; k + 1U < calls.size(); ++k) {
      auto const& a = calls[k];
      auto const& b = calls[k + 1U];
      auto line = geo::polyline{};
      if (shapes != nullptr && p->shape_trip_.has_value()) {
        auto const part = shapes->get_shape(
            *p->shape_trip_,
            n::interval{a.last_, static_cast<n::stop_idx_t>(b.first_ + 1U)});
        line.assign(begin(part), end(part));
      }
      auto const shaped = line.size() >= 2U;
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
  auto at = hash_map<n::location_idx_t, std::vector<std::size_t>>{};
  for (auto r = 0U; r != runs.size(); ++r) {
    for (auto const& c : runs[r].second) {
      auto& list = at[c.station_];
      if (list.empty() || list.back() != r) {
        list.push_back(r);
      }
    }
  }
  auto const covered = [&](leg const& l) {
    auto const direct = geo::distance(pos(l.from_), pos(l.to_));
    auto const it = at.find(l.from_);
    if (it == end(at)) {
      return false;
    }
    for (auto const r : it->second) {
      auto const& calls = runs[r].second;
      for (auto i = 0U; i != calls.size(); ++i) {
        if (calls[i].station_ != l.from_) {
          continue;
        }
        for (auto j = 0U; j != calls.size(); ++j) {
          if (calls[j].station_ != l.to_ ||
              (i > j ? i - j : j - i) < 2U) {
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
  };
  for (auto& l : legs) {
    l.dropped_ = covered(l);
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
    auto const append = [&](std::size_t const i, n::location_idx_t const via) {
      auto const& l = legs[i];
      auto const forward = l.from_ == via;
      auto const start = line.size();
      if (forward) {
        line.insert(end(line), begin(l.line_), end(l.line_));
      } else {
        line.insert(end(line), l.line_.rbegin(), l.line_.rend());
      }
      // The joint, once.
      if (start != 0U && line[start - 1U] == line[start]) {
        line.erase(begin(line) + static_cast<std::ptrdiff_t>(start));
      }
      used[i] = true;
      return forward ? l.to_ : l.from_;
    };
    auto station = append(first, from);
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
      station = append(next, station);
    }
    lines_.push_back(to_polyline<6>(simplify(line)));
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
