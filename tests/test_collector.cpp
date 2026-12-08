#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

#include <aember-stats/collector.h>

using namespace aember::stats;

namespace {

const std::filesystem::path kData = AEMBER_STATS_TEST_DATA;

std::string Read(const std::filesystem::path& path) {
  std::ifstream f{path};
  return {std::istreambuf_iterator<char>{f}, {}};
}

Paths FixturePaths() {
  Paths p;
  p.proc = kData / "proc";
  p.sys = kData / "sys";
  p.heartbeat = kData / "heartbeat.json";
  p.disks = {kData};
  return p;
}

}  // namespace

TEST(ParseProcStat, SumsAllCpusAndCountsIdleAndIowaitAsIdle) {
  const auto t = ParseProcStat(Read(kData / "proc" / "stat"));
  ASSERT_TRUE(t);
  EXPECT_EQ(t->total, 1000U);
  EXPECT_EQ(t->busy, 150U);  // user 100 + system 50
  EXPECT_EQ(CountCpus(Read(kData / "proc" / "stat")), 2);
}

TEST(ParseProcStat, RejectsGarbage) {
  EXPECT_FALSE(ParseProcStat(""));
  EXPECT_FALSE(ParseProcStat("cpu  1 2 x 4\n"));
  EXPECT_FALSE(ParseProcStat("cpu 1 2\n"));
}

TEST(CpuPercent, IsTheBusyShareOfTheElapsedJiffies) {
  EXPECT_DOUBLE_EQ(CpuPercent({100, 1000}, {150, 1100}), 50.0);
  EXPECT_DOUBLE_EQ(CpuPercent({100, 1000}, {100, 1000}), 0.0);  // no time
  EXPECT_DOUBLE_EQ(CpuPercent({100, 1000}, {50, 1100}), 0.0);   // reset
}

TEST(ParseMeminfo, ReadsTotalAndAvailable) {
  const auto m = ParseMeminfo(Read(kData / "proc" / "meminfo"));
  ASSERT_TRUE(m);
  EXPECT_EQ(m->total_kb, 512000U);
  EXPECT_EQ(m->available_kb, 384000U);
  EXPECT_FALSE(ParseMeminfo("MemTotal: 1 kB\n"));  // no MemAvailable
}

TEST(ParseLoadavgAndUptime, ReadTheFirstFields) {
  const auto l = ParseLoadavg(Read(kData / "proc" / "loadavg"));
  ASSERT_TRUE(l);
  EXPECT_DOUBLE_EQ(l->one, 0.52);
  EXPECT_DOUBLE_EQ(l->fifteen, 0.10);
  EXPECT_DOUBLE_EQ(*ParseUptime(Read(kData / "proc" / "uptime")), 3725.42);
  EXPECT_FALSE(ParseLoadavg("1.0 2.0"));
}

TEST(ParseNetDev, SkipsHeadersAndLoopback) {
  const auto net = ParseNetDev(Read(kData / "proc" / "net" / "dev"));
  ASSERT_EQ(net.size(), 1U);
  EXPECT_EQ(net.at("eth0").rx_bytes, 1000000U);
  EXPECT_EQ(net.at("eth0").tx_bytes, 200000U);
}

TEST(Json, EscapesStringsAndKeepsObjectsOnOneLine) {
  EXPECT_EQ(JsonString("a\"b\\c\n"), R"("a\"b\\c\n")");
  EXPECT_EQ(JsonString(std::string{"\x01", 1}), R"("\u0001")");
  EXPECT_EQ(*JsonObject("  {\"a\":\n1}\n"), "{\"a\": 1}");
  EXPECT_FALSE(JsonObject(""));
  EXPECT_FALSE(JsonObject("[1,2]"));
  EXPECT_FALSE(JsonObject("{\"truncated\":"));
}

// Regression: a lone surrogate escape ("\uDDDD") passed the strict check,
// but nlohmann/json and Qt refuse it, so one such heartbeat made the whole
// stats line unreadable (found by fuzz_json).
TEST(Json, SurrogatesMustBePaired) {
  EXPECT_TRUE(JsonObject(R"({"a":"\ud83d\ude00"})"));   // a pair: U+1F600
  EXPECT_TRUE(JsonObject(R"({"a":"\u00e9\uFFFD"})"));
  EXPECT_FALSE(JsonObject(R"({"a":"\uDDDD"})"));         // lone low
  EXPECT_FALSE(JsonObject(R"({"a":"\ud83d"})"));         // lone high
  EXPECT_FALSE(JsonObject(R"({"a":"\ud83dx"})"));
  EXPECT_FALSE(JsonObject(R"({"a":"\ud83d\u0041"})"));  // high, not low
  EXPECT_FALSE(JsonObject(R"({"a":"\ud83d\"})"));
}

