#pragma once
#include <stdint.h>

// Legacy nodes cannot acknowledge applied assignments. Refresh at rendezvous
// even after send queueing cleared dirty; queue acceptance is not delivery.
constexpr bool assignmentRefreshDue(bool dirty, uint32_t lastQueued, uint32_t now) {
  return dirty || uint32_t(now - lastQueued) >= 5000;
}
static_assert(assignmentRefreshDue(true, 100, 100), "New topology is immediate");
static_assert(!assignmentRefreshDue(false, 100, 5099), "Rate limit refresh");
static_assert(assignmentRefreshDue(false, 100, 5100), "Recover missed delivery");
static_assert(!assignmentRefreshDue(false, UINT32_MAX - 99, 100), "Wrap: too early");
static_assert(assignmentRefreshDue(false, UINT32_MAX - 99, 4900), "Wrap: due");
