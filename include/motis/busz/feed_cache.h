#pragma once

#include <chrono>
#include <optional>
#include <string>

namespace motis::busz {

// The last body fetched from one realtime feed, so that a feed polled less
// often than the update rounds run can be applied again in the rounds that
// don't fetch it: each round rebuilds the realtime timetable from scratch.
struct feed_cache {
  using clock = std::chrono::steady_clock;

  // Whether the feed is to be fetched in the round starting at `now`, which
  // runs `round` after the one before it: the first round at least the
  // feed's interval (less a second) after its last fetch.
  bool due(clock::time_point now, std::chrono::seconds round) const;

  // The body to apply when this round's fetch fails: the last one, while it
  // is less than three of the feed's intervals old.
  std::optional<std::string> fallback(clock::time_point now) const;

  void store(clock::time_point fetched, std::string body);

  std::chrono::seconds interval_{};
  std::optional<clock::time_point> fetched_{};
  std::string body_{};
};

}  // namespace motis::busz
