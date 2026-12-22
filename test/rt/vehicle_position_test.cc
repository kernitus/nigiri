#include "gtest/gtest.h"

#include <limits>

#include "date/date.h"

#include "nigiri/loader/dir.h"
#include "nigiri/loader/load.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/rt/vehicle_position.h"
#include "nigiri/timetable.h"

#include "./util.h"

using namespace nigiri;
using namespace nigiri::rt;
using namespace std::chrono_literals;
using nigiri::test::to_unix;
namespace gtfsrt = transit_realtime;

namespace {

// The local time is one hour ahead of UTC.
constexpr auto kDay = date::sys_days{date::year{2026} / 12 / 9};
constexpr auto kObserved = kDay + 9h + 3min + 17s;
constexpr auto kSrc = source_idx_t{0U};

using trips_t = std::vector<std::string>;

loader::mem_dir test_files() {
  return loader::mem_dir::read(R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
local,City Bus,https://city.example,Europe/Brussels

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
A,Museum,53.35,-6.25
B,Square,53.36,-6.25
C,Station,53.37,-6.25

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
city,local,41,,3
coast,local,42,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,direction_id,block_id
city,day,bus,Station,0,
city,day,forecast,Station,,
city,day,night,Station,0,
city,day,loop,Square,1,
city,day,shift_1,Station,0,shift
city,day,shift_2,Museum,1,shift
coast,day,twin_1,Station,0,
coast,day,twin_2,Square,0,

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
bus,10:00:00,10:00:00,A,10
bus,10:03:00,10:04:00,B,20
bus,10:12:00,10:12:00,C,30
forecast,10:29:00,10:29:00,A,1
forecast,10:40:00,10:40:00,C,2
night,24:50:00,24:50:00,A,10
night,25:05:00,25:05:00,B,20
night,25:14:00,25:14:00,C,30
loop,12:00:00,12:00:00,A,1
loop,12:10:00,12:10:00,B,2
loop,12:20:00,12:20:00,C,3
loop,12:30:00,12:30:00,B,4
shift_1,14:00:00,14:00:00,A,1
shift_1,14:10:00,14:10:00,C,2
shift_2,14:20:00,14:20:00,C,1
shift_2,14:30:00,14:30:00,B,2
shift_2,14:40:00,14:40:00,A,3
twin_1,16:00:00,16:00:00,A,1
twin_1,16:20:00,16:20:00,C,2
twin_2,16:00:00,16:00:00,A,1
twin_2,16:10:00,16:10:00,B,2

# calendar_dates.txt
service_id,date,exception_type
day,20261209,1
day,20261210,1
)");
}

gtfsrt::FeedMessage message(date::sys_seconds const as_of,
                            bool const is_differential = false) {
  auto msg = gtfsrt::FeedMessage{};
  msg.mutable_header()->set_gtfs_realtime_version("2.0");
  msg.mutable_header()->set_timestamp(to_unix(as_of));
  msg.mutable_header()->set_incrementality(
      is_differential ? gtfsrt::FeedHeader::DIFFERENTIAL
                      : gtfsrt::FeedHeader::FULL_DATASET);
  return msg;
}

// Reports a vehicle at stop B.
gtfsrt::VehiclePosition& report(gtfsrt::FeedMessage& msg,
                                std::string const& entity_id,
                                std::string const& trip_id,
                                date::sys_seconds const observed,
                                std::string const& vehicle_id = "") {
  auto& entity = *msg.add_entity();
  entity.set_id(entity_id);
  auto& v = *entity.mutable_vehicle();
  v.mutable_trip()->set_trip_id(trip_id);
  v.mutable_trip()->set_start_date("20261209");
  if (!vehicle_id.empty()) {
    v.mutable_vehicle()->set_id(vehicle_id);
  }
  v.set_timestamp(to_unix(observed));
  v.mutable_position()->set_latitude(53.36F);
  v.mutable_position()->set_longitude(-6.25F);
  return v;
}

gtfsrt::TripDescriptor extra_trip() {
  auto td = gtfsrt::TripDescriptor{};
  td.set_trip_id("extra");
  td.set_route_id("city");
  td.set_start_date("20261209");
  td.set_start_time("10:04:00");
  td.set_schedule_relationship(gtfsrt::TripDescriptor::ADDED);
  return td;
}

struct rt_vehicle_position : public testing::Test {
  void add_trip(gtfsrt::TripDescriptor const& td) {
    auto msg = message(kObserved);
    auto& entity = *msg.add_entity();
    entity.set_id("added");
    auto& update = *entity.mutable_trip_update();
    *update.mutable_trip() = td;
    auto& from = *update.add_stop_time_update();
    from.set_stop_id("B");
    from.set_stop_sequence(1);
    from.mutable_departure()->set_time(
        static_cast<std::int64_t>(to_unix(kDay + 9h + 4min)));
    auto& to = *update.add_stop_time_update();
    to.set_stop_id("C");
    to.set_stop_sequence(2);
    to.mutable_arrival()->set_time(
        static_cast<std::int64_t>(to_unix(kDay + 9h + 13min)));
    update_trips(msg);
  }

