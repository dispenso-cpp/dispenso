/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// The CPU list, topology_spec and cache-group parsers behind CpuSet, driven with synthetic input.

#include <dispenso/cpu_set.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using dispenso::CpuSet;

// =============================================================================
// CPU List Parsing Tests
// =============================================================================

TEST(CpuSet, ParseSingleCpu) {
  std::string line = "5";
  auto set = dispenso::detail::parseLinuxCpuList(line.data());
  EXPECT_TRUE(set.contains(5));
  EXPECT_FALSE(set.contains(0));
  EXPECT_FALSE(set.contains(4));
  EXPECT_FALSE(set.contains(6));
  EXPECT_EQ(set.count(), 1);
}

TEST(CpuSet, ParseSimpleRange) {
  std::string line = "0-3";
  auto set = dispenso::detail::parseLinuxCpuList(line.data());
  for (int i = 0; i <= 3; ++i) {
    EXPECT_TRUE(set.contains(i)) << "Missing CPU " << i;
  }
  EXPECT_FALSE(set.contains(4));
  EXPECT_EQ(set.count(), 4);
}

TEST(CpuSet, ParseCommaSeparatedValues) {
  std::string line = "1,2";
  auto set = dispenso::detail::parseLinuxCpuList(line.data());
  EXPECT_TRUE(set.contains(1));
  EXPECT_TRUE(set.contains(2));
  EXPECT_FALSE(set.contains(0));
  EXPECT_FALSE(set.contains(3));
  EXPECT_EQ(set.count(), 2);
}

TEST(CpuSet, ParseMixedRangesAndValues) {
  std::string line = "0-3,8-11,16";
  auto set = dispenso::detail::parseLinuxCpuList(line.data());
  EXPECT_EQ(set.count(), 9);
  for (int i = 0; i <= 3; ++i) {
    EXPECT_TRUE(set.contains(i));
  }
  for (int i = 4; i <= 7; ++i) {
    EXPECT_FALSE(set.contains(i));
  }
  for (int i = 8; i <= 11; ++i) {
    EXPECT_TRUE(set.contains(i));
  }
  EXPECT_FALSE(set.contains(15));
  EXPECT_TRUE(set.contains(16));
  EXPECT_FALSE(set.contains(17));
}

TEST(CpuSet, ParseNonContiguousRanges) {
  // Typical dual-socket with SMT: node0 = 0-63,128-191
  std::string line = "0-63,128-191";
  auto set = dispenso::detail::parseLinuxCpuList(line.data());
  EXPECT_EQ(set.count(), 128);
  for (int i = 0; i <= 63; ++i) {
    EXPECT_TRUE(set.contains(i));
  }
  for (int i = 64; i <= 127; ++i) {
    EXPECT_FALSE(set.contains(i));
  }
  for (int i = 128; i <= 191; ++i) {
    EXPECT_TRUE(set.contains(i));
  }
}

TEST(CpuSet, ParseWithSpaces) {
  // sysfs files sometimes have trailing whitespace
  std::string line = "1, 2";
  auto set = dispenso::detail::parseLinuxCpuList(line.data());
  EXPECT_TRUE(set.contains(1));
  // Note: atoi(" 2") returns 2, so this should work
  EXPECT_TRUE(set.contains(2));
}

TEST(CpuSet, ParseEmptyString) {
  auto set = dispenso::detail::parseLinuxCpuList("");
  EXPECT_EQ(set.count(), 0);
}

TEST(CpuSet, ParseNonNumericInput) {
  auto set = dispenso::detail::parseLinuxCpuList("abc");
  EXPECT_EQ(set.count(), 0);
}

TEST(CpuSet, ParseTrailingComma) {
  auto set = dispenso::detail::parseLinuxCpuList("1,");
  EXPECT_EQ(set.count(), 1);
  EXPECT_TRUE(set.contains(1));
}

