#include "motis/busz/feed_file.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <utility>

#include "utl/parser/csv_range.h"

#include "nigiri/loader/dir.h"
#include "nigiri/timetable.h"

namespace n = nigiri;

namespace motis::busz {

bool read_feed_file(std::string const& path,
                    std::string const& file,
                    std::function<void(std::string_view)> const& fn) {
  auto const in_memory = path.starts_with("\n#");
  if (!in_memory && !std::filesystem::exists(path)) {
    return false;
  }
  auto const dir =
      in_memory
          ? std::make_unique<n::loader::mem_dir>(n::loader::mem_dir::read(path))
          : n::loader::make_dir(path);
  if (!dir->exists(file)) {
    return false;
  }
  fn(dir->get_file(file).data());
  return true;
}

bool read_feed_trips(n::timetable const& tt,
                     n::source_idx_t const src,
                     std::string const& path,
                     std::function<void(feed_trip const&)> const& fn) {
  struct row {
    utl::csv_col<utl::cstr, UTL_NAME("trip_id")> trip_id_;
    utl::csv_col<utl::cstr, UTL_NAME("shape_id")> shape_id_;
    utl::csv_col<n::generic_string, UTL_NAME("trip_headsign")> headsign_;
  };
  return read_feed_file(path, "trips.txt", [&](std::string_view const csv) {
    utl::for_each_row<row>(csv, [&](row const& r) {
      auto const id = r.trip_id_->view();
      auto const ref = [&](auto const& x) {
        return std::pair{tt.trip_id_src_[x.first],
                         tt.trip_id_strings_[x.first].view()};
      };
      auto const it = std::ranges::lower_bound(
          tt.trip_id_to_idx_, std::pair{src, id}, std::less<>{}, ref);
      if (it != end(tt.trip_id_to_idx_) && ref(*it) == std::pair{src, id}) {
        fn(feed_trip{.trip_ = it->second,
                     .shape_id_ = r.shape_id_->view(),
                     .headsign_ = r.headsign_->view()});
      }
    });
  });
}

}  // namespace motis::busz