  void update_trips(gtfsrt::FeedMessage const& msg) {
    ASSERT_EQ(
        1, gtfsrt_update_msg(tt_, rtt_, kSrc, "", msg).total_entities_success_);
  }

  void apply(gtfsrt::FeedMessage const& msg, std::uint32_t const feed_id = 0U) {
    reader_->apply(kSrc, feed_id, msg, live_time_);
  }

  std::vector<vehicle_position> const& write() {
    reader_->write(tt_, rtt_, live_time_);
    return rtt_.vehicle_positions_;
  }

  // The trips with a position and their first departures.
  trips_t trips() {
    auto ret = trips_t{};
    for (auto const& p : write()) {
      auto const fr = frun{tt_, &rtt_, p.run_};
      ret.push_back(fmt::format(
          "{} {}",
          p.run_.is_scheduled() ? tt_.trip_id_strings_[p.trip_].view()
                                : fr.id().id_,
          date::format("%d %R", fr[0U].time(event_type::kDep))));
    }
    return ret;
  }

  // The trips found for a single report of a vehicle.
  trips_t trips_of(gtfsrt::TripDescriptor const& td,
                   date::sys_seconds const observed = kObserved) {
    auto msg = message(observed);
    *report(msg, "x", "", observed).mutable_trip() = td;
    reader_.emplace();
    apply(msg);
    return trips();
  }

  timetable tt_{loader::load(test_files(), {kDay, kDay + date::days{2}})};
  rt_timetable rtt_{create_rt_timetable(tt_, kDay)};
  std::optional<vehicle_position_reader> reader_{std::in_place};
  std::optional<date::sys_seconds> live_time_;
};

gtfsrt::TripDescriptor by_id(std::string const& trip_id,
                             std::string const& date = "",
                             std::string const& time = "") {
  auto td = gtfsrt::TripDescriptor{};
  td.set_trip_id(trip_id);
  if (!date.empty()) {
    td.set_start_date(date);
  }
  if (!time.empty()) {
    td.set_start_time(time);
  }
  return td;
}

gtfsrt::TripDescriptor by_route(std::string const& route_id,
                                std::string const& time,
                                std::optional<std::uint32_t> const direction) {
  auto td = gtfsrt::TripDescriptor{};
  td.set_route_id(route_id);
  td.set_start_date("20261209");
  td.set_start_time(time);
  if (direction) {
    td.set_direction_id(*direction);
  }
  return td;
}

}  // namespace

TEST_F(rt_vehicle_position, describes_the_vehicle_of_a_trip) {
  auto msg = message(kObserved + 7s);
  auto& v = report(msg, "x", "bus", kObserved, "vehicle_a");
  v.set_current_stop_sequence(20U);
  v.set_current_status(gtfsrt::VehiclePosition::STOPPED_AT);
  apply(msg, 7U);

  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips());
  auto const& p = rtt_.vehicle_positions_.at(0U);
  EXPECT_EQ(7U, p.feed_id_);
  EXPECT_EQ("vehicle_a", p.vehicle_id_);
  EXPECT_FLOAT_EQ(53.36F, static_cast<float>(p.pos_.lat()));
  EXPECT_FLOAT_EQ(-6.25F, static_cast<float>(p.pos_.lng()));
  EXPECT_EQ(kObserved, p.observed_);
  EXPECT_EQ(stop_idx_t{1U}, p.stop_);
  EXPECT_EQ(stop_idx_t{1U}, p.nearby_stop_);
  EXPECT_EQ(20U, p.stop_sequence_);
  EXPECT_EQ(vehicle_stop_status::kStoppedAt, p.status_);
}

