# busz.app's changes

This fork serves busz.app. Our code lives in `src/busz/`,
`include/motis/busz/` and `test/busz/`.
Changes to upstream files are small hooks marked `busz:`.

## Building

Build as upstream does. On a compiler newer than the one upstream supports
(GCC 16 here), configure with `--compile-no-warning-as-error`, every time
CMake is re-run:

```sh
mkdir -p build && cd build
CXX=g++ CC=gcc cmake --compile-no-warning-as-error -DCMAKE_BUILD_TYPE=Release -GNinja ..
ninja motis motis-test
cd .. && build/motis-test --gtest_filter='busz.*'
```

## Configuration

```yaml
timetable:
  update_interval: 15          # the default for every feed
  datasets:
    tuke:
      path: tuke.zip
      rt:
        - url: http://rttransit:8090/feeds/tuke/vp.pb
          update_interval: 10  # this feed's own interval
        - url: http://rttransit:8090/feeds/tuke/tu.pb
          update_interval: 10
```

- **Per-feed intervals.** The update rounds run at the shortest interval of
  any feed. A feed is fetched in the first round at least its own interval
  (less a second) after its last fetch; in the other rounds its last body is
  applied again, since each round rebuilds the realtime timetable from
  scratch. A failed fetch falls back to the last body for up to three of the
  feed's intervals.
  VDV AUS and SIRI feeds, which have no interval of their own, are fetched
  every round.
