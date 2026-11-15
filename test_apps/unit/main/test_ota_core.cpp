#include <string>
#include <vector>
#include "unity.h"
#include "ota_core.hpp"

using namespace alco::ota;

// ======================= progress =======================

TEST_CASE("Ota: percentOf", "[ota_core][progress]")
{
    TEST_ASSERT_EQUAL_INT(0, percentOf(0, 1000));
    TEST_ASSERT_EQUAL_INT(50, percentOf(500, 1000));
    TEST_ASSERT_EQUAL_INT(1, percentOf(10, 1000));
    TEST_ASSERT_EQUAL_INT(100, percentOf(1000, 1000));
    TEST_ASSERT_EQUAL_INT(100, percentOf(2000, 1000));          // never more than 100
    TEST_ASSERT_EQUAL_INT(0, percentOf(500, 0));                // unknown total
    TEST_ASSERT_EQUAL_INT(0, percentOf(500, -1));               // esp_https_ota returns -1 when chunked
    TEST_ASSERT_EQUAL_INT(0, percentOf(-5, 1000));
    TEST_ASSERT_EQUAL_INT(50, percentOf(1500000, 3000000));     // large images do not overflow
}

TEST_CASE("Ota: the old formula reported ~0 percent, the cumulative one does not", "[ota_core][progress]")
{
    // old: data_len * 100 / content_length for ONE chunk
    const int64_t total = 1000000, chunk = 1460;
    TEST_ASSERT_EQUAL_INT(0, (int)(chunk * 100 / total));
    TEST_ASSERT_EQUAL_INT(75, percentOf(750000, total));
}

// ======================= status =======================

TEST_CASE("OtaStatus: starts idle and not busy", "[ota_core][status]")
{
    OtaStatus s;
    OtaSnapshot a = s.snapshot();
    TEST_ASSERT_EQUAL_STRING("idle", toString(a.state));
    TEST_ASSERT_EQUAL_INT(0, a.percent);
    TEST_ASSERT_FALSE(s.busy());
}

TEST_CASE("OtaStatus: only one update at a time", "[ota_core][status]")
{
    OtaStatus s;
    TEST_ASSERT_TRUE(s.tryBegin(OtaState::Downloading));
    TEST_ASSERT_TRUE(s.busy());
    TEST_ASSERT_FALSE(s.tryBegin(OtaState::Downloading));
    TEST_ASSERT_FALSE(s.tryBegin(OtaState::Checking));          // a check cannot start in the middle of an update

    s.setState(OtaState::Finalizing, "Verifying image...");
    TEST_ASSERT_TRUE(s.busy());
    TEST_ASSERT_FALSE(s.tryBegin(OtaState::Downloading));
}

TEST_CASE("OtaStatus: progress never reaches 100 before success", "[ota_core][status]")
{
    OtaStatus s;
    s.tryBegin(OtaState::Downloading);
    s.setProgress(500, 1000);
    TEST_ASSERT_EQUAL_INT(50, s.snapshot().percent);
    s.setProgress(1000, 1000);                                  // all bytes received, image not verified yet
    TEST_ASSERT_EQUAL_INT(99, s.snapshot().percent);
    s.succeed("done");
    OtaSnapshot a = s.snapshot();
    TEST_ASSERT_EQUAL_INT(100, a.percent);
    TEST_ASSERT_EQUAL_STRING("success", toString(a.state));
    TEST_ASSERT_FALSE(s.busy());
}

TEST_CASE("OtaStatus: progress is ignored outside of downloading", "[ota_core][status]")
{
    OtaStatus s;
    s.setProgress(500, 1000);
    TEST_ASSERT_EQUAL_INT(0, s.snapshot().percent);             // idle
    s.tryBegin(OtaState::Checking);
    s.setProgress(500, 1000);
    TEST_ASSERT_EQUAL_INT(0, s.snapshot().percent);             // checking
}

TEST_CASE("OtaStatus: unknown total keeps the progress at 0", "[ota_core][status]")
{
    OtaStatus s;
    s.tryBegin(OtaState::Downloading);
    s.setProgress(123456, -1);
    TEST_ASSERT_EQUAL_INT(0, s.snapshot().percent);
}

TEST_CASE("OtaStatus: failure is reported and allows a new attempt", "[ota_core][status]")
{
    OtaStatus s;
    TEST_ASSERT_TRUE(s.tryBegin(OtaState::Downloading));
    s.setProgress(300, 1000);
    s.fail("Update failed: connection lost");
    OtaSnapshot a = s.snapshot();
    TEST_ASSERT_EQUAL_STRING("failed", toString(a.state));
    TEST_ASSERT_EQUAL_STRING("Update failed: connection lost", a.message.c_str());
    TEST_ASSERT_FALSE(s.busy());

    TEST_ASSERT_TRUE(s.tryBegin(OtaState::Downloading));        // retry
    TEST_ASSERT_EQUAL_INT(0, s.snapshot().percent);             // and the old progress is gone
}

