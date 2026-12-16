// WebRoutes' site policy (#70): every request passes its site's admit(), and every POST needs
// the pages' header, before a handler runs.
#include <FakeClock.h>
#include <FakeHttpServer.h>
#include <FakeLogSink.h>
#include <FakeWifiDriver.h>
#include <core/WebRoutes.h>
#include <unity.h>

#include <string>
#include <vector>

using espmgr::FakeClock;
using espmgr::FakeHttpServer;
using espmgr::FakeLogSink;
using espmgr::FakeWifiDriver;
using espmgr::HttpMethod;
using espmgr::HttpRequest;
using espmgr::Ipv4Address;
using espmgr::Logger;
using espmgr::LogLevel;
using espmgr::WebRoutes;
using Site = espmgr::WebRoutes::Site;

namespace
{

const HttpRequest::Fields kFromPage = {{"X-Requested-With", "EspManager"}};
const Ipv4Address kStationIp{192, 168, 1, 50};

struct Routes
{
    FakeWifiDriver wifi;
    FakeHttpServer http;
    FakeClock clock;
    FakeLogSink sink;
    Logger log{sink, clock};
    WebRoutes routes{wifi, http, log};
    std::vector<std::string> ran;
    int admitted[2] = {0, 0};
    bool loggedIn = true;

    Routes()
    {
        log.setLevel(LogLevel::Verbose);
        wifi.startAccessPoint("esp-123456", "", 1);
        routes.setPolicy(Site::Portal, {[this](const HttpRequest&)
                                        {
                                            ++admitted[0];
                                            return true;
                                        },
                                        "Use the setup page."});
        routes.setPolicy(Site::Management, {[this](const HttpRequest&)
                                            {
                                                ++admitted[1];
                                                if (!loggedIn)
                                                {
                                                    http.send(401, "text/plain", "Log in");
                                                }
                                                return loggedIn;
                                            },
                                            "Use the management page."});
        for (Site site : {Site::Portal, Site::Management})
        {
            const std::string name = site == Site::Portal ? "portal " : "management ";
            routes.on(site, HttpMethod::Get, "/api/thing",
                      [this, name](const HttpRequest&)
                      {
                          ran.push_back(name + "GET");
                          http.send(200, "text/plain", "ok");
                      });
            routes.on(site, HttpMethod::Post, "/api/thing",
                      [this, name](const HttpRequest&)
                      {
                          ran.push_back(name + "POST");
                          http.send(200, "text/plain", "ok");
                      });
            routes.setActive(site, true);
        }
        routes.onNotFound(Site::Portal,
                          [this](const HttpRequest&)
                          {
                              ran.push_back("portal not found");
                              http.send(302, "text/plain", "");
                          });
    }

    FakeHttpServer::Response portal(HttpMethod method, const std::string& path,
                                    HttpRequest::Fields headers = {})
    {
        http.localIp = wifi.apIp;
        return http.request(method, path, {}, std::move(headers));
    }

    FakeHttpServer::Response management(HttpMethod method, const std::string& path,
                                        HttpRequest::Fields headers = {})
    {
        http.localIp = kStationIp;
        return http.request(method, path, {}, std::move(headers));
    }
};

void test_a_read_passes_the_sites_policy_and_needs_no_header()
{
    Routes r;
    TEST_ASSERT_EQUAL_INT(200, r.portal(HttpMethod::Get, "/api/thing").status);
    TEST_ASSERT_EQUAL_INT(200, r.management(HttpMethod::Get, "/api/thing").status);
    TEST_ASSERT_EQUAL_INT(1, r.admitted[0]);
    TEST_ASSERT_EQUAL_INT(1, r.admitted[1]);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(r.ran.size()));
}

void test_a_change_without_the_header_is_refused_in_each_sites_words()
{
    Routes r;
    FakeHttpServer::Response response = r.portal(HttpMethod::Post, "/api/thing");
    TEST_ASSERT_EQUAL_INT(403, response.status);
    TEST_ASSERT_EQUAL_STRING("Use the setup page.", response.body.c_str());
    response = r.management(HttpMethod::Post, "/api/thing");
    TEST_ASSERT_EQUAL_INT(403, response.status);
    TEST_ASSERT_EQUAL_STRING("Use the management page.", response.body.c_str());
    response = r.management(HttpMethod::Post, "/api/thing", {{"X-Requested-With", "Other"}});
    TEST_ASSERT_EQUAL_INT(403, response.status);
    TEST_ASSERT_TRUE(r.ran.empty());
    TEST_ASSERT_TRUE(r.sink.contains("refused POST /api/thing without X-Requested-With"));
}

void test_a_change_with_the_header_runs()
{
    Routes r;
    TEST_ASSERT_EQUAL_INT(200, r.portal(HttpMethod::Post, "/api/thing", kFromPage).status);
    TEST_ASSERT_EQUAL_INT(200, r.management(HttpMethod::Post, "/api/thing", kFromPage).status);
    TEST_ASSERT_EQUAL_STRING("portal POST", r.ran.at(0).c_str());
    TEST_ASSERT_EQUAL_STRING("management POST", r.ran.at(1).c_str());
}

// The password comes first: a request without it learns nothing about the header.
void test_the_policy_answers_before_the_header_is_checked()
{
    Routes r;
    r.loggedIn = false;
    TEST_ASSERT_EQUAL_INT(401, r.management(HttpMethod::Post, "/api/thing").status);
    TEST_ASSERT_EQUAL_INT(401, r.management(HttpMethod::Get, "/api/thing").status);
    TEST_ASSERT_TRUE(r.ran.empty());
}

// The portal counts every request as activity, a refused one too.
void test_a_refused_change_still_passed_admit()
{
    Routes r;
    r.portal(HttpMethod::Post, "/api/thing");
    TEST_ASSERT_EQUAL_INT(1, r.admitted[0]);
}

void test_the_not_found_handler_passes_the_policy_too()
{
    Routes r;
    TEST_ASSERT_EQUAL_INT(302, r.portal(HttpMethod::Get, "/generate_204").status);
    TEST_ASSERT_EQUAL_INT(1, r.admitted[0]);
    TEST_ASSERT_EQUAL_INT(403, r.portal(HttpMethod::Post, "/somewhere").status);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(r.ran.size()));
    // A site without one answers 404 without asking for the password.
    r.loggedIn = false;
    TEST_ASSERT_EQUAL_INT(404, r.management(HttpMethod::Get, "/nothing").status);
    TEST_ASSERT_EQUAL_INT(0, r.admitted[1]);
}

void test_routes_registered_after_the_server_started_work()
{
    Routes r;
    r.routes.on(Site::Management, HttpMethod::Get, "/api/late",
                [&r](const HttpRequest&) { r.http.send(200, "text/plain", "late"); });
    TEST_ASSERT_EQUAL_STRING("late", r.management(HttpMethod::Get, "/api/late").body.c_str());
}

}  // namespace

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_a_read_passes_the_sites_policy_and_needs_no_header);
    RUN_TEST(test_a_change_without_the_header_is_refused_in_each_sites_words);
    RUN_TEST(test_a_change_with_the_header_runs);
    RUN_TEST(test_the_policy_answers_before_the_header_is_checked);
    RUN_TEST(test_a_refused_change_still_passed_admit);
    RUN_TEST(test_the_not_found_handler_passes_the_policy_too);
    RUN_TEST(test_routes_registered_after_the_server_started_work);
    return UNITY_END();
}
