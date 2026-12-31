# busz.app's changes

This fork serves busz.app. Our code lives in `src/busz/`,
`include/motis/busz/`, `test/busz/`, `proto/` and `cmake/busz.cmake`.
Changes to upstream files are small hooks marked `busz:`. Our API paths sit
under `/api/busz/` in `openapi.yaml`, between `# --- busz` markers.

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
  vehicle_max_age: 120         # seconds a reported position is kept (default 120)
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
- **Vehicle positions.** Any GTFS-RT feed's `vehicle` entities are read once
  the round's trip updates are applied, each resolved to its run like a
  trip update's descriptor. rttransit's `busz.VehicleDescriptor` extension
  (`proto/busz.proto`, kept identical to rttransit's copy) adds the model,
  air conditioning, detours, service state and how the trip was assigned.
  Nigiri's own vehicle-position mode, which infers delays from positions,
  stays off: rttransit sends trip updates.
- **Estimated positions.** A vehicle sent without a position (most of
  MÁV's trains) is placed where its run's times put it at the round's
  time: at a stop while it waits there, else along the shape by the share
  of the time between two stops that has passed. Only runs with realtime
  data are placed, and a run with a real fix is never also estimated.
- **Several vehicles on one trip.** An extra coach can run the same trip
  as the timetabled one (Volán's, both with the trip's id), but the trip's
  realtime is one vehicle's: the one its trip update names, which stands
  for the trip. Every other vehicle with a fix on it gets its own delay
  and next stop from where it is on the shape: at a stop, how long after
  the scheduled departure it is still there; between two, how far through
  the scheduled time between them it is against how far along the shape.
  A trip update naming none of them leaves all of them estimated, and a
  fix off the shape (150 m) leaves a vehicle without a delay rather than
  with another's.
- **Next stop.** A vehicle's next stop, whose headsign and delay
  `/api/busz/vehicles` gives, is the one its feed reports
  (`stop_id`, `current_stop_sequence`), as long as its trip calls there: by
  the times alone, an early bus is still short of stops it has left. A
  `stop_id` counts for more than a sequence that disagrees, a sequence of 0
  on its own for nothing, and where a trip calls at a stop twice, the
  sequence or else the time decides. Otherwise it is the first stop whose
  predicted time is still to come, and always one of the trip the feed has
  the vehicle on.
- **Trip headsigns.** Nigiri keeps what a trip shows between its stops
  (`stop_headsign`) and drops its `trip_headsign` if it shows anything else
  on the way. `/api/v6/trip` and the patterns of `/api/busz/route` give the
  `trip_headsign`, read back at the start from the `trips.txt` of the
  datasets with trips whose display changes (Tüke's and BKK's). A trip
  without one is called by the places it shows, each once, joined with
  ` ▶︎ `. Stop times, the lines nearby, vehicles and journeys still say what
  the vehicle shows at the stop.
- **Stop bearings.** A dataset's `stop_bearings.txt` (`stop_id,bearing`,
  written by busz.app's feedprep) gives each stop the direction of travel
  of the road it serves, in degrees clockwise from north. Every `Place` of
  a stop carries it as `bearing`, absent where the feed has none: 0 is
  north, not unknown.

## API

- `GET /api/busz/vehicles?min=&max=[&zoom=&outOfServiceZoom=]` lists the
  vehicles in a box, each with its trip's id, route, colours, mode, agency,
  headsign at its next stop and delay there (`delayEstimated` when it came
  from the vehicle's position, above). Vehicles out of service come back
  only when `zoom` is at least `outOfServiceZoom`; they keep the route their
  feed names, if any. `modes` (as `/api/v6/map/stops` takes them) keeps
  only the vehicles whose trip, or else route, is of one of them.
  Estimated ones say `estimated`.
- `GET /api/busz/rail-network` is the railway as the trains run it, built
  once per timetable: a line between every two stations a train runs
  between without a stop, along its shape where the feed has one and
  straight where it doesn't, joined into the longest lines that meet no
  other at a station between. A leg some other train runs with stations
  between (an express past a halt) is left out, as that train draws it,
  unless its way round is over 1.3 times the straight line. The routes of a
  feed whose only trains are suburban ones, BKK's HÉV, share no track with a
  railway: they come route by route as the metro does (below), with their
  `routeId`, `routeShortName` and `routeColor`, which no other line has.
  `modes=SUBWAY` answers with the metro instead, which the railway leaves
  out: each route's own lines, with its `routeId`, `routeShortName` and
  `routeColor`. A route's longest pattern is one line, whichever direction
  it runs; its other patterns add only the stretches it doesn't run, so a
  train turning short adds none and one to a depot a line of its own. Any
  other mode is a 400: a railway's routes are too many to draw apart, and
  nothing asks for them.
- `/api/v6/trip`'s leg carries `vehicles`, every vehicle on the trip with
  a fresh position, the one standing for it first and also as `vehicle`
  (of an in-seat pair's legs, each vehicle is on the leg of the trip it
  runs), its trip's `trip_headsign` as `headsign`, and `patternId` and `patternName`: the pattern its trip
  runs, and its name where the route's layout gives one.
- `/api/v6/map/stops` takes `withRoutes`: each stop with the routes calling
  there (`routes`: short name, colour and text colour), numbers first in
  order. Of trips run one after the other as an in-seat transfer, only
  those that call at the stop count: both where one becomes the other. A
  stop where nothing can be boarded by the timetable, every trip ending
  there or only setting down, has `pickupType` `NOT_ALLOWED`; any other has
  none.
- `/api/v5/map/trips` draws a run with a fresh fix from it: the stretch the
  vehicle is on starts at the fix, at the fix's time to the second, and
  arrives at the next stop no sooner than the rest of the way allows. The
  stretches it has passed are left out, and later ones start no sooner than
  the one before them ends, so a vehicle is never drawn twice. A run with
  several vehicles is drawn from the one standing for it. The stretch
  is the one whose shape passes nearest the fix (within 30 m of nearest),
  of those the closest in time; by time alone off the shape (150 m).
- `GET /api/busz/route?id=` is a route and its patterns: each distinct
  ordered stop list its trips run, with its `direction_id`, headsign and
  trip count (what most of its trips have), stops and shape. Patterns come
  by direction, the busiest first. A pattern's id is the route's followed
  by a hash of its stop ids, so it survives a reimport that leaves the
  stops alone; it is the legacy server's variant id with the dataset's tag
  in front. Patterns are built when the timetable is loaded (all four
  datasets: 31,211 in 0.14 s).
- `/api/v6/stoptimes` takes `routeId`: only that route's departures or
  arrivals. With a whole day's `window`, a route's timetable at a stop.
- `/api/busz/route` also lays the route out, as a timetable book does:
  `groups`, one per direction or one for a route of loops, each with the
  main paths a rider picks between and its `members`, every pattern whose
  departures its stop timetable lists, lettered unless printed unmarked.
  Derived, the main paths are the busiest pattern and any other running at
  least half as many trips to or from other ends; every other pattern gets
  a letter, by first departure then stop list, and a `variation`: where it
  starts or ends instead of its closest main path, what it serves on the
  way that the main path doesn't and what it leaves out, and whether it
  loops, for the app to word in its own languages. On Tüke's routes this
  picks 122 of the website's 136 main paths that are patterns of their own
  route.
- `GET /api/busz/group-timetable?route=&group=&stop=&date=[&main=]` is a
  group's departures at a stop on a service date, other routes' members
  included, the picked main path's own unmarked, with each letter's lines
  and note or variation.
- `GET /api/busz/nearby/stops?center=[&radius=&n=&time=]` is every stop
  within the radius (500 m by default, 1 km at most) that anything calls
  at, nearest first, each with its next `n` stop times as `stoptimes`
  lists them with `both`. Its `place` has `pickupType` as with
  `withRoutes` above, and in `modes` what calls at the stop itself, not
  anywhere in its station.
- `GET /api/busz/nearby/lines?center=[&radius=&n=&window=&time=]` is every
  line and headsign boarding within the radius, each at the nearest stop
  it boards at with its next `n` departures there (0: all to the end of
  the service day, 04:00 where the nearest stop is, or `window` seconds),
  the line leaving soonest first by its live time. A stop's next few
  departures are its frequent lines, so only here, where every departure
  around is, can the rarer ones be kept. On Tüke's stops it lists the
  same lines at the same stops as the legacy server.
- `GET /api/busz/search?text=[&place=&time=]` answers a search box in one
  round trip: the routes whose number is or begins with the text, or whose
  long name holds it without its accents (within 50 km of `place`), an
  exact number first and the nearest first; trips by number, a train's
  (`IC 803`, `803`) or a Volánbusz bus's (`1135/37`), from the first word of
  `trip_short_name`, not yet arrived and leaving within a day, those near
  `place` first; and `geocode`'s matches at `placeBias` 10, left out if it fails.
- `GET /api/busz/alerts[?near=&radius=&agency=&language=]` is every alert
  that names a route, a stop or an agency, newest first, in force or ended
  less than 30 days ago, each with the agencies, routes and stops it is
  about and an `id` that stays while its words and start do. `near` keeps
  those about something within `radius` (30 km by default) of it; `agency`
  those about that agency's service.

## Layout files

A dataset's `busz_layout` names a YAML file laying out the routes it names
in place of the derived layout (Tüke's is `overrides/tuke.yaml` in
busz-app/server, written once from the operator's website). Everything is
keyed by the feed's own ids and stop lists:

```yaml
routes:
  "400":                      # route_id
    notes: ["…"]
    groups:
      - id: O
        mains:                # a pattern's stops, or any stops: drawn
          - name: "…"         # along the dataset's shapes
            route: "472"      # whose pattern, or badge; the route's own if unset
            line: "4Y"        # the badge's text, if not the route's
            stops: ["54903", …]
        members:              # whose departures the stop timetable lists
          - route: "460"
            stops: [ … ]
            letter: A
            note: "…"
            shapes: ["709"]   # only its trips on these shape_ids, if set
names:                        # pattern names
  - route: "400"
    stops: [ … ]
    name: "…"
```

A member without `shapes` covers the pattern's trips that no other member of
the group names. A trip on a shape no member names, where every member of
its pattern in the group is limited to some, is left out. Trips are told
apart by shape because the operator reissues their ids and times with each
timetable, while its shapes stay; nigiri doesn't keep `shape_id`, so the
dataset's `trips.txt` is read for them when the server starts, and has to be
the one the timetable was imported from.

The load logs how many entries match nothing in the timetable and names the
first few, as an error when there are any: a sign the feed has moved on from
the file. A route left with no group keeps the derived one.
