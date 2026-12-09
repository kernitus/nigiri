#pragma once

#include <cstdint>
#include <algorithm>
#include <span>
#include <vector>

#include "nigiri/rt/rt_timetable.h"
#include "nigiri/rt/run.h"
#include "nigiri/timetable.h"

namespace nigiri::routing {

inline std::span<provider_idx_t const> transport_providers(
    timetable const& tt, transport_idx_t const t) {
  return std::span{tt.transport_section_providers_[t]};
}

inline std::span<provider_idx_t const> transport_providers(
    timetable const& tt, rt_timetable const& rtt, rt_transport_idx_t const t) {
  auto const scheduled = rtt.resolve_static(t);
  if (scheduled.is_valid()) {
    auto const providers = transport_providers(tt, scheduled.t_idx_);
    if (providers.size() <= 1U) {
      return providers;
    }
    if (std::ranges::all_of(
            providers, [&](auto const p) { return p == providers.front(); })) {
      return providers.first(1U);
    }

    // Scheduled updates keep the stop indices, including for platform
    // changes. Verify that every stop still corresponds to its scheduled
    // position before reusing a vector of different section providers.
    auto const scheduled_stops =
        tt.route_location_seq_[tt.transport_route_[scheduled.t_idx_]];
    if (std::ranges::equal(
            scheduled_stops, rtt.rt_transport_location_seq_[t],
            [&](auto const a, auto const b) {
              auto const from = tt.base(stop{a}.location_idx());
              auto const to = rtt.base(stop{b}.location_idx());
              if (from == to) {
                return true;
              }
              auto const equivalents = tt.locations_.equivalences_[from];
              return std::ranges::find(equivalents, to) != end(equivalents);
            })) {
      return providers;
    }
    return {};
  }
  auto const route = rtt.rt_transport_route_id_[t];
  if (route == route_id_idx_t::invalid()) {
    return {};
  }
  return {&tt.route_ids_[rtt.rt_transport_src_[t]].route_id_provider_[route],
          1U};
}

inline bool provider_allowed(std::span<provider_idx_t const> const allowed,
                             provider_idx_t const provider) {
  return allowed.empty() ||
         (provider != provider_idx_t::invalid() &&
          std::ranges::find(allowed, provider) != end(allowed));
}

inline std::span<provider_idx_t const> transport_providers(
    timetable const& tt, rt_timetable const* rtt, rt::run const& r) {
  return r.is_rt() ? transport_providers(tt, *rtt, r.rt_)
                   : transport_providers(tt, r.t_.t_idx_);
}

inline bool section_provider_allowed(
    std::span<provider_idx_t const> const allowed,
    std::span<provider_idx_t const> const providers,
    stop_idx_t const section) {
  auto const i = providers.size() == 1U ? 0U : section;
  return allowed.empty() ||
         (i < providers.size() && provider_allowed(allowed, providers[i]));
}

inline bool ride_providers_allowed(
    std::span<provider_idx_t const> const allowed,
    std::span<provider_idx_t const> const providers,
    stop_idx_t const boarding,
    stop_idx_t const alighting) {
  if (allowed.empty()) {
    return true;
  }
  if (providers.size() == 1U) {
    return provider_allowed(allowed, providers.front());
  }
  return boarding < alighting && alighting <= providers.size() &&
         std::ranges::all_of(
             providers.subspan(boarding, alighting - boarding),
             [&](auto const p) { return provider_allowed(allowed, p); });
}

enum class route_provider_match : std::uint8_t { kUnknown, kNone, kAll, kSome };

inline route_provider_match match_route_providers(
    timetable const& tt,
    route_idx_t const route,
    std::span<provider_idx_t const> const allowed) {
  using enum route_provider_match;
  if (allowed.empty()) {
    return kAll;
  }
  auto some_allowed = false;
  auto some_excluded = false;
  for (auto const t : tt.route_transport_ranges_[route]) {
    auto const providers = transport_providers(tt, t);
    some_excluded |= providers.empty();
    for (auto const p : providers) {
      if (provider_allowed(allowed, p)) {
        some_allowed = true;
      } else {
        some_excluded = true;
      }
      if (some_allowed && some_excluded) {
        return kSome;
      }
    }
  }
  return some_allowed ? kAll : kNone;
}

struct provider_filter {
  void set(std::span<provider_idx_t const> const allowed,
           std::size_t n_routes) {
    allowed_ = allowed;
    routes_.assign(allowed.empty() ? 0U : n_routes,
                   route_provider_match::kUnknown);
  }

  route_provider_match match(timetable const& tt, route_idx_t const route) {
    using enum route_provider_match;
    if (allowed_.empty()) {
      return kAll;
    }
    auto& cached = routes_[to_idx(route)];
    if (cached == kUnknown) {
      cached = match_route_providers(tt, route, allowed_);
    }
    return cached;
  }

  std::span<provider_idx_t const> allowed_{};
  std::vector<route_provider_match> routes_;
};

}  // namespace nigiri::routing