TEST_CASE("OtaStatus: tryBegin sets a message for the kind of work", "[ota_core][status]")
{
    OtaStatus s;
    s.tryBegin(OtaState::Checking);
    TEST_ASSERT_EQUAL_STRING("Checking for updates...", s.snapshot().message.c_str());
    s.setState(OtaState::Idle, "Up to date");
    s.tryBegin(OtaState::Downloading);
    TEST_ASSERT_EQUAL_STRING("Starting update...", s.snapshot().message.c_str());
}

// ======================= WiFi link policy =======================

TEST_CASE("Link: nothing is retried while idle", "[ota_core][link]")
{
    WifiLinkPolicy p;
    TEST_ASSERT_FALSE(p.onDisconnected());
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Idle);
}

TEST_CASE("Link: an attempt retries a limited number of times, then fails", "[ota_core][link]")
{
    WifiLinkPolicy p;
    p.beginAttempt(3);
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Connecting);
    TEST_ASSERT_TRUE(p.onDisconnected());
    TEST_ASSERT_TRUE(p.onDisconnected());
    TEST_ASSERT_TRUE(p.onDisconnected());
    TEST_ASSERT_FALSE(p.onDisconnected());                      // 4th failure: out of retries
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Failed);
    TEST_ASSERT_FALSE(p.onDisconnected());                      // and it stays quiet
}

TEST_CASE("Link: getting an IP ends the attempt", "[ota_core][link]")
{
    WifiLinkPolicy p;
    p.beginAttempt(5);
    TEST_ASSERT_TRUE(p.onDisconnected());
    p.onGotIp();
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Connected);
}

TEST_CASE("Link: a lost link is re-established with a fresh budget", "[ota_core][link]")
{
    WifiLinkPolicy p;
    p.beginAttempt(2);
    p.onGotIp();
    TEST_ASSERT_TRUE(p.onDisconnected());                       // router restarted: reconnect
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Connecting);
    TEST_ASSERT_TRUE(p.onDisconnected());                       // second try
    TEST_ASSERT_FALSE(p.onDisconnected());                      // budget used up
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Failed);
}

TEST_CASE("Link: a new attempt resets the counters", "[ota_core][link]")
{
    WifiLinkPolicy p;
    p.beginAttempt(1);
    p.onDisconnected();
    p.onDisconnected();                                         // failed
    p.beginAttempt(2);
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Connecting);
    TEST_ASSERT_TRUE(p.onDisconnected());
    TEST_ASSERT_TRUE(p.onDisconnected());
    TEST_ASSERT_FALSE(p.onDisconnected());
}

TEST_CASE("Link: giveUp (timeout) stops further retries", "[ota_core][link]")
{
    WifiLinkPolicy p;
    p.beginAttempt(5);
    p.giveUp();
    TEST_ASSERT_FALSE(p.onDisconnected());
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Failed);
}

TEST_CASE("Link: an IP without any attempt (restored connection) counts as connected", "[ota_core][link]")
{
    WifiLinkPolicy p;
    p.onGotIp();
    TEST_ASSERT_TRUE(p.phase() == WifiLinkPolicy::Phase::Connected);
}

// ======================= scan results =======================

TEST_CASE("Scan: hidden networks are dropped, duplicates keep the strongest AP", "[ota_core][scan]")
{
    std::vector<ScanEntry> raw = {
        {"Home", -70, 3}, {"", -40, 3}, {"Home", -50, 4}, {"Cafe", -80, 0}, {"Home", -60, 3},
    };
    auto m = mergeScan(raw, 10);
    TEST_ASSERT_EQUAL_INT(2, (int)m.size());
    TEST_ASSERT_EQUAL_STRING("Home", m[0].ssid.c_str());
    TEST_ASSERT_EQUAL_INT(-50, m[0].rssi);
    TEST_ASSERT_EQUAL_INT(4, m[0].authMode);                    // the auth mode of the strongest AP
    TEST_ASSERT_EQUAL_STRING("Cafe", m[1].ssid.c_str());
}

