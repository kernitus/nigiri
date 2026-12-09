#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nigiri/types.h"

namespace nigiri {

struct timetable;

struct stop_closures {
  struct rule {
    location_idx_t location_;
    source_idx_t source_;
    route_id_idx_t route_{route_id_idx_t::invalid()};
    provider_idx_t agency_{provider_idx_t::invalid()};
    route_type_t type_{route_type_t::invalid()};
    direction_id_t direction_{direction_id_t::invalid()};
    trip_idx_t trip_{trip_idx_t::invalid()};
    transport instance_{transport::invalid()};
    std::shared_ptr<std::vector<interval<unixtime_t>> const> periods_;
  };

  using feed_t = hash_map<std::string, std::vector<rule>>;

  bool empty() const noexcept { return by_location_.empty(); }
  bool may_affect_route(route_idx_t const route) const {
    return routes_.contains(route);
  }
  bool affects(interval<unixtime_t> const& time) const noexcept {
    return !empty() && coverage_.overlaps(time);
  }

  void update(timetable const&,
              source_idx_t,
              std::uint32_t feed_id,
              bool full_dataset,
              feed_t);

private:
  friend struct rt_timetable;

  static constexpr auto kMaxParentDepth = 3U;

  std::map<std::pair<source_idx_t, std::uint32_t>, feed_t> feeds_;
  hash_map<location_idx_t, std::vector<rule>> by_location_;
  hash_set<route_idx_t> routes_;
  interval<unixtime_t> coverage_{};
};

}  // namespace nigiri