TEST_F(rt_vehicle_position, finds_trips_by_id) {
  auto const today = trips_t{"bus 09 09:00"};
  EXPECT_EQ(today, trips_of(by_id("bus", "20261209")));
  EXPECT_EQ(today, trips_of(by_id("bus", "20261209", "10:00:00")));
  EXPECT_EQ((trips_t{"bus 10 09:00"}), trips_of(by_id("bus", "20261210")));

  EXPECT_EQ(trips_t{}, trips_of(by_id("unknown", "20261209")));
  EXPECT_EQ(trips_t{}, trips_of(by_id("bus", "20261211")));
  for (auto const* time : {"10:01:00", "10:0:00", "10:00", "1x:00:00",
                           "10:60:00", "10:00:60", ":00:00", "010:00:00"}) {
    EXPECT_EQ(trips_t{}, trips_of(by_id("bus", "20261209", time))) << time;
  }
  for (auto const* date : {"20261309", "20261200", "2026129", "2026-12-09"}) {
    EXPECT_EQ(trips_t{}, trips_of(by_id("bus", date))) << date;
  }

  auto cancelled = by_id("bus", "20261209");
  cancelled.set_schedule_relationship(gtfsrt::TripDescriptor::CANCELED);
  EXPECT_EQ(trips_t{}, trips_of(cancelled));
}

TEST_F(rt_vehicle_position, finds_the_run_around_the_observation) {
  // 10:00 to 10:12, without a service date
  auto const bus = by_id("bus");
  auto const run = trips_t{"bus 09 09:00"};
  EXPECT_EQ(run, trips_of(bus, kDay + 8h + 30min));
  EXPECT_EQ(trips_t{}, trips_of(bus, kDay + 8h + 30min - 1s));
  EXPECT_EQ(run, trips_of(bus, kDay + 9h + 42min));
  EXPECT_EQ(trips_t{}, trips_of(bus, kDay + 9h + 42min + 1s));
  EXPECT_EQ((trips_t{"bus 10 09:00"}), trips_of(bus, kDay + 33h));

  // The night trip belongs to the service day before.
  for (auto const time : {23h + 50min, 24h + 5min}) {
    EXPECT_EQ((trips_t{"night 09 23:50"}),
              trips_of(by_id("night"), kDay + time));
  }
}

TEST_F(rt_vehicle_position, finds_trips_by_route_and_direction) {
  EXPECT_EQ((trips_t{"bus 09 09:00"}),
            trips_of(by_route("city", "10:00:00", 0U)));
  EXPECT_EQ(trips_t{}, trips_of(by_route("city", "10:00:00", 1U)));
  EXPECT_EQ(trips_t{}, trips_of(by_route("city", "10:00:00", 2U)));
  EXPECT_EQ(trips_t{}, trips_of(by_route("city", "10:00:00", {})));
  EXPECT_EQ(trips_t{}, trips_of(by_route("city", "10:01:00", 0U)));
  EXPECT_EQ(trips_t{}, trips_of(by_route("unknown", "10:00:00", 0U)));

  // Two trips fit.
  EXPECT_EQ(trips_t{}, trips_of(by_route("coast", "16:00:00", 0U)));

  // The timetable does not contain the direction of this trip.
  EXPECT_EQ(trips_t{}, trips_of(by_route("city", "10:29:00", 0U)));
  auto forecast = by_id("forecast", "20261209");
  forecast.set_direction_id(1U);
  EXPECT_EQ((trips_t{"forecast 09 09:29"}), trips_of(forecast));
}

TEST_F(rt_vehicle_position, needs_a_consistent_trip_descriptor) {
  auto td = by_id("bus", "20261209");
  td.set_route_id("city");
  td.set_direction_id(0U);
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips_of(td));
  td.set_direction_id(1U);
  EXPECT_EQ(trips_t{}, trips_of(td));
  td.set_direction_id(2U);
  EXPECT_EQ(trips_t{}, trips_of(td));
  td.set_direction_id(0U);
  td.set_route_id("coast");
  EXPECT_EQ(trips_t{}, trips_of(td));
}

