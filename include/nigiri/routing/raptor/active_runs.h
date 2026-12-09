#pragma once

#include <chrono>
#include <algorithm>

#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

namespace nigiri::routing {

template <typename Fn>
bool scan_active_runs(timetable const& tt,
                      rt_timetable const* rtt,
                      route_idx_t const route,
                      unixtime_t const earliest,
                      unixtime_t const latest,
                      Fn&& scan_run) {
  auto const stop_count =
      static_cast<stop_idx_t>(tt.route_location_seq_[route].size());
  if (stop_count < 2U) {
    return false;
  }

  // Trips sharing a stop sequence can have different operators or stop
  // closures. Keep the individual scan within the search window.
  auto const timetable_start = tt.internal_interval().from_;
  auto const from = earliest - timetable_start;
  auto const to = latest - timetable_start;
  auto const day_count =
      std::min(tt.internal_interval_days().size().count(), kMaxDays);
  auto any_marked = false;
  for (auto const t : tt.route_transport_ranges_[route]) {
    auto const first = tt.event_mam(route, t, 0U, event_type::kDep);
    auto const last = tt.event_mam(
        route, t, static_cast<stop_idx_t>(stop_count - 1U), event_type::kArr);
    auto const begin_day = std::max(
        0, std::chrono::ceil<date::days>(from - last.as_duration()).count());
    auto const end_day = std::min(
        day_count - 1,
        std::chrono::floor<date::days>(to - first.as_duration()).count());
    for (auto day = begin_day; day <= end_day; ++day) {
      auto const service_day = day_idx_t{day};
      if (rtt == nullptr ? tt.is_transport_active(t, service_day)
                         : rtt->is_transport_active(t, service_day)) {
        any_marked |= scan_run(transport{t, service_day});
      }
    }
  }
  return any_marked;
}

}  // namespace nigiri::routing
