#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nigiri/types.h"

namespace nigiri {
struct timetable;
}  // namespace nigiri

namespace motis::busz {

// Lower case without accents, as a phone keyboard types it: "kertvaros" finds
// Kertváros. The feed's mis-transcoded vowels (õ for ő, û for ű) fold onto
// the same letters.
std::string fold(std::string_view);

// The routes calling at a stop, by short name, in line order: 2, 4, 4Y,
// 10, then the rest as text.
std::vector<std::string> route_short_names(nigiri::timetable const&,
                                           nigiri::location_idx_t,
                                           nigiri::lang_t const&);

// The trains by number: the leading digits of a rail trip's short name, as
// MÁV writes them ("37630 személyvonat").
struct train_numbers {
  explicit train_numbers(nigiri::timetable const&);

  std::vector<nigiri::trip_idx_t> const* find(std::uint32_t number) const;

  nigiri::hash_map<std::uint32_t, std::vector<nigiri::trip_idx_t>> trips_;
};

}  // namespace motis::busz
