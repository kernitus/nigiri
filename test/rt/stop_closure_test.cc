#include "gtest/gtest.h"

#include "nigiri/loader/load.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/gtfsrt_update.h"

#include "../raptor_search.h"
#include "./util.h"

using namespace date;
using namespace std::chrono_literals;
using namespace nigiri;

namespace {

constexpr auto const kDay = 2024_y / January / 1;
constexpr auto const kEnd = 2024_y / December / 31;
constexpr auto const kSrc = source_idx_t{0U};

auto schedule() {
  return loader::load(loader::mem_dir::read(R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
M,Metro,https://example.org,Etc/UTC

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station
A,A,40.0,-73.0,0,
station,Station,40.1,-73.1,1,
B,B,40.1,-73.1,0,station
C,C,40.2,-73.2,0,

# calendar.txt
service_id,monday,tuesday,wednesday,thursday,friday,saturday,sunday,start_date,end_date
daily,1,1,1,1,1,1,1,20240101,20241231

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
green,M,Green,,0

# trips.txt
route_id,service_id,trip_id,direction_id
green,daily,first,1
green,daily,second,1
green,daily,return,0
green,daily,unlabelled,

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
first,10:00:00,10:00:00,A,1
first,10:10:00,10:12:00,B,2
first,10:20:00,10:20:00,C,3
second,10:30:00,10:30:00,A,1
second,10:40:00,10:42:00,B,2
second,10:50:00,10:50:00,C,3
return,10:00:00,10:00:00,C,1
return,10:10:00,10:12:00,B,2
return,10:20:00,10:20:00,A,3
unlabelled,10:30:00,10:30:00,C,1
unlabelled,10:40:00,10:42:00,B,2
unlabelled,10:50:00,10:50:00,A,3
)"),
                      {kDay, kEnd});
}

auto closure(unixtime_t const from, unixtime_t const to) {
  auto msg = test::to_msg({}, sys_days{kDay});
  auto* entity = msg.add_entity();
  entity->set_id("platform-works");
  auto* alert = entity->mutable_alert();
  alert->set_effect(transit_realtime::Alert::NO_SERVICE);
  auto* period = alert->add_active_period();
  period->set_start(test::to_unix(from));
  period->set_end(test::to_unix(to));
  auto* selector = alert->add_informed_entity();
  selector->set_agency_id("M");
  selector->set_route_type(0);
  selector->set_route_id("green");
  selector->set_direction_id(1);
  selector->set_stop_id("station");
  return msg;
}

}  // namespace

TEST(rt, stop_closure_requires_a_recorded_direction_for_a_one_way_closure) {
  auto const tt = schedule();
  auto const day = sys_days{kDay};
  auto rtt = rt::create_rt_timetable(tt, day);
  auto msg = closure(day, day + 24h);
  msg.mutable_entity(0)
      ->mutable_alert()
      ->mutable_informed_entity(0)
      ->set_direction_id(0);
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  // The earlier tram explicitly matches. The later one has no direction.
  auto const next =
      test::raptor_search(tt, &rtt, "C", "B", unixtime_t{day + 10h});
  ASSERT_FALSE(next.empty());
  EXPECT_EQ(next.begin()->arrival_time(), day + 10h + 40min);
}