TEST_F(rt_vehicle_position, finds_the_part_of_a_block) {
  auto msg = message(kDay + 13h + 20min);
  report(msg, "x", "shift_2", kDay + 13h + 20min).set_current_stop_sequence(2U);
  apply(msg);

  EXPECT_EQ((trips_t{"shift_2 09 13:20"}), trips());
  auto const& p = rtt_.vehicle_positions_.at(0U);
  EXPECT_EQ(3U, p.run_.stop_range_.size());
  EXPECT_NE(0U, p.run_.stop_range_.from_);
  EXPECT_EQ(stop_idx_t{1U}, p.stop_);
  EXPECT_EQ(stop_idx_t{1U}, p.nearby_stop_);
}

TEST_F(rt_vehicle_position, leaves_out_trips_merged_into_another) {
  tt_ = loader::load(
      loader::mem_dir::read(R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
local,City Bus,https://city.example,Europe/Brussels

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
A,Museum,53.35,-6.25
B,Square,53.36,-6.25

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
city,local,41,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,direction_id
city,day,original,Square,0
city,day,copy,Square,0

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
original,10:00:00,10:00:00,A,1
original,10:10:00,10:10:00,B,2
copy,10:00:00,10:00:00,A,1
copy,10:10:00,10:10:00,B,2

# calendar_dates.txt
service_id,date,exception_type
day,20261209,1
)"),
      {kDay, kDay + date::days{1}},
      {.merge_dupes_intra_src_ = true, .merge_dupes_inter_src_ = false});
  rtt_ = create_rt_timetable(tt_, kDay);

  auto const original = trips_of(by_id("original", "20261209"));
  auto const copy = trips_of(by_id("copy", "20261209"));
  EXPECT_EQ(1U, original.size() + copy.size());
}

TEST_F(rt_vehicle_position, matches_the_reported_stop) {
  struct test_case {
    std::string trip_id_;
    std::optional<std::string> stop_id_;
    std::optional<std::uint32_t> stop_sequence_;
    std::optional<stop_idx_t> expected_;
  };
  for (auto const& t :
       std::vector<test_case>{{"bus", "C", {}, stop_idx_t{2U}},
                              {"bus", {}, 20U, stop_idx_t{1U}},
                              {"bus", {}, 21U, {}},
                              {"bus", {}, {}, {}},
                              // The stop ID counts if both are present.
                              {"bus", "C", 20U, stop_idx_t{2U}},
                              {"bus", "unknown", 20U, {}},
                              // Of several visits, the last one counts.
                              {"loop", "B", {}, stop_idx_t{3U}},
                              {"loop", "B", 2U, stop_idx_t{3U}},
                              {"loop", {}, 2U, stop_idx_t{1U}}}) {
    auto msg = message(kObserved);
    auto& v = report(msg, "x", t.trip_id_, kObserved);
    if (t.stop_id_) {
      v.set_stop_id(*t.stop_id_);
    }
    if (t.stop_sequence_) {
      v.set_current_stop_sequence(*t.stop_sequence_);
    }
    v.set_current_status(gtfsrt::VehiclePosition::INCOMING_AT);
    apply(msg);

    ASSERT_EQ(1U, write().size());
    auto const& p = rtt_.vehicle_positions_.front();
    EXPECT_EQ(t.expected_, p.stop_);
    EXPECT_EQ(t.stop_sequence_, p.stop_sequence_);
    // The status refers to the stop sequence.
    EXPECT_EQ(t.stop_sequence_ ? std::optional{vehicle_stop_status::kIncomingAt}
                               : std::nullopt,
              p.status_);
  }
}

TEST_F(rt_vehicle_position, assumes_that_a_vehicle_is_in_transit) {
  auto msg = message(kObserved);
  report(msg, "x", "bus", kObserved).set_current_stop_sequence(20U);
  apply(msg);
  EXPECT_EQ(vehicle_stop_status::kInTransitTo, write().at(0U).status_);
}

