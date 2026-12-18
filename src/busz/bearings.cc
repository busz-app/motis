#include "motis/busz/bearings.h"

#include <cmath>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <utility>
#include <vector>

#include "fmt/format.h"

#include "utl/parser/arg_parser.h"
#include "utl/parser/split.h"

#include "nigiri/loader/dir.h"
#include "nigiri/logging.h"
#include "nigiri/timetable.h"

#include "motis/config.h"
#include "motis/tag_lookup.h"

namespace n = nigiri;

namespace motis::busz {

namespace {

constexpr auto kFile = "stop_bearings.txt";

std::shared_mutex registry_mutex;
std::vector<std::pair<n::timetable const*, bearings const*>> registry;

}  // namespace

bearings::bearings(n::timetable const& tt,
                   tag_lookup const& tags,
                   config const& c)
    : bearing_(tt.n_locations(), std::numeric_limits<float>::quiet_NaN()) {
  if (!c.timetable_.has_value()) {
    return;
  }
  for (auto const& [tag, d] : c.timetable_->datasets_) {
    auto const& path = d.path_;
    auto const in_memory = path.starts_with("\n#");
    if (!in_memory && !std::filesystem::exists(path)) {
      continue;
    }
    auto const dir = in_memory ? std::make_unique<n::loader::mem_dir>(
                                     n::loader::mem_dir::read(path))
                               : n::loader::make_dir(path);
    if (!dir->exists(kFile)) {
      continue;
    }
    auto const file = dir->get_file(kFile);
    auto unknown = 0U;
    auto first = true;
    for (auto line : utl::lines(utl::cstr{file.data()})) {
      if (std::exchange(first, false)) {
        continue;  // stop_id,bearing
      }
      auto const [id, value] =
          utl::split<',', utl::cstr, utl::cstr>(line);
      if (id.empty() || value.empty()) {
        continue;
      }
      auto const l = tags.find_location(
          tt, fmt::format("{}_{}", tag, id.view()));
      if (!l.has_value()) {
        ++unknown;
        continue;
      }
      bearing_[*l] = static_cast<float>(utl::parse<double>(value));
      ++count_;
    }
    n::log(n::log_lvl::info, "motis.busz", "{}: {} stop bearings{}", tag,
           count_, unknown == 0U ? std::string{}
                                 : fmt::format(", {} for stops not loaded",
                                               unknown));
  }
}

std::optional<double> bearings::get(n::location_idx_t const l) const {
  if (to_idx(l) >= bearing_.size() || std::isnan(bearing_[l])) {
    return std::nullopt;
  }
  return bearing_[l];
}

void register_bearings(n::timetable const* tt, bearings const* b) {
  auto const lock = std::unique_lock{registry_mutex};
  std::erase_if(registry, [&](auto const& x) { return x.first == tt; });
  registry.emplace_back(tt, b);
}

void unregister_bearings(n::timetable const* tt) {
  auto const lock = std::unique_lock{registry_mutex};
  std::erase_if(registry, [&](auto const& x) { return x.first == tt; });
}

std::optional<double> stop_bearing(n::timetable const& tt,
                                   n::location_idx_t const l) {
  auto const lock = std::shared_lock{registry_mutex};
  for (auto const& [x, b] : registry) {
    if (x == &tt) {
      return b->get(l);
    }
  }
  return std::nullopt;
}

}  // namespace motis::busz