TEST(rt, stop_closure_requires_a_unique_valid_dated_trip_selector) {
  auto const service_day = sys_days{2024_y / March / 1};
  auto const event_day = service_day + days{1};
  auto const tt = loader::load(
      loader::mem_dir::read(R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
M,Metro,https://example.org,Etc/UTC

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
A,A,40.0,-73.0
station,Station,40.1,-73.1
C,C,40.2,-73.2

# calendar.txt
service_id,monday,tuesday,wednesday,thursday,friday,saturday,sunday,start_date,end_date
daily,1,1,1,1,1,1,1,20240301,20240302

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
green,M,Green,,0

# trips.txt
route_id,service_id,trip_id,direction_id
green,daily,first,1
green,daily,second,1
green,daily,third,1

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
first,24:00:00,24:00:00,A,1
first,24:10:00,24:10:00,station,2
first,24:20:00,24:20:00,C,3
second,24:00:00,24:00:00,A,1
second,24:15:00,24:15:00,station,2
second,24:25:00,24:25:00,C,3
third,24:00:00,24:00:00,A,1
third,24:20:00,24:20:00,station,2
third,24:30:00,24:30:00,C,3
)"),
      {service_day, event_day + days{1}},
      {.merge_dupes_intra_src_ = false, .merge_dupes_inter_src_ = false});
  auto rtt = rt::create_rt_timetable(tt, event_day);
  auto msg = closure(event_day, event_day + 1h);
  auto* trip = msg.mutable_entity(0)
                   ->mutable_alert()
                   ->mutable_informed_entity(0)
                   ->mutable_trip();
  trip->set_route_id("green");
  trip->set_direction_id(1);
  trip->set_start_date("20240301");
  trip->set_start_time("24:00:00");

  auto const departures = [&] {
    auto times = std::vector<unixtime_t>{};
    for (auto const& journey :
         test::raptor_search(tt, &rtt, "station", "C",
                             interval<unixtime_t>{event_day, event_day + 1h})) {
      times.push_back(journey.departure_time());
    }
    std::ranges::sort(times);
    return times;
  };
  auto const all = std::vector<unixtime_t>{event_day + 10min, event_day + 15min,
                                           event_day + 20min};
  ASSERT_EQ(departures(), all);
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  EXPECT_EQ(departures(), all);
  trip->set_trip_id("second");
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  EXPECT_EQ(departures(),
            (std::vector<unixtime_t>{event_day + 10min, event_day + 20min}));
  trip->set_start_date("20240230");
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  EXPECT_EQ(departures(), all);
  trip->set_start_date("20240301");
  trip->set_start_time("24:00:15");
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  EXPECT_EQ(departures(), all);
}

TEST(rt, stop_closure_routes_during_a_long_closure) {
  auto const tt = schedule();
  auto rtt = rt::create_rt_timetable(tt, sys_days{kDay});
  auto const day = sys_days{2024_y / July / 10};
  auto const direct = [&](char const* from, char const* to,
                          direction const dir = direction::kForward) {
    auto const loc = [&](char const* id) {
      return tt.locations_.location_id_to_idx_.at({id, kSrc});
    };
    auto q = routing::query{
        .start_time_ =
            unixtime_t{day + (dir == direction::kForward ? 10h : 11h)},
        .start_ = {{loc(from), 0_minutes, 0U}},
        .destination_ = {{loc(to), 0_minutes, 0U}},
        .max_transfers_ = 0U,
        .max_travel_time_ = 90_minutes};
    if (dir == direction::kBackward) {
      q.flip_dir();
    }
    return test::raptor_search(tt, &rtt, std::move(q), dir);
  };
  ASSERT_FALSE(direct("A", "B").empty());
  auto const msg = closure(sys_days{kDay}, sys_days{kEnd});
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg, false, 1U);
  EXPECT_EQ(0U, rtt.n_rt_transports());
  EXPECT_TRUE(direct("A", "B").empty());
  EXPECT_TRUE(direct("B", "C").empty());
  EXPECT_FALSE(direct("C", "B").empty());
  EXPECT_FALSE(direct("A", "C").empty());
  EXPECT_TRUE(direct("A", "B", direction::kBackward).empty());
  EXPECT_FALSE(direct("A", "C", direction::kBackward).empty());
  auto const loc = [&](char const* id) {
    return tt.locations_.location_id_to_idx_.at({id, kSrc});
  };
  auto const via_open_stop = test::raptor_intermodal_search(
      tt, &rtt, {{loc("B"), 0_minutes, 0U}, {loc("A"), 5_minutes, 0U}},
      {{loc("C"), 0_minutes, 0U}}, unixtime_t{day + 9h + 50min},
      direction::kForward);
  ASSERT_FALSE(via_open_stop.empty());
  auto const& legs = via_open_stop.begin()->legs_;
  auto const ride = std::find_if(begin(legs), end(legs), [](auto const& leg) {
    return std::holds_alternative<routing::journey::run_enter_exit>(leg.uses_);
  });
  ASSERT_NE(ride, end(legs));
  EXPECT_EQ(ride->from_, loc("A"));
  EXPECT_EQ(ride->to_, loc("C"));
  auto const empty = test::to_msg({}, sys_days{kDay});
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", empty, false, 2U);
  EXPECT_TRUE(direct("A", "B").empty());
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", empty, false, 1U);
  EXPECT_FALSE(direct("A", "B").empty());
}