TEST_F(rt_vehicle_position, finds_the_closest_stop) {
  // One thousandth of a degree of latitude is about 111 m.
  for (auto const& [trip_id, latitude, expected] :
       std::vector<std::tuple<std::string, float, std::optional<stop_idx_t>>>{
           {"bus", 53.36134F, stop_idx_t{1U}},
           {"bus", 53.36137F, std::nullopt},
           {"bus", 53.36866F, stop_idx_t{2U}},
           {"bus", 53.365F, std::nullopt},
           {"loop", 53.36F, stop_idx_t{1U}}}) {
    auto msg = message(kObserved);
    report(msg, "x", trip_id, kObserved)
        .mutable_position()
        ->set_latitude(latitude);
    apply(msg);
    ASSERT_EQ(1U, write().size());
    EXPECT_EQ(expected, rtt_.vehicle_positions_.front().nearby_stop_)
        << latitude;
  }
}

TEST_F(rt_vehicle_position, follows_added_trips) {
  auto const td = extra_trip();
  EXPECT_EQ(trips_t{}, trips_of(td));

  add_trip(td);
  EXPECT_EQ((trips_t{"extra 09 09:04"}), trips_of(td));
  auto const& p = rtt_.vehicle_positions_.at(0U);
  EXPECT_FALSE(p.run_.is_scheduled());
  EXPECT_TRUE(p.run_.is_rt());
  EXPECT_EQ(trip_idx_t::invalid(), p.trip_);
  EXPECT_EQ(stop_idx_t{0U}, p.nearby_stop_);

  // The start date and time have to match the local departure.
  auto other = td;
  other.set_start_time("10:05:00");
  EXPECT_EQ(trips_t{}, trips_of(other));
  other.clear_start_time();
  EXPECT_EQ((trips_t{"extra 09 09:04"}), trips_of(other));
  other.set_start_date("20261210");
  EXPECT_EQ(trips_t{}, trips_of(other));

  // Added trips only have positions around the time they operate.
  EXPECT_EQ(trips_t{}, trips_of(td, kDay + 9h + 44min));

  // Added trips are told apart, although none has a scheduled transport.
  auto second = td;
  second.set_trip_id("extra_2");
  add_trip(second);
  reader_.emplace();
  auto msg = message(kObserved);
  *report(msg, "x", "", kObserved).mutable_trip() = td;
  *report(msg, "y", "", kObserved).mutable_trip() = second;
  apply(msg);
  EXPECT_EQ((trips_t{"extra 09 09:04", "extra_2 09 09:04"}), trips());
}

TEST_F(rt_vehicle_position, leaves_out_cancelled_trips) {
  auto const td = by_id("bus", "20261209");
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips_of(td));

  auto msg = message(kObserved);
  auto& entity = *msg.add_entity();
  entity.set_id("cancelled");
  auto& trip = *entity.mutable_trip_update()->mutable_trip();
  trip = td;
  trip.set_schedule_relationship(gtfsrt::TripDescriptor::CANCELED);
  update_trips(msg);
  EXPECT_EQ(trips_t{}, trips());
  EXPECT_EQ((trips_t{"bus 10 09:00"}), trips_of(by_id("bus", "20261210")));
}

TEST_F(rt_vehicle_position, drops_contradicting_positions) {
  auto msg = message(kObserved + 1min);
  report(msg, "x", "bus", kObserved);
  report(msg, "y", "bus", kObserved).mutable_position()->set_longitude(-6.26F);
  report(msg, "z", "forecast", kObserved);
  auto newer = message(kObserved + 1min);
  report(newer, "x", "bus", kObserved + 1s, "newer");

  // A newer position settles the conflict, whichever feed is known first.
  for (auto const first_feed : {0U, 1U}) {
    reader_.emplace();
    apply(message(kObserved), first_feed);
    apply(msg, 0U);
    EXPECT_EQ((trips_t{"forecast 09 09:29"}), trips());
    apply(newer, 1U);
    EXPECT_EQ((trips_t{"bus 09 09:00", "forecast 09 09:29"}), trips());
    EXPECT_EQ("newer", rtt_.vehicle_positions_.front().vehicle_id_);
    apply(message(kObserved + 2min), 1U);
    EXPECT_EQ((trips_t{"forecast 09 09:29"}), trips());
  }
}

