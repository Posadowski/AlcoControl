#include <string>
#include "unity.h"
#include "boot_validator.hpp"

using namespace alco::ota;
using V = BootValidator::Verdict;

namespace {
BootValidator::Config cfg(uint32_t minRun = 30000, uint32_t timeout = 90000) {
    BootValidator::Config c;
    c.minRunMs = minRun;
    c.timeoutMs = timeout;
    return c;
}

// The class holds a mutex and is not movable, so the helper configures an existing object.
void setup(BootValidator& v, uint64_t startMs) {
    v.require("sensor");
    v.require("http");
    v.require("heater");
    v.begin(startMs);
}
}

TEST_CASE("Boot: nothing is decided before begin()", "[boot_validator]")
{
    BootValidator v(cfg());
    v.require("a");
    v.markOk("a");
    TEST_ASSERT_TRUE(v.evaluate(1000000) == V::Pending);
}

TEST_CASE("Boot: all checks OK but too early stays pending, then passes at minRun", "[boot_validator]")
{
    BootValidator v;
    v.require("a");
    v.begin(1000);
    v.markOk("a");
    TEST_ASSERT_TRUE(v.evaluate(1000) == V::Pending);
    TEST_ASSERT_TRUE(v.evaluate(1000 + 29999) == V::Pending);
    TEST_ASSERT_TRUE(v.evaluate(1000 + 30000) == V::Passed);              // exactly minRunMs
}

TEST_CASE("Boot: a missing check fails at the timeout, not before", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 1000);
    v.markOk("sensor");
    v.markOk("http");                                                      // "heater" never reports
    TEST_ASSERT_TRUE(v.evaluate(1000 + 89999) == V::Pending);
    TEST_ASSERT_TRUE(v.evaluate(1000 + 90000) == V::Failed);
    TEST_ASSERT_EQUAL_STRING("timeout, missing: heater", v.reason().c_str());
}

TEST_CASE("Boot: the failure reason lists every missing check in order", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 0);
    v.markOk("http");
    TEST_ASSERT_TRUE(v.evaluate(90000) == V::Failed);
    TEST_ASSERT_EQUAL_STRING("timeout, missing: sensor, heater", v.reason().c_str());
}

TEST_CASE("Boot: a check that fails for good fails at once", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 1000);
    v.markOk("sensor");
    v.markFailed("http");                                                  // e.g. the HTTP server did not start
    TEST_ASSERT_TRUE(v.evaluate(1500) == V::Failed);                       // no waiting for the timeout
    TEST_ASSERT_EQUAL_STRING("check failed: http", v.reason().c_str());
}

TEST_CASE("Boot: a check that was OK and then failed still fails the validation", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 0);
    v.markOk("sensor");
    v.markOk("http");
    v.markOk("heater");
    v.markFailed("heater");                                                // the control task died during the run
    TEST_ASSERT_TRUE(v.evaluate(10000) == V::Failed);
}

TEST_CASE("Boot: a failure cannot be undone by a later OK", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 0);
    v.markFailed("sensor");
    v.markOk("sensor");
    v.markOk("http");
    v.markOk("heater");
    TEST_ASSERT_TRUE(v.evaluate(60000) == V::Failed);
}

TEST_CASE("Boot: the verdict is latched", "[boot_validator]")
{
    BootValidator pass(cfg());
    setup(pass, 0);
    pass.markOk("sensor");
    pass.markOk("http");
    pass.markOk("heater");
    TEST_ASSERT_TRUE(pass.evaluate(30000) == V::Passed);
    pass.markFailed("sensor");                                             // too late, the image is already kept
    TEST_ASSERT_TRUE(pass.evaluate(40000) == V::Passed);

    BootValidator fail(cfg());
    setup(fail, 0);
    TEST_ASSERT_TRUE(fail.evaluate(90000) == V::Failed);
    fail.markOk("sensor");
    fail.markOk("http");
    fail.markOk("heater");
    TEST_ASSERT_TRUE(fail.evaluate(100000) == V::Failed);
}

TEST_CASE("Boot: unknown check names are ignored and reported", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 0);
    TEST_ASSERT_FALSE(v.markOk("typo"));
    TEST_ASSERT_FALSE(v.markFailed("typo"));
    TEST_ASSERT_TRUE(v.markOk("sensor"));
    TEST_ASSERT_EQUAL_INT(2, (int)v.missing().size());
}

TEST_CASE("Boot: no required checks passes after the minimum run", "[boot_validator]")
{
    BootValidator v(cfg(5000, 10000));
    v.begin(0);
    TEST_ASSERT_TRUE(v.evaluate(4999) == V::Pending);
    TEST_ASSERT_TRUE(v.evaluate(5000) == V::Passed);
}

TEST_CASE("Boot: a timeout shorter than the minimum run is raised to it", "[boot_validator]")
{
    BootValidator v(cfg(30000, 10000));                                    // nonsense: timeout < minRun
    v.require("a");
    v.begin(0);
    TEST_ASSERT_TRUE(v.evaluate(10000) == V::Pending);                     // the raw 10 s timeout would fail here
    v.markOk("a");                                                         // the check arrives at 20 s
    TEST_ASSERT_TRUE(v.evaluate(29999) == V::Pending);
    TEST_ASSERT_TRUE(v.evaluate(30000) == V::Passed);
}

TEST_CASE("Boot: duplicates are ignored and missing() shrinks as checks pass", "[boot_validator]")
{
    BootValidator v(cfg());
    v.require("a");
    v.require("b");
    v.require("a");
    TEST_ASSERT_EQUAL_INT(2, (int)v.missing().size());
    v.markOk("a");
    v.markOk("a");                                                         // idempotent
    auto m = v.missing();
    TEST_ASSERT_EQUAL_INT(1, (int)m.size());
    TEST_ASSERT_EQUAL_STRING("b", m[0].c_str());
}

TEST_CASE("Boot: a clock that goes backwards does not decide anything", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 50000);
    v.markOk("sensor");
    v.markOk("http");
    v.markOk("heater");
    TEST_ASSERT_TRUE(v.evaluate(100) == V::Pending);                       // now < start
}

TEST_CASE("Boot: reset starts from scratch", "[boot_validator]")
{
    BootValidator v(cfg());
    setup(v, 0);
    TEST_ASSERT_TRUE(v.evaluate(90000) == V::Failed);
    v.reset(cfg(1000, 2000));
    v.require("x");
    v.begin(0);
    TEST_ASSERT_EQUAL_STRING("", v.reason().c_str());
    v.markOk("x");
    TEST_ASSERT_TRUE(v.evaluate(1000) == V::Passed);
}

TEST_CASE("Boot: bootInfoJson", "[boot_validator][json]")
{
    BootInfo b;
    b.version = "v1.2.3";
    b.state = "pending";
    b.validated = false;
    b.rollbackPossible = true;
    b.rolledBackVersion = "v1.2.2\"x";
    TEST_ASSERT_EQUAL_STRING(
        "{\"version\":\"v1.2.3\",\"state\":\"pending\",\"validated\":false,\"rollback_possible\":true,"
        "\"rolled_back_version\":\"v1.2.2\\\"x\"}",
        bootInfoJson(b).c_str());

    BootInfo ok;
    ok.version = "v1";
    ok.state = "valid";
    TEST_ASSERT_EQUAL_STRING(
        "{\"version\":\"v1\",\"state\":\"valid\",\"validated\":true,\"rollback_possible\":false,"
        "\"rolled_back_version\":\"\"}",
        bootInfoJson(ok).c_str());
}
