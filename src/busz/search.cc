#include "motis/busz/search.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <optional>
#include <set>
#include <tuple>

#include "nigiri/timetable.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

char32_t base_letter(char32_t const c) {
  switch (c) {
    case U'á':
    case U'à':
    case U'â':
    case U'ä':
    case U'ã':
    case U'å':
    case U'Á':
    case U'À':
    case U'Â':
    case U'Ä':
    case U'Ã':
    case U'Å': return U'a';
    case U'é':
    case U'è':
    case U'ê':
    case U'ë':
    case U'É':
    case U'È':
    case U'Ê':
    case U'Ë': return U'e';
    case U'í':
    case U'ì':
    case U'î':
    case U'ï':
    case U'Í':
    case U'Ì':
    case U'Î':
    case U'Ï': return U'i';
    case U'ó':
    case U'ò':
    case U'ô':
    case U'ö':
    case U'õ':
    case U'ő':
    case U'Ó':
    case U'Ò':
    case U'Ô':
    case U'Ö':
    case U'Õ':
    case U'Ő': return U'o';
    case U'ú':
    case U'ù':
    case U'û':
    case U'ü':
    case U'ű':
    case U'Ú':
    case U'Ù':
    case U'Û':
    case U'Ü':
    case U'Ű': return U'u';
    default: return c;
  }
}

}  // namespace

std::string fold(std::string_view const s) {
  auto out = std::string{};
  out.reserve(s.size());
  for (auto i = std::size_t{0U}; i < s.size();) {
    auto const b = static_cast<unsigned char>(s[i]);
    if (b < 0x80U) {
      out.push_back(
          static_cast<char>(b >= 'A' && b <= 'Z' ? b - 'A' + 'a' : b));
      ++i;
      continue;
    }
    if ((b & 0xE0U) == 0xC0U && i + 1U < s.size()) {
      auto const c = static_cast<char32_t>(
          ((b & 0x1FU) << 6U) |
          (static_cast<unsigned char>(s[i + 1U]) & 0x3FU));
      auto const f = base_letter(c);
      if (f != c) {
        out.push_back(static_cast<char>(f));
      } else {
        out.append(s.substr(i, 2U));
      }
      i += 2U;
      continue;
    }
    out.push_back(s[i]);  // the rest goes through as it is
    ++i;
  }
  return out;
}

std::vector<api::BuszStopRoute> stop_routes(n::timetable const& tt,
                                            n::location_idx_t const l,
                                            n::lang_t const& lang) {
  // Each route once by name and colours: two feeds' "1" in the same green
  // draw one badge.
  using key = std::tuple<std::string, std::uint32_t, std::uint32_t>;
  auto routes = std::set<key>{};
  // Every transport: nigiri files trips with the same stops and class as
  // one route whatever their own route, the 1's and the 5's alike.
  auto seen = std::set<std::pair<n::source_idx_t, n::route_id_idx_t>>{};
  // A transport can run several trips one after the other (in-seat
  // transfers): only those with a section to or from this stop call here,
  // both where one hands over to the next.
  auto at_stop = std::vector<unsigned>{};
  for (auto const r : tt.location_routes_[l]) {
    at_stop.clear();
    auto const stops = tt.route_location_seq_[r];
    for (auto i = 0U; i != stops.size(); ++i) {
      if (n::stop{stops[i]}.location_idx() != l) {
        continue;
      }
      if (i != 0U) {
        at_stop.push_back(i - 1U);
      }
      if (i + 1U != stops.size()) {
        at_stop.push_back(i);
      }
    }
    for (auto const t : tt.route_transport_ranges_[r]) {
      auto const sections = tt.transport_to_trip_section_[t];
      // One entry stands for every section.
      auto const n = sections.size() == 1U ? 1U : at_stop.size();
      for (auto i = 0U; i != n; ++i) {
        auto const section = sections[sections.size() == 1U ? 0U : at_stop[i]];
        for (auto const trip : tt.merged_trips_[section]) {
          auto const src = tt.trip_id_src_[tt.trip_ids_[trip].front()];
          auto const route = tt.trip_route_id_[trip];
          if (seen.emplace(src, route).second) {
            auto const& ids = tt.route_ids_[src];
            auto const colors = ids.route_id_colors_[route];
            routes.emplace(std::string{tt.translate(
                               lang, ids.route_id_short_names_[route])},
                           to_idx(colors.color_), to_idx(colors.text_color_));
          }
        }
      }
    }
  }
  auto out = std::vector<key>{begin(routes), end(routes)};
  auto const number = [](std::string const& s) -> std::optional<long> {
    auto x = 0L;
    auto const [end, ec] = std::from_chars(s.data(), s.data() + s.size(), x);
    return ec == std::errc{} && end == s.data() + s.size() ? std::optional{x}
                                                           : std::nullopt;
  };
  // Stable over the set's order: one name's colours keep a fixed order.
  std::ranges::stable_sort(out, [&](key const& ka, key const& kb) {
    auto const& a = std::get<0>(ka);
    auto const& b = std::get<0>(kb);
    auto const na = number(a);
    auto const nb = number(b);
    if (na.has_value() != nb.has_value()) {
      return na.has_value();
    }
    return na.has_value() && *na != *nb ? *na < *nb : a < b;
  });
  auto api_routes = std::vector<api::BuszStopRoute>{};
  api_routes.reserve(out.size());
  for (auto& [name, color, text_color] : out) {
    auto r = api::BuszStopRoute{};
    r.shortName_ = std::move(name);
    r.color_ = n::to_str(n::color_t{color});
    r.textColor_ = n::to_str(n::color_t{text_color});
    api_routes.emplace_back(std::move(r));
  }
  return api_routes;
}

bool can_board(n::timetable const& tt, n::location_idx_t const l) {
  return std::ranges::any_of(tt.location_routes_[l], [&](auto const r) {
    auto const stops = tt.route_location_seq_[r];
    // Nothing leaves from a transport's last stop, whatever the feed allows.
    for (auto i = 0U; i + 1U < stops.size(); ++i) {
      auto const s = n::stop{stops[i]};
      if (s.location_idx() == l && s.in_allowed()) {
        return true;
      }
    }
    return false;
  });
}

std::string without_spaces(std::string_view const s) {
  auto out = std::string{};
  out.reserve(s.size());
  std::ranges::copy_if(s, std::back_inserter(out),
                       [](char const c) { return c != ' '; });
  return out;
}

trip_numbers::trip_numbers(n::timetable const& tt) {
  for (auto t = n::trip_idx_t{0U}; t != tt.n_trips(); ++t) {
    if (tt.trip_transport_ranges_[t].empty()) {
      continue;
    }
    auto const name = tt.get_default_translation(tt.trip_short_names_[t]);
    auto const number = name.substr(0U, name.find(' '));
    if (number.find_first_of("0123456789") == std::string_view::npos) {
      continue;
    }
    trips_[fold(number)].push_back(t);
  }
}

std::vector<n::trip_idx_t> const* trip_numbers::find(
    std::string_view const number) const {
  auto const it = trips_.find(std::string{number});
  return it == end(trips_) ? nullptr : &it->second;
}

}  // namespace motis::busz