TEST_F(rt_vehicle_position, picks_equal_reports_in_a_fixed_order) {
  auto const vehicle = [&](std::vector<std::string> const& ids) {
    auto msg = message(kObserved);
    for (auto const& id : ids) {
      report(msg, "entity_" + id, "bus", kObserved, id);
    }
    apply(msg);
    EXPECT_EQ(1U, write().size());
    return rtt_.vehicle_positions_.at(0U).vehicle_id_;
  };
  EXPECT_EQ("a", vehicle({"a", "b", "c"}));
  EXPECT_EQ("a", vehicle({"c", "b", "a"}));
  EXPECT_EQ("a", vehicle({"b", "a", "c"}));
}

TEST_F(rt_vehicle_position, uses_the_latest_trip_of_a_vehicle) {
  auto msg = message(kObserved + 1min);
  report(msg, "x", "bus", kObserved, "vehicle_a");
  report(msg, "y", "forecast", kObserved + 1s, "vehicle_a");
  apply(msg);
  EXPECT_EQ((trips_t{"forecast 09 09:29"}), trips());

  // The vehicles of another feed are other vehicles.
  auto other = message(kObserved + 1min);
  report(other, "x", "bus", kObserved, "vehicle_a");
  apply(other, 1U);
  EXPECT_EQ((trips_t{"bus 09 09:00", "forecast 09 09:29"}), trips());
  apply(message(kObserved + 1min), 1U);

  // A vehicle cannot serve two trips at the same time.
  auto both = message(kObserved + 1min);
  report(both, "x", "bus", kObserved, "vehicle_a");
  report(both, "y", "forecast", kObserved, "vehicle_a");
  apply(both);
  EXPECT_EQ(trips_t{}, trips());

  // Vehicles without an ID are not compared.
  auto unidentified = message(kObserved + 1min);
  report(unidentified, "x", "bus", kObserved);
  report(unidentified, "y", "forecast", kObserved);
  apply(unidentified);
  EXPECT_EQ((trips_t{"bus 09 09:00", "forecast 09 09:29"}), trips());

  // The latest report ends the assignment, even if it contains no trip.
  auto idle = message(kObserved + 1min);
  report(idle, "x", "bus", kObserved, "vehicle_a");
  report(idle, "y", "", kObserved + 1s, "vehicle_a").clear_trip();
  apply(idle);
  EXPECT_EQ(trips_t{}, trips());
}

TEST_F(rt_vehicle_position, applies_messages_in_order) {
  auto const both = trips_t{"bus 09 09:00", "forecast 09 09:29"};
  auto msg = message(kObserved + 1s);
  report(msg, "x", "bus", kObserved);
  apply(msg);

  // A differential message leaves the other entities.
  auto addition = message(kObserved + 2s, true);
  report(addition, "y", "forecast", kObserved + 2s);
  apply(addition);
  EXPECT_EQ(both, trips());

  // An entity keeps its latest report.
  auto late = message(kObserved + 3s, true);
  report(late, "y", "bus", kObserved + 1s);
  apply(late);
  EXPECT_EQ(both, trips());

  auto deletion = message(kObserved + 4s, true);
  auto& entity = *deletion.add_entity();
  entity.set_id("y");
  entity.set_is_deleted(true);
  apply(deletion);
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips());

  // An older message changes nothing.
  apply(addition);
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips());

  // An unusable report replaces the previous one of its entity.
  auto unusable = message(kObserved + 5s, true);
  report(unusable, "x", "bus", kObserved + 5s).clear_position();
  apply(unusable);
  EXPECT_EQ(trips_t{}, trips());

  // A full message replaces all entities.
  apply(msg, 1U);
  auto replacement = message(kObserved + 6s);
  report(replacement, "y", "forecast", kObserved);
  apply(replacement, 1U);
  EXPECT_EQ((trips_t{"forecast 09 09:29"}), trips());
}

