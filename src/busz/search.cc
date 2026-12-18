#include "motis/busz/search.h"

#include <charconv>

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

train_numbers::train_numbers(n::timetable const& tt) {
  for (auto t = n::trip_idx_t{0U}; t != tt.n_trips(); ++t) {
    auto const ranges = tt.trip_transport_ranges_[t];
    if (ranges.empty()) {
      continue;
    }
    switch (tt.route_clasz_[tt.transport_route_[ranges[0].first]]) {
      case n::clasz::kHighSpeed:
      case n::clasz::kLongDistance:
      case n::clasz::kNight:
      case n::clasz::kRegional:
      case n::clasz::kSuburban: break;
      default: continue;
    }
    auto const name = tt.get_default_translation(tt.trip_short_names_[t]);
    auto number = std::uint32_t{0U};
    auto const [end, ec] =
        std::from_chars(name.data(), name.data() + name.size(), number);
    if (ec != std::errc{} || end == name.data()) {
      continue;
    }
    trips_[number].push_back(t);
  }
}

std::vector<n::trip_idx_t> const* train_numbers::find(
    std::uint32_t const number) const {
  auto const it = trips_.find(number);
  return it == end(trips_) ? nullptr : &it->second;
}

}  // namespace motis::busz