// =============================================================================
// FreeBSD topology_spec Parsing Tests
//
// These drive the parser directly with synthetic kern.sched.topology_spec XML,
// so nested and multi-socket paths are covered on every platform.
// =============================================================================

using dispenso::detail::parseCacheGroupsFromTopologySpec;

// Flat single L3 and no L2, the shape a 4-core FreeBSD 15.1 arm64 machine emits.
TEST(CpuSet, TopologySpecFlatL3) {
  const std::string xml = R"(<groups>
 <group level="1" cache-level="3">
  <cpu count="4" mask="f,0,0,0">0, 1, 2, 3</cpu>
 </group>
</groups>)";
  auto l3 = parseCacheGroupsFromTopologySpec(xml, 3);
  ASSERT_EQ(l3.size(), 1u);
  EXPECT_EQ(l3[0].cpus, (std::vector<int32_t>{0, 1, 2, 3}));
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec(xml, 2).empty());
}

// L3 over two L2 sibling groups: the matching group's own <cpu> must be taken,
// not a nested child's, and both nested L2 groups must be found.
TEST(CpuSet, TopologySpecNestedL3OverL2) {
  const std::string xml = R"(<groups>
 <group level="1" cache-level="3">
  <cpu count="4" mask="f">0, 1, 2, 3</cpu>
  <children>
   <group level="2" cache-level="2">
    <cpu count="2" mask="3">0, 1</cpu>
   </group>
   <group level="2" cache-level="2">
    <cpu count="2" mask="c">2, 3</cpu>
   </group>
  </children>
 </group>
</groups>)";
  auto l3 = parseCacheGroupsFromTopologySpec(xml, 3);
  ASSERT_EQ(l3.size(), 1u);
  EXPECT_EQ(l3[0].cpus, (std::vector<int32_t>{0, 1, 2, 3}));

  auto l2 = parseCacheGroupsFromTopologySpec(xml, 2);
  ASSERT_EQ(l2.size(), 2u);
  EXPECT_EQ(l2[0].cpus, (std::vector<int32_t>{0, 1}));
  EXPECT_EQ(l2[1].cpus, (std::vector<int32_t>{2, 3}));
}

// Two sockets: top group shares no cache (cache-level=0), each socket an L3.
TEST(CpuSet, TopologySpecMultiSocketL3) {
  const std::string xml = R"(<groups>
 <group level="1" cache-level="0">
  <cpu count="8" mask="ff">0, 1, 2, 3, 4, 5, 6, 7</cpu>
  <children>
   <group level="2" cache-level="3">
    <cpu count="4" mask="f">0, 1, 2, 3</cpu>
   </group>
   <group level="2" cache-level="3">
    <cpu count="4" mask="f0">4, 5, 6, 7</cpu>
   </group>
  </children>
 </group>
</groups>)";
  auto l3 = parseCacheGroupsFromTopologySpec(xml, 3);
  ASSERT_EQ(l3.size(), 2u);
  EXPECT_EQ(l3[0].cpus, (std::vector<int32_t>{0, 1, 2, 3}));
  EXPECT_EQ(l3[1].cpus, (std::vector<int32_t>{4, 5, 6, 7}));
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec(xml, 2).empty());
}

// Groups emitted out of CPU order must come back sorted by first CPU id.
TEST(CpuSet, TopologySpecSortsByFirstCpu) {
  const std::string xml = R"(<groups>
 <group level="1" cache-level="2">
  <cpu count="2" mask="30">4, 5</cpu>
 </group>
 <group level="1" cache-level="2">
  <cpu count="2" mask="3">0, 1</cpu>
 </group>
</groups>)";
  auto l2 = parseCacheGroupsFromTopologySpec(xml, 2);
  ASSERT_EQ(l2.size(), 2u);
  EXPECT_EQ(l2[0].cpus, (std::vector<int32_t>{0, 1}));
  EXPECT_EQ(l2[1].cpus, (std::vector<int32_t>{4, 5}));
}