// Regression: JsonObject() only looked at the braces, so a broken heartbeat
// went out verbatim, the whole stats line wasn't JSON and aember-monitor
// dropped the sample (found by fuzz_sample).
TEST(Json, ObjectsMustBeValidJson) {
  EXPECT_TRUE(JsonObject(R"({"a":[1,-2.5e3,true,false,null,{"b":"é\n"}]})"));
  EXPECT_TRUE(JsonObject("{}"));
  for (const char* bad :
       {R"({"a":})",
        R"({"services":[{"1e309:"x"}]})",
        R"({"a":1,})",
        R"({"a":01})",
        R"({"a":1e999})",  // doesn't fit a double: strict parsers refuse it
        R"({"a":"\x"})",
        R"({"a":NaN})",
        "{\"a\":\"tab\tin a string\"}",
        "{\"a\":\"\xff\"}",          // not UTF-8
        "{\"a\":\"\xed\xa0\x80\"}",  // a surrogate
        "{\"a\":\"\xc0\xaf\"}",      // overlong
        "{} {}"}) {
    EXPECT_FALSE(JsonObject(bad)) << bad;
  }
  std::string deep = "{\"a\":";
  for (int i = 0; i < 200; ++i) deep += "[";
  for (int i = 0; i < 200; ++i) deep += "]";
  EXPECT_FALSE(JsonObject(deep + "}"));  // nesting is limited
}

// Every way out of the strict checker (the mutation run found most of them
// untested): each of these must be refused, the near misses accepted.
TEST(Json, StrictCheckerRefusesEachBrokenPart) {
  for (const char* bad : {
           R"( [] )",            // not an object
           R"({"a" 1})",         // no colon
           R"({"a":1 "b":2})",   // no comma between members
           R"({1:2})",           // key isn't a string
           R"({"a":[1 2]})",     // no comma in an array
           R"({"a":[1,]})",      // trailing comma in an array
           R"({"a":tru})",       // cut-off literal
           R"({"a":"open)",      // no closing quote
           R"({"a":"\)",         // escape at the end
           R"({"a":"\u12"})",    // short \u
           R"({"a":"\u12g4"})",  // not hex
           R"({"a":1.})",        // no fraction digits
           R"({"a":1e})",        // no exponent digits
           R"({"a":-})",         // no digits
           R"({"a")",            // cut off after a key
           "{\"a\":\"\x01\"}",   // a control character
       }) {
    EXPECT_FALSE(JsonObject(bad)) << bad;
  }
  for (const char* good : {
           R"({"a":[]})",
           R"({"a":[1,2]})",
           R"({"a":"é\n\"\\\/"})",
           R"({"a":-0.5E+2})",
           R"( {"a" : { "b" : null } } )",
       }) {
    EXPECT_TRUE(JsonObject(good)) << good;
  }
}

TEST(Json, Utf8SequencesOfEveryLength) {
  // Valid: 2, 3 and 4 bytes, at the edges of their ranges.
  for (const std::string ok : {"\xc2\x80",
                               "\xe0\xa0\x80",
                               "\xef\xbf\xbf",
                               "\xed\x9f\xbf",
                               "\xf0\x90\x80\x80",
                               "\xf4\x8f\xbf\xbf"}) {
    EXPECT_EQ(JsonString(ok), "\"" + ok + "\"");
  }
  // Invalid: overlong 3/4-byte forms, above U+10FFFF, bad continuation
  // bytes, a lead byte that starts nothing.
  for (const std::string bad : {"\xe0\x9f\xbf",
                                "\xf0\x8f\xbf\xbf",
                                "\xf4\x90\x80\x80",
                                "\xe1\x80\x7f",
                                "\xe1\xc0\x80",
                                "\xf5\x80\x80\x80"}) {
    const auto out = JsonString(bad);
    EXPECT_NE(out.find("\\ufffd"), std::string::npos) << out;
    EXPECT_EQ(out.find(bad), std::string::npos) << out;
  }
}