TEST(rt, stop_closure_finds_the_next_service_at_reopening) {
  auto const tt = schedule();
  auto const day = sys_days{kDay};
  auto rtt = rt::create_rt_timetable(tt, day);
  // The first tram arrives during the closure and departs exactly at reopening.
  auto msg = closure(day + 9h, day + 10h + 12min);
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  auto const next =
      test::raptor_search(tt, &rtt, "A", "B", unixtime_t{day + 10h});
  ASSERT_FALSE(next.empty());
  EXPECT_EQ(next.begin()->arrival_time(), day + 10h + 40min);
  auto const through =
      test::raptor_search(tt, &rtt, "A", "C", unixtime_t{day + 10h});
  ASSERT_FALSE(through.empty());
  EXPECT_EQ(through.begin()->arrival_time(), day + 10h + 20min);
  auto const boarding =
      test::raptor_search(tt, &rtt, "B", "C", unixtime_t{day + 10h});
  ASSERT_FALSE(boarding.empty());
  EXPECT_EQ(boarding.begin()->arrival_time(), day + 10h + 20min);

  auto* alert = msg.mutable_entity(0)->mutable_alert();
  alert->set_effect(transit_realtime::Alert::UNKNOWN_EFFECT);
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  auto const warning =
      test::raptor_search(tt, &rtt, "A", "B", unixtime_t{day + 10h});
  ASSERT_FALSE(warning.empty());
  EXPECT_EQ(warning.begin()->arrival_time(), day + 10h + 10min);
}

TEST(rt, stop_closure_uses_impact_hours_when_the_warning_is_visible_earlier) {
  auto const tt = schedule();
  auto const day = sys_days{kDay};
  auto msg = closure(day, day + 24h);
  auto* alert = msg.mutable_entity(0)->mutable_alert();
  alert->add_communication_period()->CopyFrom(alert->active_period(0));
  auto rtt = rt::create_rt_timetable(tt, day);
  auto const next = [&] {
    auto const journeys =
        test::raptor_search(tt, &rtt, "A", "B", unixtime_t{day + 10h});
    return journeys.empty() ? unixtime_t::max()
                            : journeys.begin()->arrival_time();
  };
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  EXPECT_EQ(next(), day + 10h + 10min);
  auto* impact = alert->add_impact_period();
  impact->set_start(test::to_unix(day + 10h + 9min + 30s));
  impact->set_end(test::to_unix(day + 10h + 10min + 30s));
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", msg);
  EXPECT_EQ(next(), day + 10h + 40min);
}

TEST(rt, stop_closure_checks_the_updated_stop_time_and_every_selector_field) {
  auto const tt = schedule();
  auto const day = sys_days{kDay};
  auto rtt = rt::create_rt_timetable(tt, day);
  auto alert = closure(day + 10h + 11min, day + 10h + 25min);
  auto const next = [&] {
    auto const journeys = test::raptor_search(
        tt, &rtt, "A", "B", interval<unixtime_t>{day + 10h, day + 10h + 31min});
    return journeys.empty()
               ? unixtime_t::max()
               : std::min_element(begin(journeys), end(journeys),
                                  [](auto const& a, auto const& b) {
                                    return a.arrival_time() < b.arrival_time();
                                  })
                     ->arrival_time();
  };
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", alert, false, 1U);
  EXPECT_EQ(next(), day + 10h + 10min);
  auto const delay = test::to_msg(
      {{"first",
        {{.seq_ = 2, .stop_id_ = "B", .arr_delay_ = 5, .dep_delay_ = 5}}}},
      day + 9h, "20240101");
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", delay, false, 2U);
  ASSERT_EQ(rtt.n_rt_transports(), 1U);
  EXPECT_EQ(next(), day + 10h + 40min);

  auto* entity = alert.mutable_entity(0);
  entity->mutable_alert()->mutable_informed_entity(0)->set_route_type(3);
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", alert, false, 1U);
  EXPECT_EQ(next(), day + 10h + 15min);
  entity->mutable_alert()->mutable_informed_entity(0)->set_route_type(0);
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", alert, false, 1U);
  EXPECT_EQ(next(), day + 10h + 40min);
  alert.mutable_header()->set_incrementality(
      transit_realtime::FeedHeader::DIFFERENTIAL);
  entity->clear_alert();
  entity->set_is_deleted(true);
  rt::gtfsrt_update_msg(tt, rtt, kSrc, "metro", alert, false, 1U);
  EXPECT_EQ(next(), day + 10h + 15min);
}