// Kernel reports no cache levels (cf. the SMP(4) example): both queries empty.
TEST(CpuSet, TopologySpecNoMatchingCacheLevel) {
  const std::string xml = R"(<groups>
 <group level="1" cache-level="0">
  <cpu count="4" mask="f">0, 1, 2, 3</cpu>
  <children>
   <group level="2" cache-level="0">
    <cpu count="2" mask="3">0, 1</cpu>
   </group>
   <group level="2" cache-level="0">
    <cpu count="2" mask="c">2, 3</cpu>
   </group>
  </children>
 </group>
</groups>)";
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec(xml, 2).empty());
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec(xml, 3).empty());
}

// Empty, non-XML, and truncated inputs must not crash and yield no groups.
TEST(CpuSet, TopologySpecMalformedIsSafe) {
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec("", 3).empty());
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec("not xml at all", 3).empty());
  // Matching group but the CPU list is never closed with </cpu>.
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec("<group cache-level=\"3\"><cpu count=\"2\">0, 1", 3)
                  .empty());
  // Group tag itself never closed.
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec("<group cache-level=\"3\"", 3).empty());
}

// One input per defensive early-out in the parser.
TEST(CpuSet, TopologySpecDefensiveBranches) {
  // cache-level attribute quote is never closed.
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec("<group cache-level=\"3><cpu>1</cpu>", 3).empty());
  // Matching group with no <cpu> element at all.
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec("<group cache-level=\"3\"></group>", 3).empty());
  // The only <cpu> belongs to a nested child group, not the matching parent.
  {
    const std::string xml = R"(<group cache-level="3">
 <children>
  <group cache-level="2">
   <cpu count="1" mask="1">0</cpu>
  </group>
 </children>
</group>)";
    EXPECT_TRUE(parseCacheGroupsFromTopologySpec(xml, 3).empty());
    auto l2 = parseCacheGroupsFromTopologySpec(xml, 2);
    ASSERT_EQ(l2.size(), 1u);
    EXPECT_EQ(l2[0].cpus, (std::vector<int32_t>{0}));
  }
  // Matching group closes before a stray <cpu> that is not its own.
  EXPECT_TRUE(
      parseCacheGroupsFromTopologySpec("<group cache-level=\"3\"></group><cpu>5</cpu>", 3).empty());
  // <cpu tag never closed with '>'.
  EXPECT_TRUE(parseCacheGroupsFromTopologySpec("<group cache-level=\"3\"><cpu", 3).empty());
  // Trailing separators after the last id.
  {
    auto g = parseCacheGroupsFromTopologySpec("<group cache-level=\"3\"><cpu>1, </cpu>", 3);
    ASSERT_EQ(g.size(), 1u);
    EXPECT_EQ(g[0].cpus, (std::vector<int32_t>{1}));
  }
  // Non-numeric id list.
  EXPECT_TRUE(
      parseCacheGroupsFromTopologySpec("<group cache-level=\"3\"><cpu>abc</cpu>", 3).empty());
}

// A zero-padded cache-level value parses by numeric value, regardless of width.
TEST(CpuSet, TopologySpecPaddedCacheLevel) {
  auto g = parseCacheGroupsFromTopologySpec(
      "<group cache-level=\"00000003\"><cpu count=\"1\" mask=\"2\">1</cpu></group>", 3);
  ASSERT_EQ(g.size(), 1u);
  EXPECT_EQ(g[0].cpus, (std::vector<int32_t>{1}));
}

// =============================================================================
// buildGroupsFromCacheTopology (cache-aware thread grouping)
//
// Driven directly with synthetic L2/L3 cache groups so the grouping algorithm
// is exercised on every platform, including CI sandboxes without real topology
// or affinity permissions. The live-topology test below runs the same algorithm
// on real hardware when it is available.
// =============================================================================

using dispenso::CacheGroup;
using dispenso::ThreadGroup;
using dispenso::detail::buildGroupsFromCacheTopology;