TEST_F(rt_vehicle_position, ignores_unusable_reports) {
  auto const is_used = [&](auto&& change) {
    auto msg = message(kObserved);
    report(msg, "x", "bus", kObserved);
    change(*msg.mutable_entity(0));
    reader_.emplace();
    apply(msg);
    return !write().empty();
  };
  EXPECT_TRUE(is_used([](auto&) {}));
  EXPECT_FALSE(is_used([](auto& e) { e.clear_id(); }));
  EXPECT_FALSE(is_used([](auto& e) { e.clear_vehicle(); }));
  EXPECT_FALSE(is_used([](auto& e) { e.set_is_deleted(true); }));
  EXPECT_FALSE(is_used([](auto& e) { e.mutable_vehicle()->clear_trip(); }));

  auto const is_used_at = [&](float const lat, float const lon) {
    return is_used([&](auto& e) {
      e.mutable_vehicle()->mutable_position()->set_latitude(lat);
      e.mutable_vehicle()->mutable_position()->set_longitude(lon);
    });
  };
  constexpr auto kNaN = std::numeric_limits<float>::quiet_NaN();
  constexpr auto kInf = std::numeric_limits<float>::infinity();
  EXPECT_TRUE(is_used_at(90.0F, 180.0F));
  EXPECT_TRUE(is_used_at(-90.0F, -180.0F));
  EXPECT_FALSE(is_used_at(90.1F, 0.0F));
  EXPECT_FALSE(is_used_at(-90.1F, 0.0F));
  EXPECT_FALSE(is_used_at(0.0F, 180.1F));
  EXPECT_FALSE(is_used_at(0.0F, -180.1F));
  EXPECT_FALSE(is_used_at(kNaN, 0.0F));
  EXPECT_FALSE(is_used_at(0.0F, kNaN));
  EXPECT_FALSE(is_used_at(kInf, 0.0F));
  EXPECT_FALSE(is_used([](auto& e) {
    e.mutable_vehicle()->mutable_position()->clear_latitude();
  }));
  EXPECT_FALSE(is_used([](auto& e) {
    e.mutable_vehicle()->mutable_position()->clear_longitude();
  }));

  auto const is_used_when_observed_at = [&](std::uint64_t const time) {
    return is_used([&](auto& e) { e.mutable_vehicle()->set_timestamp(time); });
  };
  EXPECT_TRUE(is_used_when_observed_at(to_unix(kObserved + 60s)));
  EXPECT_FALSE(is_used_when_observed_at(to_unix(kObserved + 61s)));
  EXPECT_TRUE(is_used_when_observed_at(to_unix(kObserved - 30min + 1s)));
  EXPECT_FALSE(is_used_when_observed_at(to_unix(kObserved - 30min)));
  EXPECT_FALSE(is_used_when_observed_at(0U));
  EXPECT_FALSE(
      is_used_when_observed_at(std::numeric_limits<std::uint64_t>::max()));
}

TEST_F(rt_vehicle_position, ignores_unusable_messages) {
  auto msg = message(kObserved);
  report(msg, "x", "bus", kObserved);

  auto undated = msg;
  undated.mutable_header()->clear_timestamp();
  apply(undated);
  EXPECT_EQ(trips_t{}, trips());

  reader_->apply(source_idx_t::invalid(), 0U, msg, std::nullopt);
  EXPECT_EQ(trips_t{}, trips());
  EXPECT_EQ(date::sys_seconds{}, reader_->current_time(std::nullopt));

  // The message can be up to a minute ahead of a live clock.
  live_time_ = kObserved - 61s;
  apply(msg);
  EXPECT_EQ(trips_t{}, trips());
  live_time_ = kObserved - 60s;
  apply(msg);
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips());
}

TEST_F(rt_vehicle_position, keeps_other_reports_if_one_is_malformed) {
  auto msg = message(kObserved);
  report(msg, "x", "bus", kObserved);
  auto& malformed = *report(msg, "y", "bus", kObserved).mutable_trip();
  malformed.set_start_date("99999999");
  malformed.set_start_time("99:99:99");
  apply(msg);
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips());
}

TEST_F(rt_vehicle_position, expires_on_a_live_clock) {
  live_time_ = kObserved;
  EXPECT_EQ(kObserved, reader_->current_time(live_time_));
  auto msg = message(kObserved);
  report(msg, "x", "bus", kObserved);
  apply(msg);
  live_time_ = kObserved + 30min - 1s;
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips());
  live_time_ = kObserved + 30min;
  EXPECT_EQ(trips_t{}, trips());

  // An expired report does not come back.
  live_time_ = kObserved;
  EXPECT_EQ(trips_t{}, trips());

  // The live clock counts, not the time of the message.
  live_time_ = kObserved + 30min;
  auto late = message(kObserved + 1s);
  report(late, "x", "bus", kObserved);
  apply(late);
  EXPECT_EQ(trips_t{}, trips());
}

