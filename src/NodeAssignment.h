#pragma once
#include <stdint.h>

struct NodeAssignment {
  uint8_t version, index, count, first, last;
};

constexpr bool validNodeAssignment(NodeAssignment a, unsigned channels, unsigned maxNodes) {
  return a.count > 0 && a.count <= maxNodes && a.index < a.count &&
         a.first <= a.last && a.last < channels;
}

constexpr bool nodeAssignmentChanged(NodeAssignment current, NodeAssignment next) {
  return current.version != next.version || current.index != next.index ||
         current.count != next.count || current.first != next.first || current.last != next.last;
}

static_assert(validNodeAssignment({11, 2, 10, 8, 11}, 40, 24), "Valid partition");
static_assert(!validNodeAssignment({11, 0, 0, 0, 39}, 40, 24), "Reject zero nodes");
static_assert(!validNodeAssignment({11, 0, 25, 0, 1}, 40, 24), "Reject excessive count");
static_assert(!validNodeAssignment({11, 10, 10, 8, 11}, 40, 24), "Reject index outside count");
static_assert(!validNodeAssignment({11, 0, 10, 11, 8}, 40, 24), "Reject reversed range");
static_assert(!validNodeAssignment({11, 0, 10, 36, 40}, 40, 24), "Reject channel overflow");
static_assert(nodeAssignmentChanged({11, 2, 10, 8, 11}, {11, 3, 10, 12, 15}), "Reused version must apply changed assignment");
static_assert(nodeAssignmentChanged({11, 2, 10, 8, 11}, {11, 3, 10, 8, 11}), "Changed index");
static_assert(nodeAssignmentChanged({11, 2, 10, 8, 11}, {11, 2, 9, 8, 11}), "Changed count");
static_assert(nodeAssignmentChanged({11, 2, 10, 8, 11}, {11, 2, 10, 9, 11}), "Changed start");
static_assert(nodeAssignmentChanged({11, 2, 10, 8, 11}, {11, 2, 10, 8, 12}), "Changed end");
static_assert(nodeAssignmentChanged({255, 2, 10, 8, 11}, {1, 2, 10, 8, 11}), "Accept version wrap/restart");
static_assert(!nodeAssignmentChanged({11, 2, 10, 8, 11}, {11, 2, 10, 8, 11}), "Duplicate is unchanged");