// Regression: bytes that aren't UTF-8 (an interface or sensor name) were
// copied into the JSON string as they were (found by fuzz_json).
TEST(Json, StringsAreUtf8) {
  EXPECT_EQ(JsonString("eth0\xff"), R"("eth0\ufffd")");
  EXPECT_EQ(JsonString("caf\xc3\xa9"), "\"caf\xc3\xa9\"");
  EXPECT_EQ(JsonString("\xe2\x82"), R"("\ufffd\ufffd")");  // cut off
}

// Regression: "inf" or "nan" in /proc/loadavg or /proc/uptime gave
// "inf" in the JSON and undefined behaviour in the integer conversion of
// the uptime (found by fuzz_parsers).
TEST(ParseLoadavgAndUptime, OnlyFiniteNumbers) {
  EXPECT_FALSE(ParseLoadavg("inf 0.1 0.1 1/80 1"));
  EXPECT_FALSE(ParseLoadavg("0.1 nan 0.1 1/80 1"));
  EXPECT_FALSE(ParseUptime("inf 1"));
  EXPECT_FALSE(ParseUptime("1e300 1"));
  EXPECT_FALSE(ParseUptime("-5 1"));
}

TEST(Collector, FirstSampleHasEverySection) {
  Collector c{FixturePaths()};
  const auto s = c.Sample();
  EXPECT_TRUE(s.starts_with("{\"version\":1,"));
  EXPECT_TRUE(s.ends_with("}"));
  EXPECT_EQ(s.find('\n'), std::string::npos);
  for (const auto* key : {"\"uptime_s\":3725",
                          "\"cores\":2",
                          "\"used_percent\":25.0",
                          "\"load\":[0.52,0.25,0.10]",
                          "\"iface\":\"eth0\"",
                          "\"type\":\"cpu-thermal\",\"celsius\":42.5",
                          "\"disks\":[{\"path\":",
                          "\"aember\":{\"pid1\":{\"pid\":1"}) {
    EXPECT_NE(s.find(key), std::string::npos) << key << " in " << s;
  }
  // No previous sample yet: no CPU usage, no rates.
  EXPECT_NE(s.find("\"percent\":0.0"), std::string::npos);
  EXPECT_NE(s.find("\"rx_bps\":0"), std::string::npos);
}

TEST(Collector, RatesComeFromTheElapsedTime) {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("aember-stats-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  std::filesystem::copy(kData, dir, std::filesystem::copy_options::recursive);
  Paths p = FixturePaths();
  p.proc = dir / "proc";
  Collector c{p};
  const auto t0 =
      std::chrono::steady_clock::time_point{} + std::chrono::hours{1};
  c.SetNow(t0);
  c.Sample();

  // 2 s later: +2000 rx bytes, +1000 tx bytes, 50 of 100 jiffies busy.
  std::ofstream{dir / "proc" / "net" / "dev"}
      << "  eth0: 1002000 0 0 0 0 0 0 0 201000 0 0 0 0 0 0 0\n";
  std::ofstream{dir / "proc" / "stat"} << "cpu  150 0 50 850 50 0 0 0\n";
  c.SetNow(t0 + std::chrono::seconds{2});
  const auto s = c.Sample();
  EXPECT_NE(s.find("\"rx_bps\":1000,\"tx_bps\":500"), std::string::npos) << s;
  EXPECT_NE(s.find("\"percent\":50.0"), std::string::npos) << s;
  std::filesystem::remove_all(dir);
}

TEST(Collector, MissingFilesGiveASampleWithoutThem) {
  Paths p;
  p.proc = "/nonexistent/proc";
  p.sys = "/nonexistent/sys";
  p.heartbeat = "/nonexistent/heartbeat.json";
  p.disks = {"/nonexistent"};
  Collector c{p};
  const auto s = c.Sample();
  EXPECT_NE(s.find("\"aember\":null}"), std::string::npos) << s;
  EXPECT_NE(s.find("\"net\":[]"), std::string::npos);
  EXPECT_NE(s.find("\"disks\":[]"), std::string::npos);
}

// Regression: after aember renamed its status file to aember-status.json,
// the default still read aember-monitor.json and every sample had
// "aember":null.
TEST(Collector, DefaultStatusFileIsAembersCurrentName) {
  EXPECT_EQ(Paths{}.heartbeat, "/host-logs/aember-status.json");
}
