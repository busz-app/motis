#include "motis/busz/feed_cache.h"

#include <algorithm>

namespace motis::busz {

bool feed_cache::due(clock::time_point const now,
                     std::chrono::seconds const round) const {
  // Rounds start on a fixed beat, so a feed polled every third round finds
  // its interval elapsed give or take the scheduler's jitter, which a second
  // of slack absorbs. No more: a feed must never be fetched sooner than its
  // interval allows (MÁV-Csoport bans a key polled faster than every 10 s),
  // so an interval that isn't a multiple of the round is rounded up to one.
  auto const slack = std::min(std::chrono::seconds{1}, round / 2);
  return !fetched_.has_value() || now - *fetched_ >= interval_ - slack;
}

std::optional<std::string> feed_cache::fallback(
    clock::time_point const now) const {
  if (!fetched_.has_value() || now - *fetched_ >= 3 * interval_) {
    return std::nullopt;
  }
  return body_;
}

void feed_cache::store(clock::time_point const fetched, std::string body) {
  fetched_ = fetched;
  body_ = std::move(body);
}

}  // namespace motis::busz
