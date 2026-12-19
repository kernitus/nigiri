#include "gtest/gtest.h"

#include "nigiri/loader/gtfs/files.h"
#include "nigiri/loader/gtfs/stop_time.h"
#include "nigiri/loader/import_context.h"
#include "nigiri/loader/loader_interface.h"

#include "nigiri/common/sort_by.h"
#include "nigiri/timetable.h"

#include "nigiri/loader/load.h"
#include "nigiri/resolve.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"

#include "./test_data.h"

using namespace date;
using namespace std::chrono_literals;

namespace nigiri::loader::gtfs {

TEST(gtfs, quoted_interpolate) {
  constexpr auto const kTimetable = R"(
# agency.txt

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
101255-6,Stop 1,52.0,13.0
101255-48,Stop 2,52.01,13.01
101255-23,Stop 3,52.02,13.02

# calendar_dates.txt
service_id,date,exception_type
1,20251207,1

# routes.txt
route_id
1

# trips.txt
trip_id,service_id,route_id
101255-L001I01S1LAB,1,1

# stop_times.txt
"trip_id","arrival_time","departure_time","stop_id","stop_sequence","stop_headsign","pickup_type","drop_off_type","continuous_pickup","continuous_drop_off","shape_dist_traveled","timepoint"
"101255-L001I01S1LAB","06:20:00","06:20:00","101255-6","0","","0","0","","","","1"
"101255-L001I01S1LAB","","","101255-48","1","","0","0","","","",""
"101255-L001I01S1LAB","06:49:00","07:00:00","101255-23","18","","0","0","","","","1"
)";

  auto const date = date::sys_days{2025_y / December / 7};
  auto const tt =
      loader::load({{.tag_ = "test",
                     .path_ = kTimetable,
                     .loader_config_ = {.default_tz_ = "Europe/Berlin"}}},
                   {}, {date, 2025_y / December / 8});

  auto const fr = resolve(tt, nullptr, "101255-L001I01S1LAB", "20251207");
  ASSERT_EQ(3U, fr.size());
  EXPECT_EQ(date + 5h + 20min, fr[0].time(event_type::kDep));
  EXPECT_EQ(date + 5h + 35min, fr[1].time(event_type::kArr));
  EXPECT_EQ(date + 5h + 35min, fr[1].time(event_type::kDep));
  EXPECT_EQ(date + 5h + 49min, fr[2].time(event_type::kArr));
}

TEST(gtfs, unquoted_interpolate) {
  constexpr auto const kTimetable = R"(
# agency.txt

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
6,Stop 1,52.0,13.0
48,Stop 2,52.01,13.01
23,Stop 3,52.02,13.02

# calendar_dates.txt
service_id,date,exception_type
1,20251207,1

# routes.txt
route_id
1

# trips.txt
trip_id,service_id,route_id
L001I01S1FES,1,1

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign,pickup_type,drop_off_type,shape_dist_traveled
L001I01S1FES,08:00:00,,6,1,,0,0,
L001I01S1FES, , ,48,2,,0,0,0.265
L001I01S1FES,08:31:00,08:37:00,23,19,,0,0,7.473
)";

  auto const date = date::sys_days{2025_y / December / 7};
  auto const tt =
      loader::load({{.tag_ = "test",
                     .path_ = kTimetable,
                     .loader_config_ = {.default_tz_ = "Europe/Berlin"}}},
                   {}, {date, 2025_y / December / 8});

  auto const fr = resolve(tt, nullptr, "L001I01S1FES", "20251207");
  ASSERT_EQ(3U, fr.size());
  EXPECT_EQ(date + 7h, fr[0].time(event_type::kDep));
  EXPECT_EQ(date + 7h + 16min, fr[1].time(event_type::kArr));
  EXPECT_EQ(date + 7h + 16min, fr[1].time(event_type::kDep));
  EXPECT_EQ(date + 7h + 31min, fr[2].time(event_type::kArr));
}