TEST_F(rt_vehicle_position, expires_with_the_newest_feed_in_a_replay) {
  auto msg = message(kObserved);
  report(msg, "x", "bus", kObserved);
  apply(msg);
  EXPECT_EQ(kObserved, reader_->current_time(std::nullopt));
  apply(message(kObserved + 30min - 1s), 1U);
  EXPECT_EQ((trips_t{"bus 09 09:00"}), trips());
  apply(message(kObserved + 30min), 1U);
  EXPECT_EQ(kObserved + 30min, reader_->current_time(std::nullopt));
  EXPECT_EQ(trips_t{}, trips());
}

TEST_F(rt_vehicle_position, leaves_the_trips_as_they_are) {
  using namespace nigiri::test;
  add_trip(extra_trip());
  update_trips(to_feed_msg({trip{.trip_id_ = "bus",
                                 .delays_ = {{.stop_id_ = "B",
                                              .ev_type_ = event_type::kArr,
                                              .delay_minutes_ = 7}}}},
                           kObserved));

  auto const state = [&]() {
    auto times = std::vector<unixtime_t>{};
    for (auto const* trip_id : {"bus", "forecast", "night", "loop"}) {
      resolve_static_trip_id(kDay, tt_, kSrc, trip_id, kDay, std::nullopt,
                             [&](run r, trip_idx_t) {
                               resolve_rt(rtt_, r, trip_id, kSrc);
                               for (auto const stop : frun{tt_, &rtt_, r}) {
                                 if (stop.stop_idx_ != r.stop_range_.from_) {
                                   times.push_back(stop.time(event_type::kArr));
                                 }
                                 if (stop.stop_idx_ + 1U != r.stop_range_.to_) {
                                   times.push_back(stop.time(event_type::kDep));
                                 }
                               }
                               return utl::continue_t::kContinue;
                             });
    }
    auto traffic_days = std::vector<bitfield>{};
    for (auto const b : rtt_.transport_traffic_days_) {
      traffic_days.push_back(rtt_.traffic_days(b));
    }
    return std::tuple{std::move(times), std::move(traffic_days),
                      rtt_.n_rt_transports()};
  };

  auto const before = state();
  ASSERT_EQ(2U, std::get<2>(before));
  auto msg = message(kObserved);
  report(msg, "x", "bus", kObserved);
  report(msg, "y", "forecast", kObserved);
  *report(msg, "z", "", kObserved).mutable_trip() = extra_trip();
  apply(msg);
  EXPECT_EQ(3U, write().size());
  EXPECT_EQ(before, state());
}

TEST_F(rt_vehicle_position, serves_consecutive_real_time_timetables) {
  auto msg = message(kObserved);
  report(msg, "x", "bus", kObserved, "vehicle_a");
  apply(msg);
  auto const bus = trips_t{"bus 09 09:00"};
  EXPECT_EQ(bus, trips());

  // An update can start from a copy of the previous real-time timetable.
  rtt_ = rt_timetable{rtt_};
  EXPECT_EQ(bus, trips());
  auto moved = message(kObserved + 1s);
  report(moved, "x", "forecast", kObserved, "vehicle_a");
  apply(moved);
  EXPECT_EQ((trips_t{"forecast 09 09:29"}), trips());
  apply(message(kObserved + 2s));
  EXPECT_EQ(trips_t{}, trips());

  // It can also start from the timetable. The reports stay known.
  auto again = message(kObserved + 3s);
  report(again, "x", "bus", kObserved, "vehicle_a");
  apply(again);
  EXPECT_EQ(bus, trips());
  rtt_ = create_rt_timetable(tt_, kDay);
  EXPECT_TRUE(rtt_.vehicle_positions_.empty());
  EXPECT_EQ(bus, trips());
  EXPECT_EQ("vehicle_a", rtt_.vehicle_positions_.front().vehicle_id_);
}
