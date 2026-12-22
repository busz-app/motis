#include "motis/busz/headsigns.h"

#include <algorithm>
#include <span>

#include "nigiri/logging.h"
#include "nigiri/timetable.h"

#include "motis/busz/feed_file.h"
#include "motis/config.h"
#include "motis/tag_lookup.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

constexpr auto kArrow = std::string_view{"\u25b6"};
constexpr auto kTextGlyph = std::string_view{"\ufe0e"};
constexpr auto kJoin = std::string_view{" \u25b6\ufe0e "};

std::string_view trim(std::string_view s) {
  auto const from = s.find_first_not_of(' ');
  return from == std::string_view::npos
             ? std::string_view{}
             : s.substr(from, s.find_last_not_of(' ') - from + 1U);
}

// What a trip shows between its stops: one entry for the whole transport,
// or one for each of the trip's own sections. Empty when it shows nothing.
std::span<n::translation_idx_t const> displays(n::timetable const& tt,
                                               n::trip_idx_t const trip) {
  auto const ranges = tt.trip_transport_ranges_[trip];
  if (ranges.empty()) {
    return {};
  }
  auto const [t, stops] = ranges.front();
  auto const sections = tt.transport_section_directions_[t];
  auto const all = std::span{sections.data(), sections.size()};
  return all.size() <= 1U ? all : all.subspan(stops.from_, stops.size() - 1U);
}

bool changes(std::span<n::translation_idx_t const> const x) {
  return std::ranges::adjacent_find(x, std::not_equal_to<>{}) != end(x);
}

}  // namespace

std::string join_places(std::vector<std::string_view> const& displays) {
  auto names = std::vector<std::string_view>{};
  auto out = std::string{};
  for (auto rest : displays) {
    while (!rest.empty()) {
      auto const arrow = rest.find(kArrow);
      auto const place = trim(rest.substr(0U, arrow));
      rest = arrow == std::string_view::npos
                 ? std::string_view{}
                 : rest.substr(arrow + kArrow.size());
      if (rest.starts_with(kTextGlyph)) {
        rest.remove_prefix(kTextGlyph.size());
      }
      // "Uránváros (igény esetén Patacs)" names Uránváros.
      auto const name = trim(place.substr(0U, place.find('(')));
      if (place.empty() || std::ranges::find(names, name) != end(names)) {
        continue;
      }
      names.push_back(name);
      if (!out.empty()) {
        out += kJoin;
      }
      out += place;
    }
  }
  return out;
}

headsigns::headsigns(n::timetable const& tt,
                     tag_lookup const& tags,
                     config const& c) {
  if (!c.timetable_.has_value()) {
    return;
  }
  auto changing = hash_set<n::source_idx_t>{};
  for (auto t = n::trip_idx_t{0U}; t != tt.n_trips(); ++t) {
    if (changes(displays(tt, t))) {
      changing.emplace(tt.trip_id_src_[tt.trip_ids_[t].front()]);
    }
  }
  for (auto const& [tag, d] : c.timetable_->datasets_) {
    auto const src = tags.get_src(tag);
    if (!changing.contains(src)) {
      continue;
    }
    auto const before = published_.size();
    read_feed_trips(tt, src, d.path_, [&](feed_trip const& x) {
      auto const shown = displays(tt, x.trip_);
      if (!x.headsign_.empty() &&
          (shown.empty() || changes(shown) ||
           tt.get_default_translation(shown.front()) != x.headsign_)) {
        published_.emplace(x.trip_, x.headsign_);
      }
    });
    n::log(n::log_lvl::info, "motis.busz",
           "{}: {} trips show something else than their headsign", tag,
           published_.size() - before);
  }
}

std::string headsigns::get(n::timetable const& tt,
                           n::trip_idx_t const trip,
                           n::lang_t const& lang) const {
  auto const shown = displays(tt, trip);
  if (auto const it = published_.find(trip); it != end(published_)) {
    // Shown somewhere on the way, it has its translations.
    auto const same =
        std::ranges::find_if(shown, [&](n::translation_idx_t const x) {
          return tt.get_default_translation(x) == it->second;
        });
    return same == end(shown) ? it->second
                              : std::string{tt.translate(lang, *same)};
  }
  if (shown.empty()) {
    return {};
  }
  if (!changes(shown)) {
    return std::string{tt.translate(lang, shown.front())};
  }
  auto texts = std::vector<std::string_view>{};
  for (auto const x : shown) {
    texts.push_back(tt.translate(lang, x));
  }
  return join_places(texts);
}

}  // namespace motis::busz