TEST(gtfs, retains_selected_schedule_details) {
  constexpr auto const kTimetable = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
tram,Tram,https://example.com,Europe/Berlin
bus,Bus,https://example.com,Europe/Berlin

# stops.txt
stop_id,stop_name,stop_lat,stop_lon
1,Stop 1,52.0,13.0
2,Stop 2,52.01,13.01
3,Stop 3,52.02,13.02

# calendar_dates.txt
service_id,date,exception_type
first,20251207,1
second,20251207,1

# routes.txt
route_id,agency_id,route_type
r1,tram,0
r2,bus,3

# trips.txt
trip_id,service_id,route_id
t1,first,r1
t2,second,r1
t3,first,r2

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
t1,25:10:56,25:10:60,3,23
t1,,25:00:24,1,1
t2,13:00:05,13:00:05,1,1
t2,13:05:16,13:05:16,3,2
t3,14:00:21,14:00:21,1,1
t3,14:11:23,14:11:23,3,2
t1,,,2,10
)";

  auto const date = date::sys_days{2025_y / December / 7};
  auto const load = [&](std::optional<std::string> agency) {
    return loader::load(
        {{.tag_ = "test",
          .path_ = kTimetable,
          .loader_config_ = {.gtfs_schedule_details_agency_ = agency}}},
        {}, {date, date + date::days{2}});
  };

  auto const tt = load("tram");
  auto const t1 = resolve(tt, nullptr, "t1", "20251207");
  auto const t2 = resolve(tt, nullptr, "t2", "20251207");
  auto const t3 = resolve(tt, nullptr, "t3", "20251207");
  ASSERT_EQ(3U, t1.size());
  ASSERT_EQ(2U, t2.size());
  ASSERT_EQ(2U, t3.size());
  auto const [service_1, seconds_1] =
      tt.get_gtfs_schedule_details(t1.trip_idx());
  auto const [service_2, seconds_2] =
      tt.get_gtfs_schedule_details(t2.trip_idx());
  auto const [service_3, seconds_3] =
      tt.get_gtfs_schedule_details(t3.trip_idx());
  ASSERT_NE(string_idx_t::invalid(), service_1);
  ASSERT_NE(string_idx_t::invalid(), service_2);
  EXPECT_EQ("first", tt.strings_.get(service_1));
  EXPECT_EQ("second", tt.strings_.get(service_2));
  EXPECT_EQ(string_idx_t::invalid(), service_3);
  EXPECT_TRUE(seconds_3.empty());
  ASSERT_EQ(3U, seconds_1.size());
  EXPECT_EQ(gtfs_event_seconds::kMissing, seconds_1[0].arrival_);
  EXPECT_EQ(24U, seconds_1[0].departure_);
  EXPECT_EQ(gtfs_event_seconds::kMissing, seconds_1[1].arrival_);
  EXPECT_EQ(gtfs_event_seconds::kMissing, seconds_1[1].departure_);
  EXPECT_EQ(56U, seconds_1[2].arrival_);
  EXPECT_EQ(gtfs_event_seconds::kMissing, seconds_1[2].departure_);
  ASSERT_EQ(2U, seconds_2.size());
  EXPECT_EQ(16U, seconds_2[1].arrival_);

  EXPECT_EQ(date + 24h, t1[0].time(event_type::kDep));
  EXPECT_EQ(date + 24h + 5min, t1[1].time(event_type::kArr));
  EXPECT_EQ(date + 24h + 10min, t1[2].time(event_type::kArr));

  auto const without_details = load(std::nullopt);
  auto const t1_without_details =
      resolve(without_details, nullptr, "t1", "20251207");
  ASSERT_EQ(3U, t1_without_details.size());
  EXPECT_EQ(t1[1].time(event_type::kArr),
            t1_without_details[1].time(event_type::kArr));
  EXPECT_TRUE(without_details.get_gtfs_schedule_details(
                                 t1_without_details.trip_idx())
                  .seconds_.empty());

  auto const all_agencies = load("");
  auto const bus = resolve(all_agencies, nullptr, "t3", "20251207");
  ASSERT_EQ(2U, bus.size());
  auto const [bus_service, bus_seconds] =
      all_agencies.get_gtfs_schedule_details(bus.trip_idx());
  ASSERT_NE(string_idx_t::invalid(), bus_service);
  EXPECT_EQ("first", all_agencies.strings_.get(bus_service));
  ASSERT_EQ(2U, bus_seconds.size());
  EXPECT_EQ(21U, bus_seconds[0].departure_);
}

