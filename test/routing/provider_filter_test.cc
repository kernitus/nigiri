#include "gtest/gtest.h"

#include "nigiri/loader/load.h"
#include "nigiri/routing/direct.h"
#include "nigiri/routing/search.h"
#include "nigiri/routing/tb/preprocess.h"
#include "nigiri/routing/tb/query_engine.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_update.h"

#include "../raptor_search.h"
#include "../rt/util.h"

using namespace date;
using namespace nigiri;
using namespace std::chrono_literals;

namespace {

constexpr auto kDay = sys_days{2024_y / January / 1};
constexpr auto kSource = source_idx_t{0U};

auto schedule() {
  return loader::load(loader::mem_dir::read(R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
X,Express,https://example.org,Etc/UTC
L,Local,https://example.org,Etc/UTC
R,Railway,https://example.org,Etc/UTC

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
A,A,40.0,-73.0
B,B,40.1,-73.0
C,C,40.2,-73.0
D,D,40.3,-73.0
E,E,40.4,-73.0

# calendar_dates.txt
service_id,date,exception_type
today,20240101,1

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
express,X,Express,,3
local,L,Local,,3
rail,R,Rail,,2

# trips.txt
route_id,service_id,trip_id,block_id,bikes_allowed
express,today,express,,2
local,today,local,,2
local,today,local-bike,,1
rail,today,rail,,1
express,today,block-first,through,1
local,today,block-second,through,1

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
express,10:00:00,10:00:00,A,1
express,10:10:00,10:10:00,B,2
local,10:15:00,10:15:00,A,1
local,10:25:00,10:25:00,B,2
local-bike,10:30:00,10:30:00,A,1
local-bike,10:40:00,10:40:00,B,2
rail,10:36:00,10:36:00,B,1
rail,11:00:00,11:00:00,C,2
block-first,12:00:00,12:00:00,B,1
block-first,12:10:00,12:10:00,D,2
block-second,12:10:00,12:10:00,D,1
block-second,12:20:00,12:20:00,E,2
)"),
                      {kDay, kDay + days{2}});
}

routing::query query(timetable const& tt,
                     std::string_view from,
                     std::string_view to,
                     routing::start_time_t time,
                     std::initializer_list<std::string_view> operators = {}) {
  auto q = routing::query{
      .start_time_ = time,
      .start_ = {{tt.locations_.location_id_to_idx_.at({from, kSource}),
                  0_minutes, 0U}},
      .destination_ = {{tt.locations_.location_id_to_idx_.at({to, kSource}),
                        0_minutes, 0U}}};
  for (auto const id : operators) {
    q.allowed_providers_.push_back(tt.get_provider_idx(id, kSource));
  }
  return q;
}

std::vector<std::string_view> providers(
    timetable const& tt,
    rt_timetable const* rtt,
    std::vector<routing::journey::leg> const& legs) {
  auto result = std::vector<std::string_view>{};
  for (auto const& leg : legs) {
    if (auto const ride = leg.get_run(); ride.has_value()) {
      auto fr = rt::frun{tt, rtt, ride->r_};
      fr.stop_range_ = {0U, fr.size()};
      for (auto i = ride->stop_range_.from_; i + 1U < ride->stop_range_.to_;
           ++i) {
        auto const id =
            tt.strings_.get(fr[i].get_provider(event_type::kDep).id_);
        if (result.empty() || result.back() != id) {
          result.emplace_back(id);
        }
      }
    }
  }
  return result;
}

}  // namespace

TEST(routing, provider_filter_searches_for_the_later_permitted_bus) {
  auto const tt = schedule();
  auto const time = unixtime_t{kDay + 9h + 55min};
  auto const all = test::raptor_search(tt, nullptr, query(tt, "A", "B", time));
  ASSERT_EQ(all.size(), 1U);
  EXPECT_EQ(providers(tt, nullptr, all.begin()->legs_),
            (std::vector<std::string_view>{"X"}));
  auto q = query(tt, "A", "B", time, {"L"});
  auto const local = test::raptor_search(tt, nullptr, q);
  ASSERT_EQ(local.size(), 1U);
  EXPECT_EQ(local.begin()->arrival_time(), kDay + 10h + 25min);
  EXPECT_EQ(providers(tt, nullptr, local.begin()->legs_),
            (std::vector<std::string_view>{"L"}));

  auto direct =
      routing::get_direct_journeys<direction::kForward>(tt, nullptr, q, time);
  ASSERT_TRUE(static_cast<bool>(direct));
  auto const direct_legs = direct();
  EXPECT_EQ(providers(tt, nullptr, direct_legs),
            (std::vector<std::string_view>{"L"}));
  auto const ride = std::ranges::find_if(
      direct_legs, [](auto const& l) { return l.get_run().has_value(); });
  ASSERT_NE(ride, end(direct_legs));
  EXPECT_EQ(ride->arr_time_, kDay + 10h + 25min);

  q.required_filters_ = routing::kBikeSections;
  auto const bikes = test::raptor_search(tt, nullptr, q);
  ASSERT_EQ(bikes.size(), 1U);
  EXPECT_EQ(bikes.begin()->arrival_time(), kDay + 10h + 40min);
  EXPECT_EQ(providers(tt, nullptr, bikes.begin()->legs_),
            (std::vector<std::string_view>{"L"}));
}