TEST_CASE("Scan: sorted by signal, capped, ties keep the scan order", "[ota_core][scan]")
{
    std::vector<ScanEntry> raw = {{"a", -80, 0}, {"b", -50, 0}, {"c", -50, 0}, {"d", -30, 0}, {"e", -90, 0}};
    auto m = mergeScan(raw, 4);
    TEST_ASSERT_EQUAL_INT(4, (int)m.size());
    TEST_ASSERT_EQUAL_STRING("d", m[0].ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("b", m[1].ssid.c_str());           // before "c": same signal, scanned first
    TEST_ASSERT_EQUAL_STRING("c", m[2].ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("a", m[3].ssid.c_str());
}

TEST_CASE("Scan: empty input and a zero cap", "[ota_core][scan]")
{
    TEST_ASSERT_EQUAL_INT(0, (int)mergeScan({}, 10).size());
    TEST_ASSERT_EQUAL_INT(0, (int)mergeScan({{"a", -50, 0}}, 0).size());
}

// ======================= versions and URLs =======================

TEST_CASE("Version: parseVersionText accepts a plain version", "[ota_core][version]")
{
    TEST_ASSERT_EQUAL_STRING("v1.2.3", parseVersionText("v1.2.3").c_str());
    TEST_ASSERT_EQUAL_STRING("v1.2.3", parseVersionText("v1.2.3\n").c_str());
    TEST_ASSERT_EQUAL_STRING("0066b12", parseVersionText("  0066b12 \r\nignored second line").c_str());
    TEST_ASSERT_EQUAL_STRING("v6.1-1055-gf0114250e20", parseVersionText("v6.1-1055-gf0114250e20").c_str());
}

TEST_CASE("Version: parseVersionText rejects things that are not a version", "[ota_core][version]")
{
    TEST_ASSERT_EQUAL_STRING("", parseVersionText("").c_str());
    TEST_ASSERT_EQUAL_STRING("", parseVersionText("\n1.0").c_str());                       // empty first line
    TEST_ASSERT_EQUAL_STRING("", parseVersionText("<html><body>Login</body></html>").c_str());   // captive portal
    TEST_ASSERT_EQUAL_STRING("", parseVersionText("404 Not Found").c_str());                // inner space
    TEST_ASSERT_EQUAL_STRING("", parseVersionText("1.0;rm").c_str());
    TEST_ASSERT_EQUAL_STRING("", parseVersionText(std::string(65, '1')).c_str());           // too long
    TEST_ASSERT_EQUAL_STRING(std::string(64, '1').c_str(), parseVersionText(std::string(64, '1')).c_str());
}

TEST_CASE("Version: every character outside the allowed set is rejected", "[ota_core][version]")
{
    const std::string allowedExtra = "._+~-";
    int rejected = 0;
    for (int c = 0; c < 256; ++c) {
        const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool allowed = alnum || allowedExtra.find(static_cast<char>(c)) != std::string::npos;
        if (c == '\r' || c == '\n') continue;                      // line ends cut the text, they are not part of it
        const std::string text = std::string("1.0") + static_cast<char>(c);
        const std::string got = parseVersionText(text);
        if (allowed) {
            TEST_ASSERT_EQUAL_STRING(text.c_str(), got.c_str());
        } else {
            if (c == ' ' || c == '\t') continue;                    // trailing blanks are trimmed, not rejected
            TEST_ASSERT_EQUAL_STRING("", got.c_str());
            ++rejected;
        }
    }
    TEST_ASSERT_TRUE(rejected > 150);
}

TEST_CASE("Version: needsUpdate", "[ota_core][version]")
{
    TEST_ASSERT_TRUE(needsUpdate("v1.0", "v1.1"));
    TEST_ASSERT_FALSE(needsUpdate("v1.0", "v1.0"));
    TEST_ASSERT_FALSE(needsUpdate("v1.0", ""));                 // an invalid remote version never triggers an update
    TEST_ASSERT_TRUE(needsUpdate("", "v1.0"));
}

TEST_CASE("Url: isHttpsUrl and normalizeBaseUrl", "[ota_core][url]")
{
    TEST_ASSERT_TRUE(isHttpsUrl("https://example.com/fw"));
    TEST_ASSERT_FALSE(isHttpsUrl("http://example.com/fw"));
    TEST_ASSERT_FALSE(isHttpsUrl(""));

    TEST_ASSERT_EQUAL_STRING("http://h/fw", normalizeBaseUrl("http://h/fw/").c_str());
    TEST_ASSERT_EQUAL_STRING("http://h/fw", normalizeBaseUrl("http://h/fw///").c_str());
    TEST_ASSERT_EQUAL_STRING("http://h", normalizeBaseUrl("http://h/").c_str());
    TEST_ASSERT_EQUAL_STRING("http://h/fw", normalizeBaseUrl("http://h/fw").c_str());
    TEST_ASSERT_EQUAL_STRING("http://", normalizeBaseUrl("http:///").c_str());              // never eats the scheme
}
