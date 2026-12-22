#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "date/date.h"

#include "geo/latlng.h"

#include "nigiri/rt/run.h"
#include "nigiri/types.h"

namespace transit_realtime {
class FeedMessage;
}

namespace nigiri {
struct rt_timetable;
struct timetable;
}  // namespace nigiri

namespace nigiri::rt {

enum class vehicle_stop_status : std::uint8_t {
  kIncomingAt,
  kStoppedAt,
  kInTransitTo
};

// The latest reported position of the vehicle that serves a trip.
struct vehicle_position {
  run run_;
  trip_idx_t trip_{trip_idx_t::invalid()};  // invalid for added trips
  std::uint32_t feed_id_{};
  std::string vehicle_id_;  // empty if not reported
  geo::latlng pos_{};
  date::sys_seconds observed_{};

  // Counted from the first stop of the run: the stop the report refers to and
  // the closest stop within reach of the position.
  std::optional<stop_idx_t> stop_{}, nearby_stop_{};

  std::optional<std::uint32_t> stop_sequence_{};
  std::optional<vehicle_stop_status> status_{};  // only with a stop sequence
};

// Returns the epoch if the time is missing or out of range.
date::sys_seconds timestamp(std::uint64_t seconds);

// Whether a position observed at the given time is still worth showing.
bool valid_at(date::sys_seconds observed, date::sys_seconds now);

// Keeps the vehicle positions reported by GTFS Realtime feeds and attaches them
// to the trips of a real-time timetable, without affecting its event times. One
// reader serves all real-time timetables that follow each other.
struct vehicle_position_reader {
  vehicle_position_reader();
  ~vehicle_position_reader();

  // Without a live time (replay), the newest feed time stands in for it.
  void apply(source_idx_t,
             std::uint32_t feed_id,
             transit_realtime::FeedMessage const&,
             std::optional<date::sys_seconds> live_time);

  date::sys_seconds current_time(
      std::optional<date::sys_seconds> live_time) const;

  // Replaces the vehicle positions of the real-time timetable, ordered by run.
  // Call this after all updates have been applied, as they can change runs.
  void write(timetable const&,
             rt_timetable&,
             std::optional<date::sys_seconds> live_time);

private:
  struct state;
  std::unique_ptr<state> state_;
};

}  // namespace nigiri::rt