TEST(routing, provider_filter_allows_transfers_between_selected_operators) {
  auto const tt = schedule();
  auto const departures =
      interval<unixtime_t>{kDay + 9h + 55min, kDay + 10h + 21min};
  auto q = query(tt, "A", "C", departures, {"L", "R"});
  auto const transfer = test::raptor_search(tt, nullptr, q);
  ASSERT_EQ(transfer.size(), 1U);
  EXPECT_EQ(transfer.begin()->arrival_time(), kDay + 11h);
  EXPECT_EQ(providers(tt, nullptr, transfer.begin()->legs_),
            (std::vector<std::string_view>{"L", "R"}));

  q.start_time_ = unixtime_t{kDay + 11h + 1min};
  q.flip_dir();
  auto const arrive_by =
      test::raptor_search(tt, nullptr, q, direction::kBackward);
  ASSERT_EQ(arrive_by.size(), 1U);
  EXPECT_EQ(providers(tt, nullptr, arrive_by.begin()->legs_),
            (std::vector<std::string_view>{"L", "R"}));

  q.allowed_providers_.pop_back();
  EXPECT_TRUE(
      test::raptor_search(tt, nullptr, q, direction::kBackward).empty());
}

TEST(routing, provider_filter_checks_every_section_of_a_vehicle_block) {
  auto const tt = schedule();
  auto const time = unixtime_t{kDay + 11h + 55min};
  auto both = query(tt, "B", "E", time, {"X", "L"});
  both.max_transfers_ = 0U;
  auto const through = test::raptor_search(tt, nullptr, both);
  ASSERT_EQ(through.size(), 1U);
  EXPECT_EQ(providers(tt, nullptr, through.begin()->legs_),
            (std::vector<std::string_view>{"X", "L"}));

  auto only = query(tt, "B", "E", time, {"L"});
  EXPECT_TRUE(test::raptor_search(tt, nullptr, only).empty());
  auto direct = routing::get_direct_journeys<direction::kForward>(tt, nullptr,
                                                                  only, time);
  EXPECT_FALSE(static_cast<bool>(direct));
  auto const valid_part =
      test::raptor_search(tt, nullptr, query(tt, "D", "E", time, {"L"}));
  ASSERT_EQ(valid_part.size(), 1U);
  EXPECT_EQ(providers(tt, nullptr, valid_part.begin()->legs_),
            (std::vector<std::string_view>{"L"}));
}

TEST(routing, provider_filter_applies_to_updated_and_added_trips) {
  auto const tt = schedule();
  auto rtt = rt::create_rt_timetable(tt, kDay);
  auto msg = test::to_msg(
      {{"local",
        {{.seq_ = 2, .stop_id_ = "B", .arr_delay_ = 3, .dep_delay_ = 3}}}},
      kDay + 9h, "20240101");
  auto* entity = msg.add_entity();
  entity->set_id("extra-express");
  auto* update = entity->mutable_trip_update();
  auto* trip = update->mutable_trip();
  trip->set_trip_id("extra-express");
  trip->set_route_id("express");
  trip->set_schedule_relationship(transit_realtime::TripDescriptor::ADDED);
  auto* a = update->add_stop_time_update();
  a->set_stop_id("A");
  a->set_stop_sequence(1);
  a->mutable_departure()->set_time(test::to_unix(kDay + 9h + 56min));
  auto* b = update->add_stop_time_update();
  b->set_stop_id("B");
  b->set_stop_sequence(2);
  b->mutable_arrival()->set_time(test::to_unix(kDay + 10h + 6min));
  rt::gtfsrt_update_msg(tt, rtt, kSource, "buses", msg);
  ASSERT_EQ(rtt.n_rt_transports(), 2U);

  auto const time = unixtime_t{kDay + 9h + 55min};
  auto const express =
      test::raptor_search(tt, &rtt, query(tt, "A", "B", time, {"X"}));
  ASSERT_EQ(express.size(), 1U);
  EXPECT_EQ(express.begin()->arrival_time(), kDay + 10h + 6min);
  auto const local =
      test::raptor_search(tt, &rtt, query(tt, "A", "B", time, {"L"}));
  ASSERT_EQ(local.size(), 1U);
  EXPECT_EQ(providers(tt, &rtt, local.begin()->legs_),
            (std::vector<std::string_view>{"L"}));
  EXPECT_EQ(local.begin()->arrival_time(), kDay + 10h + 28min);
}

TEST(routing, provider_filter_is_rejected_by_an_engine_that_cannot_apply_it) {
  auto const tt = schedule();
  auto const tbd = routing::tb::preprocess(tt, profile_idx_t{0});
  auto search_state = routing::search_state{};
  auto algo_state = routing::tb::query_state{tt, tbd};
  auto const time = unixtime_t{kDay + 9h + 55min};
  auto const n_journeys = [&](routing::query q) {
    return routing::search<direction::kForward,
                           routing::tb::query_engine<false>>{
        tt, nullptr, search_state, algo_state, std::move(q)}
        .execute()
        .journeys_->size();
  };

  EXPECT_EQ(n_journeys(query(tt, "A", "B", time)), 1U);
  EXPECT_THROW(n_journeys(query(tt, "A", "B", time, {"L"})),
               std::runtime_error);
}