TEST(gtfs, start_end_interpolate) {
  constexpr auto const kStopTimes =
      R"(trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign,pickup_type,drop_off_type,shape_dist_traveled
L001I01S1FES,,08:00:00,6,1,,0,0,
L001I01S1FES, , ,48,2,,0,0,0.265
L001I01S1FES,08:31:00,,23,19,,0,0,7.473
)";

  auto trips = trip_data{};
  trips.trips_.emplace("L001I01S1FES", gtfs_trip_idx_t{0U});
  trips.data_
      .emplace_back(route_id_idx_t::invalid(), nullptr, nullptr, "L001I01S1FES",
                    kEmptyTranslation, kEmptyTranslation,
                    direction_id_t::invalid(), shape_idx_t::invalid(),
                    std::array{false, false, false, true}, "", false)
      .trip_idx_ = {};
  auto tt = timetable{};
  auto t11n = transliterator{};
  auto i18n = translator{.tt_ = tt, .transliterator_ = t11n};
  auto stops = stops_map_t{};
  stops.emplace("6", location_idx_t{0});
  stops.emplace("48", location_idx_t{1});
  stops.emplace("23", location_idx_t{2});
  read_stop_times(trips, stops, {}, {}, {}, i18n, kStopTimes, true, {});

  EXPECT_TRUE(trips.data_[gtfs_trip_idx_t{0}].requires_interpolation_);
  EXPECT_EQ(interpolate_result::kOk,
            interpolate(trips.data_[gtfs_trip_idx_t{0}].event_times_));
  auto const& ev = trips.data_[gtfs_trip_idx_t{0}].event_times_;
  ASSERT_EQ(3U, ev.size());
  EXPECT_EQ(0h, ev[0].arr_);
  EXPECT_EQ(8h, ev[0].dep_);
  EXPECT_EQ(8h + 16min, ev[1].arr_);
  EXPECT_EQ(8h + 16min, ev[1].dep_);
  EXPECT_EQ(8h + 31min, ev[2].arr_);
  EXPECT_EQ(8h + 31min, ev[2].dep_);
}

TEST(gtfs, failed_first_interpolate) {
  constexpr auto const kStopTimes =
      R"(trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign,pickup_type,drop_off_type,shape_dist_traveled
L001I01S1FES,,,6,1,,0,0,
L001I01S1FES, , ,48,2,,0,0,0.265
L001I01S1FES,,08:31:00,23,19,,0,0,7.473
)";

  auto trips = trip_data{};
  trips.trips_.emplace("L001I01S1FES", gtfs_trip_idx_t{0U});
  trips.data_
      .emplace_back(route_id_idx_t::invalid(), nullptr, nullptr, "L001I01S1FES",
                    kEmptyTranslation, kEmptyTranslation,
                    direction_id_t::invalid(), shape_idx_t::invalid(),
                    std::array{false, false, false, true}, "", false)
      .trip_idx_ = {};
  auto tt = timetable{};
  auto t11n = transliterator{};
  auto i18n = translator{.tt_ = tt, .transliterator_ = t11n};
  auto stops = stops_map_t{};
  stops.emplace("6", location_idx_t{0});
  stops.emplace("48", location_idx_t{1});
  stops.emplace("23", location_idx_t{2});
  read_stop_times(trips, stops, {}, {}, {}, i18n, kStopTimes, true, {});

  EXPECT_EQ(interpolate_result::kErrorFirstMissing,
            interpolate(trips.data_[gtfs_trip_idx_t{0}].event_times_));
}

