#include "nigiri/rt/vehicle_position.h"

#include <charconv>
#include <cmath>
#include <algorithm>
#include <map>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "geo/latlng.h"

#include "nigiri/loader/gtfs/stop_seq_number_encoding.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

namespace gtfsrt = transit_realtime;

using namespace std::chrono_literals;

namespace nigiri::rt {
namespace {

constexpr auto kRetention = 30min;
constexpr auto kClockSkew = 60s;
constexpr auto kNearbyStopDistance = 150.0;

std::optional<std::pair<run, trip_idx_t>> resolve_vehicle_trip(
    timetable const& tt,
    rt_timetable const& rtt,
    source_idx_t const source,
    gtfsrt::TripDescriptor const& trip,
    date::sys_seconds const observed) {
  auto const date_specified = !trip.start_date().empty();
  auto const has_id = !trip.trip_id().empty();
  if ((!has_id && !(trip.has_route_id() && trip.has_direction_id() &&
                    date_specified && trip.has_start_time())) ||
      (trip.has_direction_id() && trip.direction_id() > 1U)) {
    return std::nullopt;
  }
  auto start_time = std::optional<duration_t>{};
  if (trip.has_start_time()) {
    auto const& value = trip.start_time();
    auto const sep = value.find(':');
    auto const is_digit = [](char c) { return c >= '0' && c <= '9'; };
    if (sep == std::string::npos || sep == 0U || sep > 2U ||
        value.size() != sep + 6U || value[sep + 3U] != ':' ||
        !std::ranges::all_of(std::string_view{value}.substr(0, sep),
                             is_digit) ||
        !std::ranges::all_of(std::string_view{value}.substr(sep + 1U, 2U),
                             is_digit) ||
        !std::ranges::all_of(std::string_view{value}.substr(sep + 4U, 2U),
                             is_digit) ||
        value[sep + 1U] > '5' || value[sep + 4U] > '5') {
      return std::nullopt;
    }
    start_time = loader::gtfs::hhmm_to_min(value);
  }
  auto service_date = std::optional<date::sys_days>{};
  if (date_specified) {
    auto const& value = trip.start_date();
    auto yyyymmdd = 0U;
    auto const [end, error] =
        std::from_chars(value.data(), value.data() + value.size(), yyyymmdd);
    auto const day = date::year_month_day{
        date::year{static_cast<int>(yyyymmdd / 10000U)},
        date::month{(yyyymmdd / 100U) % 100U}, date::day{yyyymmdd % 100U}};
    if (value.size() != 8U || error != std::errc{} ||
        end != value.data() + value.size() || !day.ok()) {
      return std::nullopt;
    }
    service_date = date::sys_days{day};
  }

  auto const observed_day = date::floor<date::days>(observed);
  auto selected = std::optional<std::pair<run, trip_idx_t>>{};
  auto ambiguous = false;
  auto const candidate = [&](run r, trip_idx_t const static_trip) {
    resolve_rt(rtt, r, trip.trip_id(), source);
    if (!r.valid() || r.stop_range_.size() < 2) {
      return utl::continue_t::kContinue;
    }
    auto const fr = frun{tt, &rtt, r};
    if (r.stop_range_.to_ > fr.size()) {
      return utl::continue_t::kContinue;
    }
    auto const first = fr[0U];
    auto const last = fr[static_cast<stop_idx_t>(r.stop_range_.size() - 1U)];
    auto const departure = first.time(event_type::kDep);
    auto const known_direction =
        r.is_scheduled() ? tt.trip_has_gtfs_direction_id_.test(static_trip)
                         : rtt.rt_transport_has_direction_id_.test(r.rt_);
    if (fr.is_cancelled() ||
        (trip.has_route_id() &&
         trip.route_id() != first.get_route_id(event_type::kDep)) ||
        (trip.has_direction_id() &&
         (known_direction ? trip.direction_id() !=
                                to_idx(first.get_direction_id(event_type::kDep))
                          : !has_id))) {
      return utl::continue_t::kContinue;
    }
    if (!date_specified || !r.is_scheduled()) {
      // When the service date is absent, consider only runs operating around
      // the observation, including services whose timetable day spans midnight.
      if (observed + kRetention < departure ||
          observed - kRetention > last.time(event_type::kArr)) {
        return utl::continue_t::kContinue;
      }
    }
    if (!r.is_scheduled() && service_date) {
      auto const tz_idx = first.get_tz(event_type::kDep);
      if (tz_idx == timezone_idx_t::invalid()) {
        return utl::continue_t::kContinue;
      }
      auto const local = to_local_time(tt.timezones_.at(tz_idx), departure);
      auto const days =
          local.time_since_epoch() - service_date->time_since_epoch();
      if (start_time ? days != *start_time : days < 0min || days >= 24h) {
        return utl::continue_t::kContinue;
      }
    }
    if (selected.has_value() && *selected != std::pair{r, static_trip}) {
      ambiguous = true;
      return utl::continue_t::kBreak;
    }
    selected = std::pair{r, static_trip};
    return utl::continue_t::kContinue;
  };

  auto const relationship = trip.schedule_relationship();
  if (relationship == gtfsrt::TripDescriptor::ADDED ||
      relationship == gtfsrt::TripDescriptor::NEW) {
    if (has_id) {
      candidate({}, trip_idx_t::invalid());
    }
  } else if (relationship == gtfsrt::TripDescriptor::SCHEDULED ||
             relationship == gtfsrt::TripDescriptor::UNSCHEDULED) {
    if (service_date) {
      if (has_id) {
        resolve_static_trip_id(observed_day, tt, source, trip.trip_id(),
                               service_date, start_time, candidate);
      } else {
        resolve_static_route(
            observed_day, tt, source, trip.route_id(),
            direction_id_t{static_cast<std::uint8_t>(trip.direction_id())},
            *service_date, *start_time, candidate);
      }
    } else {
      for (auto offset = -1; offset <= 1 && !ambiguous; ++offset) {
        resolve_static_trip_id(observed_day + date::days{offset}, tt, source,
                               trip.trip_id(), std::nullopt, start_time,
                               candidate);
      }
    }
  }
  if (ambiguous) {
    return std::nullopt;
  }
  return selected;
}

struct report {
  gtfsrt::VehiclePosition position_;
  date::sys_seconds observed_;
};

struct feed {
  source_idx_t source_;
  date::sys_seconds as_of_;
  std::unordered_map<std::string, report> reports_;
};

auto assignment(gtfsrt::TripDescriptor const& trip) {
  return std::tie(trip.trip_id(), trip.start_date(), trip.start_time(),
                  trip.route_id());
}

vehicle_position to_vehicle_position(timetable const& tt,
                                     rt_timetable const& rtt,
                                     run const& matched,
                                     trip_idx_t const trip,
                                     std::uint32_t const feed_id,
                                     report const& r) {
  auto const& v = r.position_;
  auto result = vehicle_position{
      .run_ = matched,
      .trip_ = trip,
      .feed_id_ = feed_id,
      .vehicle_id_ = v.vehicle().id(),
      .pos_ = {v.position().latitude(), v.position().longitude()},
      .observed_ = r.observed_};
  auto nearby_distance = kNearbyStopDistance;
  auto const fr = frun{tt, &rtt, matched};
  auto const n_stops = static_cast<stop_idx_t>(matched.stop_range_.size());
  auto const stop_sequences = loader::gtfs::stop_seq_number_range{
      matched.is_scheduled() ? std::span{tt.trip_stop_seq_numbers_[trip]}
                             : std::span<stop_idx_t const>{},
      n_stops};
  auto seq = stop_sequences.begin();
  for (auto i = stop_idx_t{}; i < n_stops; ++i, ++seq) {
    auto const stop = fr[i];
    auto const near = geo::distance(
        result.pos_, tt.locations_.coordinates_[stop.get_location_idx()]);
    if (near < nearby_distance) {
      nearby_distance = near;
      result.nearby_stop_ = i;
    }
    auto const stop_id_matches =
        v.has_stop_id() && v.stop_id() == stop.get_location_id();
    auto const sequence_matches = v.has_current_stop_sequence() &&
                                  matched.is_scheduled() &&
                                  v.current_stop_sequence() == *seq;
    if (stop_id_matches || (!v.has_stop_id() && sequence_matches)) {
      result.stop_ = i;
    }
  }
  if (v.has_current_stop_sequence()) {
    result.stop_sequence_ = v.current_stop_sequence();
    switch (v.current_status()) {
      case gtfsrt::VehiclePosition::INCOMING_AT:
        result.status_ = vehicle_stop_status::kIncomingAt;
        break;
      case gtfsrt::VehiclePosition::STOPPED_AT:
        result.status_ = vehicle_stop_status::kStoppedAt;
        break;
      case gtfsrt::VehiclePosition::IN_TRANSIT_TO:
        result.status_ = vehicle_stop_status::kInTransitTo;
        break;
      default: break;
    }
  }
  return result;
}

}  // namespace

struct vehicle_position_reader::state {
  std::unordered_map<std::uint32_t, feed> feeds_;
};

vehicle_position_reader::vehicle_position_reader()
    : state_{std::make_unique<state>()} {}
vehicle_position_reader::~vehicle_position_reader() = default;

date::sys_seconds timestamp(std::uint64_t const seconds) {
  // Keep the value within the range of civil dates supported by date::year.
  constexpr auto kLast = 253402300799ULL;  // 9999-12-31 23:59:59 UTC
  return seconds == 0U || seconds > kLast
             ? date::sys_seconds{}
             : date::sys_seconds{std::chrono::seconds{seconds}};
}

bool valid_at(date::sys_seconds const observed, date::sys_seconds const now) {
  return observed != date::sys_seconds{} && observed <= now + kClockSkew &&
         observed > now - kRetention;
}

void vehicle_position_reader::apply(
    source_idx_t const source,
    std::uint32_t const feed_id,
    gtfsrt::FeedMessage const& message,
    std::optional<date::sys_seconds> const live_time) {
  auto& previous = state_->feeds_[feed_id];
  previous.source_ = source;
  auto const as_of = timestamp(message.header().timestamp());
  if (source == source_idx_t::invalid() || as_of == date::sys_seconds{} ||
      (live_time && as_of > *live_time + kClockSkew)) {
    return;
  }
  if (as_of < previous.as_of_) {
    return;
  }
  previous.as_of_ = as_of;
  auto const full =
      message.header().incrementality() == gtfsrt::FeedHeader::FULL_DATASET;
  auto next = std::unordered_map<std::string, report>{};
  auto& reports = full ? next : previous.reports_;
  for (auto const& entity : message.entity()) {
    if (entity.id().empty()) {
      continue;
    }
    auto const& v = entity.vehicle();
    auto const observed = timestamp(v.timestamp());
    auto const lat = v.position().latitude();
    auto const lon = v.position().longitude();
    if (entity.is_deleted() || !entity.has_vehicle() ||
        (!v.has_trip() && v.vehicle().id().empty()) ||
        !v.position().has_latitude() || !v.position().has_longitude() ||
        !std::isfinite(lat) || lat < -90.0F || lat > 90.0F ||
        !std::isfinite(lon) || lon < -180.0F || lon > 180.0F ||
        !valid_at(observed, as_of) ||
        (live_time && !valid_at(observed, *live_time))) {
      if (!full) {
        reports.erase(entity.id());
      }
      continue;
    }
    auto const it = reports.find(entity.id());
    if (it == reports.end() || observed >= it->second.observed_) {
      reports.insert_or_assign(entity.id(), report{v, observed});
    }
  }
  if (full) {
    previous.reports_ = std::move(next);
  }
}

date::sys_seconds vehicle_position_reader::current_time(
    std::optional<date::sys_seconds> const live_time) const {
  auto now = live_time.value_or(date::sys_seconds{});
  if (!live_time) {
    for (auto const& [_, f] : state_->feeds_) {
      now = std::max(now, f.as_of_);
    }
  }
  return now;
}

void vehicle_position_reader::write(
    timetable const& tt,
    rt_timetable& rtt,
    std::optional<date::sys_seconds> const live_time) {
  auto const now = current_time(live_time);
  struct latest_assignment {
    report const* report_;
    bool ambiguous_{false};
  };
  auto latest =
      std::map<std::pair<std::uint32_t, std::string_view>, latest_assignment>{};
  auto const vehicle_key = [](std::uint32_t const feed_id, report const& r) {
    return std::pair{feed_id, std::string_view{r.position_.vehicle().id()}};
  };
  for (auto& [feed_id, feed] : state_->feeds_) {
    std::erase_if(feed.reports_, [&](auto const& entry) {
      return !valid_at(entry.second.observed_, now);
    });
    for (auto const& [entity_id, report] : feed.reports_) {
      auto const key = vehicle_key(feed_id, report);
      if (key.second.empty()) {
        continue;
      }
      auto const [it, inserted] =
          latest.try_emplace(key, latest_assignment{&report});
      if (inserted) {
        continue;
      }
      auto& pick = it->second;
      if (pick.report_->observed_ < report.observed_) {
        pick = latest_assignment{&report};
      } else if (pick.report_->observed_ == report.observed_ &&
                 assignment(pick.report_->position_.trip()) !=
                     assignment(report.position_.trip())) {
        pick.ambiguous_ = true;
      }
    }
  }
  // Added runs differ in their real-time transport only.
  using key_t = std::pair<run, rt_transport_idx_t>;
  auto accepted = std::map<key_t, vehicle_position>{};
  auto conflict = std::map<key_t, date::sys_seconds>{};
  for (auto const& [feed_id, feed] : state_->feeds_) {
    for (auto const& [entity_id, report] : feed.reports_) {
      auto const current = latest.find(vehicle_key(feed_id, report));
      if (current != latest.end() &&
          (current->second.ambiguous_ ||
           current->second.report_->observed_ > report.observed_)) {
        continue;
      }
      try {
        auto const match = resolve_vehicle_trip(
            tt, rtt, feed.source_, report.position_.trip(), report.observed_);
        if (!match) {
          continue;
        }
        auto const& [matched, trip] = *match;
        auto const fr = frun{tt, &rtt, matched};
        if (matched.is_scheduled() &&
            fr[0U].get_trip_idx(event_type::kDep) != trip) {
          // A timetable can merge two published trips. Only attach to the trip
          // that identifies the run.
          continue;
        }
        auto const key = key_t{matched, matched.rt_};
        auto const it = accepted.find(key);
        if (it == accepted.end() || it->second.observed_ < report.observed_) {
          accepted.insert_or_assign(
              key,
              to_vehicle_position(tt, rtt, matched, trip, feed_id, report));
        } else if (auto& p = it->second; p.observed_ == report.observed_) {
          if (p.pos_.lat() != report.position_.position().latitude() ||
              p.pos_.lng() != report.position_.position().longitude()) {
            conflict.insert_or_assign(key, report.observed_);
          } else if (vehicle_key(feed_id, report) <
                     std::pair{p.feed_id_, std::string_view{p.vehicle_id_}}) {
            // Vehicles that report the same are picked in a fixed order.
            p.feed_id_ = feed_id;
            p.vehicle_id_ = report.position_.vehicle().id();
          }
        }
      } catch (std::exception const&) {
        // A malformed trip descriptor must not invalidate other observations.
      }
    }
  }

  rtt.vehicle_positions_.clear();
  for (auto& [key, position] : accepted) {
    auto const it = conflict.find(key);
    if (it == conflict.end() || it->second != position.observed_) {
      rtt.vehicle_positions_.push_back(std::move(position));
    }
  }
}

}  // namespace nigiri::rt