// Two L3 caches, each holding two L2 atoms. With room for a full L3 worth of
// CPUs, each thread group should gather one L3's atoms and stop at the boundary.
TEST(CpuSet, BuildGroupsFromTopologyRespectsL3Boundaries) {
  const std::vector<CacheGroup> l2{{{0, 1}, 0}, {{2, 3}, 1}, {{4, 5}, 2}, {{6, 7}, 3}};
  const std::vector<CacheGroup> l3{{{0, 1, 2, 3}, 0}, {{4, 5, 6, 7}, 1}};

  const auto groups = buildGroupsFromCacheTopology(l2, l3, /*maxGroupSize=*/4);

  ASSERT_EQ(groups.size(), 2u);
  EXPECT_EQ(groups[0].cpus, (std::vector<int32_t>{0, 1, 2, 3}));
  EXPECT_EQ(groups[1].cpus, (std::vector<int32_t>{4, 5, 6, 7}));
}

// maxGroupSize caps how many L2 atoms merge: with room for only one atom, each
// L2 becomes its own thread group.
TEST(CpuSet, BuildGroupsFromTopologyRespectsMaxGroupSize) {
  const std::vector<CacheGroup> l2{{{0, 1}, 0}, {{2, 3}, 1}, {{4, 5}, 2}, {{6, 7}, 3}};
  const std::vector<CacheGroup> l3{{{0, 1, 2, 3}, 0}, {{4, 5, 6, 7}, 1}};

  const auto groups = buildGroupsFromCacheTopology(l2, l3, /*maxGroupSize=*/2);

  ASSERT_EQ(groups.size(), 4u);
  EXPECT_EQ(groups[0].cpus, (std::vector<int32_t>{0, 1}));
  EXPECT_EQ(groups[1].cpus, (std::vector<int32_t>{2, 3}));
  EXPECT_EQ(groups[2].cpus, (std::vector<int32_t>{4, 5}));
  EXPECT_EQ(groups[3].cpus, (std::vector<int32_t>{6, 7}));
}

// maxGroupSize is clamped up to the largest L2 atom, so cores sharing an L2 are
// never split even when the caller asks for a smaller group.
TEST(CpuSet, BuildGroupsFromTopologyNeverSplitsAnL2Atom) {
  const std::vector<CacheGroup> l2{{{0, 1, 2, 3}, 0}};
  const std::vector<CacheGroup> l3{{{0, 1, 2, 3}, 0}};

  const auto groups = buildGroupsFromCacheTopology(l2, l3, /*maxGroupSize=*/2);

  ASSERT_EQ(groups.size(), 1u);
  EXPECT_EQ(groups[0].cpus, (std::vector<int32_t>{0, 1, 2, 3}));
}

// When real cache topology is available, run the same algorithm on it and check
// the core invariant: no thread group spans more than one L3 cache. Skips on
// hosts (e.g. CI sandboxes) that expose no topology.
TEST(CpuSet, BuildGroupsFromRealTopologyStaysWithinL3) {
  const auto& l2 = CpuSet::l2CacheGroups();
  const auto& l3 = CpuSet::l3CacheGroups();
  if (l2.empty() || l3.empty()) {
    GTEST_SKIP() << "No L2/L3 cache topology on this host";
  }

  const auto groups = buildGroupsFromCacheTopology(l2, l3, /*maxGroupSize=*/1 << 20);

  for (const auto& tg : groups) {
    ASSERT_FALSE(tg.cpus.empty());
    const bool withinOneL3 = std::any_of(l3.begin(), l3.end(), [&](const CacheGroup& c) {
      const std::set<int32_t> l3cpus(c.cpus.begin(), c.cpus.end());
      return std::all_of(
          tg.cpus.begin(), tg.cpus.end(), [&](int32_t cpu) { return l3cpus.count(cpu) > 0; });
    });
    EXPECT_TRUE(withinOneL3) << "thread group starting at CPU " << tg.cpus[0]
                             << " spans multiple L3 caches";
  }
}