TEST(gtfs, failed_last_interpolate) {
  constexpr auto const kStopTimes =
      R"(trip_id,arrival_time,departure_time,stop_id,stop_sequence,stop_headsign,pickup_type,drop_off_type,shape_dist_traveled
L001I01S1FES,,,6,1,,0,0,
L001I01S1FES, , ,48,2,,0,0,0.265
L001I01S1FES,,,23,19,,0,0,7.473
)";

  auto trips = trip_data{};
  trips.trips_.emplace("L001I01S1FES", gtfs_trip_idx_t{0U});
  trips.data_
      .emplace_back(route_id_idx_t::invalid(), nullptr, nullptr, "L001I01S1FES",
                    kEmptyTranslation, kEmptyTranslation,
                    direction_id_t::invalid(), shape_idx_t::invalid(),
                    std::array{false, false, false, true}, "", false)
      .trip_idx_ = {};
  auto tt = timetable{};
  auto t11n = transliterator{};
  auto i18n = translator{.tt_ = tt, .transliterator_ = t11n};
  auto stops = stops_map_t{};
  stops.emplace("6", location_idx_t{0});
  stops.emplace("48", location_idx_t{1});
  stops.emplace("23", location_idx_t{2});
  read_stop_times(trips, stops, {}, {}, {}, i18n, kStopTimes, true, {});

  EXPECT_EQ(interpolate_result::kErrorLastMissing,
            interpolate(trips.data_[gtfs_trip_idx_t{0}].event_times_));
}

