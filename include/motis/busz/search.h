#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nigiri/types.h"

#include "motis-api/motis-api.h"

namespace nigiri {
struct timetable;
}  // namespace nigiri

namespace motis::busz {

// Lower case without accents, as a phone keyboard types it: "kertvaros" finds
// Kertváros. The feed's mis-transcoded vowels (õ for ő, û for ű) fold onto
// the same letters.
std::string fold(std::string_view);

// The routes calling at a stop with their colours, in line order by short
// name: 2, 4, 4Y, 10, then the rest as text. Routes alike in name and
// colours show once.
std::vector<api::BuszStopRoute> stop_routes(nigiri::timetable const&,
                                            nigiri::location_idx_t,
                                            nigiri::lang_t const&);

// Whether a rider can ever board at a stop by the timetable: not at one
// where every trip ends or only sets down, as at a metro terminus's arrival
// platform.
bool can_board(nigiri::timetable const&, nigiri::location_idx_t);

std::string without_spaces(std::string_view);

// The trips by number: the first word of a trip's short name, folded. MÁV
// writes a train's number and name there ("37630 személyvonat"), Volánbusz a
// bus's line and run ("1135/37"), and the other feeds nothing.
struct trip_numbers {
  explicit trip_numbers(nigiri::timetable const&);

  std::vector<nigiri::trip_idx_t> const* find(std::string_view number) const;

  nigiri::hash_map<std::string, std::vector<nigiri::trip_idx_t>> trips_;
};

}  // namespace motis::busz