TEST(gtfs, read_stop_times_example_data) {
  auto const files = example_files();

  timetable tt;
  auto ctx = loader::import_context{tt};
  tt.date_range_ = interval{July / 1 / 2006, August / 1 / 2006};
  tz_map timezones;
  auto i18n = translator{.tt_ = tt, .transliterator_ = ctx.transliterator_};

  auto const config = loader_config{};
  auto [agencies, _] =
      read_agencies(source_idx_t{0}, tt, i18n, timezones,
                    files.get_file(kAgencyFile).data(), "Europe/Berlin");
  auto const routes =
      read_routes({}, tt, ctx, i18n, timezones, agencies,
                  files.get_file(kRoutesFile).data(), "Europe/Berlin");
  auto const dates =
      read_calendar_date(files.get_file(kCalendarDatesFile).data());
  auto const calendar = read_calendar(files.get_file(kCalenderFile).data());
  auto const services =
      merge_traffic_days(tt.internal_interval_days(), calendar, dates);
  auto trip_data = read_trips(
      source_idx_t{}, source_file_idx_t{}, tt, ctx, i18n, routes, services, {},
      files.get_file(kTripsFile).data(), config.bikes_allowed_default_,
      config.cars_allowed_default_, config.reservation_not_required_default_);
  auto const [stops, accessibility] =
      read_stops(source_idx_t{0}, tt, ctx, i18n, timezones,
                 files.get_file(kStopFile).data(), 0U);

  read_stop_times(trip_data, stops, {}, {}, {}, i18n,
                  files.get_file(kStopTimesFile).data(), true, accessibility);

  for (auto& t : trip_data.data_) {
    if (t.requires_sorting_) {
      t.stop_headsigns_.resize(t.seq_numbers_.size());
      std::tie(t.seq_numbers_, t.stop_seq_, t.event_times_, t.stop_headsigns_,
               t.distance_traveled_) =
          sort_by(t.seq_numbers_, t.stop_seq_, t.event_times_,
                  t.stop_headsigns_, t.distance_traveled_);
    }
  }

  for (auto& t : trip_data.data_) {
    interpolate(t.event_times_);
  }

  auto awe1_it = trip_data.trips_.find("AWE1");
  ASSERT_NE(end(trip_data.trips_), awe1_it);

  EXPECT_EQ(shape_idx_t::invalid(),
            trip_data.data_[awe1_it->second].shape_idx_);

  auto& awe1_stop_times = trip_data.data_[awe1_it->second].event_times_[0];
  auto stp = stop{trip_data.data_[awe1_it->second].stop_seq_[0]};
  EXPECT_EQ("S1", tt.locations_.ids_[stp.location_idx()].view());
  EXPECT_EQ(6_hours + 10_minutes, awe1_stop_times.arr_);
  EXPECT_EQ(6_hours + 10_minutes, awe1_stop_times.dep_);
  EXPECT_TRUE(stp.out_allowed());
  EXPECT_TRUE(stp.in_allowed());

  awe1_stop_times = trip_data.data_[awe1_it->second].event_times_[1];
  stp = stop{trip_data.data_[awe1_it->second].stop_seq_[1]};
  EXPECT_EQ("S2", tt.locations_.ids_[stp.location_idx()].view());
  EXPECT_EQ(6_hours + 15_minutes, awe1_stop_times.arr_);
  EXPECT_EQ(6_hours + 15_minutes, awe1_stop_times.dep_);
  EXPECT_FALSE(stp.in_allowed());
  EXPECT_TRUE(stp.out_allowed());

  awe1_stop_times = trip_data.data_[awe1_it->second].event_times_[2];
  stp = stop{trip_data.data_[awe1_it->second].stop_seq_[2]};
  EXPECT_EQ("S3", tt.locations_.ids_[stp.location_idx()].view());
  EXPECT_EQ(6_hours + 20_minutes, awe1_stop_times.arr_);
  EXPECT_EQ(6_hours + 30_minutes, awe1_stop_times.dep_);
  EXPECT_TRUE(stp.out_allowed());
  EXPECT_TRUE(stp.in_allowed());

  awe1_stop_times = trip_data.data_[awe1_it->second].event_times_[3];
  stp = stop{trip_data.data_[awe1_it->second].stop_seq_[3]};
  EXPECT_EQ("S5", tt.locations_.ids_[stp.location_idx()].view());
  EXPECT_EQ(6_hours + 38_minutes, awe1_stop_times.arr_);
  EXPECT_EQ(6_hours + 38_minutes, awe1_stop_times.dep_);
  EXPECT_TRUE(stp.out_allowed());
  EXPECT_TRUE(stp.in_allowed());

  awe1_stop_times = trip_data.data_[awe1_it->second].event_times_[4];
  stp = stop{trip_data.data_[awe1_it->second].stop_seq_[4]};
  EXPECT_EQ("S6", tt.locations_.ids_[stp.location_idx()].view());
  EXPECT_EQ(6_hours + 45_minutes, awe1_stop_times.arr_);
  EXPECT_EQ(6_hours + 45_minutes, awe1_stop_times.dep_);
  EXPECT_TRUE(stp.out_allowed());
  EXPECT_TRUE(stp.in_allowed());

  // Check distances are stored iff at least 1 entry is != 0.0
  EXPECT_EQ((std::vector{0.0, 3.14, 5.0, 0.0, 0.0}),
            trip_data.data_[awe1_it->second].distance_traveled_);
  // Check distances are not stored if column is 0.0
  auto awd1_it = trip_data.trips_.find("AWD1");
  ASSERT_NE(end(trip_data.trips_), awd1_it);
  EXPECT_TRUE(trip_data.data_[awd1_it->second].distance_traveled_.empty());

  read_frequencies(trip_data, files.get_file(kFrequenciesFile).data());
}

}  // namespace nigiri::loader::gtfs
