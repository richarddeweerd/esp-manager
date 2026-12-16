// The upload port's rules (#71, ADR 0010), without sockets: what the ESP32 driver does with each
// connection is decided by UploadRequest.
#include <core/UploadRequest.h>
#include <unity.h>

#include <string>

using espmgr::Ipv4Address;
using espmgr::UpdateErrorCode;
using espmgr::UploadRequest;
using Decision = espmgr::UploadRequest::Decision;

namespace
{

const std::string kToken = "0123456789abcdef0123456789abcdef";
const Ipv4Address kClient{192, 168, 1, 20};
constexpr size_t kSize = 123456;

std::string post(const std::string& extraHeaders = "", const std::string& token = kToken,
                 const std::string& length = std::to_string(kSize))
{
    return "POST /upload?token=" + token + " HTTP/1.1\r\nHost: 192.168.1.50:8080\r\n" +
           "Content-Type: application/octet-stream\r\nContent-Length: " + length + "\r\n" +
           extraHeaders + "\r\n";
}

Decision decide(const std::string& received)
{
    UploadRequest request(kToken, kSize, kClient);
    return request.decide(received);
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

void test_only_the_client_that_asked_for_the_token_is_served()
{
    UploadRequest request(kToken, kSize, kClient);
    TEST_ASSERT_TRUE(request.fromClient(kClient));
    TEST_ASSERT_FALSE(request.fromClient(Ipv4Address(192, 168, 1, 21)));
}

void test_the_upload_is_accepted_with_the_body_that_came_with_the_head()
{
    UploadRequest request(kToken, kSize, kClient);
    const std::string head = post();
    TEST_ASSERT_EQUAL(Decision::Accept, request.decide(head + "\xE9\x01\x02"));
    TEST_ASSERT_EQUAL_size_t(head.size(), request.bodyStart());
    TEST_ASSERT_FALSE(request.expectsContinue());
}

void test_a_head_arriving_in_pieces_waits_for_the_blank_line()
{
    UploadRequest request(kToken, kSize, kClient);
    const std::string head = post();
    TEST_ASSERT_EQUAL(Decision::Incomplete, request.decide(""));
    TEST_ASSERT_EQUAL(Decision::Incomplete, request.decide(head.substr(0, 20)));
    TEST_ASSERT_EQUAL(Decision::Incomplete, request.decide(head.substr(0, head.size() - 1)));
    TEST_ASSERT_EQUAL(Decision::Accept, request.decide(head));
}

void test_a_head_longer_than_2_kb_is_ignored()
{
    const std::string padding = "X-Padding: " + std::string(UploadRequest::kMaxHead, 'a') + "\r\n";
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post(padding)));
    // Nothing that ends the head within the limit: no point reading on.
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(std::string(UploadRequest::kMaxHead, 'a')));
}

void test_a_wrong_or_missing_token_or_path_is_ignored()
{
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("", "0123456789abcdef0123456789abcdee")));
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("", kToken.substr(0, 31))));
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("", kToken + "0")));
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("", "")));
    std::string other = post();
    other.replace(other.find("/upload"), 7, "/uploads");
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(other));
    // Without a token there is nothing to match, an empty one included.
    const std::string none;
    UploadRequest request(none, kSize, kClient);
    TEST_ASSERT_EQUAL(Decision::Ignore, request.decide(post("", "")));
}

void test_only_an_http_1_post_with_the_exact_length_is_the_upload()
{
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("", kToken, std::to_string(kSize + 1))));
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("", kToken, std::to_string(kSize) + "x")));
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("", kToken, "")));
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(post("Transfer-Encoding: chunked\r\n")));
    std::string get = post();
    get.replace(0, 4, "GET");
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(get));
    std::string http2 = post();
    http2.replace(http2.find("HTTP/1.1"), 8, "HTTP/2.0");
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(http2));
    TEST_ASSERT_EQUAL(Decision::Ignore, decide("garbage\r\n\r\n"));
}

void test_expect_100_continue_is_honoured()
{
    UploadRequest request(kToken, kSize, kClient);
    TEST_ASSERT_EQUAL(Decision::Accept, request.decide(post("expect: 100-Continue\r\n")));
    TEST_ASSERT_TRUE(request.expectsContinue());
    TEST_ASSERT_EQUAL_STRING("HTTP/1.1 100 Continue\r\n\r\n", UploadRequest::continueReply());
}

// The page's preflight is answered; a new connection with the POST is then still accepted.
void test_a_preflight_is_answered_and_leaves_the_token_valid()
{
    UploadRequest preflight(kToken, kSize, kClient);
    const std::string options = "OPTIONS /upload?token=" + kToken +
                                " HTTP/1.1\r\nOrigin: http://esp-123456.local\r\n"
                                "Access-Control-Request-Method: POST\r\n\r\n";
    TEST_ASSERT_EQUAL(Decision::Preflight, preflight.decide(options));
    const std::string reply = preflight.preflightReply();
    TEST_ASSERT_TRUE(contains(reply, "HTTP/1.1 204 No Content\r\n"));
    TEST_ASSERT_TRUE(contains(reply, "Access-Control-Allow-Origin: http://esp-123456.local\r\n"));
    TEST_ASSERT_TRUE(contains(reply, "Access-Control-Allow-Methods: POST\r\n"));
    TEST_ASSERT_EQUAL(Decision::Accept, decide(post()));
    // A preflight with a wrong token gets no answer either.
    std::string wrong = options;
    wrong.replace(wrong.find(kToken), 1, "f");
    TEST_ASSERT_EQUAL(Decision::Ignore, decide(wrong));
}

// Only the Management Interface's page (port 80, plain http) may read the answers.
void test_cors_is_allowed_only_for_an_http_origin_without_a_port()
{
    const auto allowed = [](const std::string& origin)
    {
        UploadRequest request(kToken, kSize, kClient);
        TEST_ASSERT_EQUAL(Decision::Accept, request.decide(post("Origin: " + origin + "\r\n")));
        return contains(request.finalReply(UpdateErrorCode::None), "Access-Control-Allow-Origin");
    };
    TEST_ASSERT_TRUE(allowed("http://192.168.1.50"));
    TEST_ASSERT_TRUE(allowed("http://esp-123456.local"));
    TEST_ASSERT_FALSE(allowed("http://192.168.1.50:8080"));
    TEST_ASSERT_FALSE(allowed("https://192.168.1.50"));
    TEST_ASSERT_FALSE(allowed("http://evil.example/path"));
    TEST_ASSERT_FALSE(allowed("http://"));
    TEST_ASSERT_FALSE(allowed("null"));
    TEST_ASSERT_FALSE(allowed("http://" + std::string(200, 'a')));
}

void test_the_final_reply_says_whether_the_image_was_written()
{
    UploadRequest request(kToken, kSize, kClient);
    request.decide(post("Origin: http://192.168.1.50\r\n"));
    const std::string ok = request.finalReply(UpdateErrorCode::None);
    TEST_ASSERT_EQUAL(0, ok.rfind("HTTP/1.1 200 OK\r\n", 0));
    TEST_ASSERT_TRUE(
        contains(ok, "Access-Control-Allow-Origin: http://192.168.1.50\r\nVary: Origin"));
    TEST_ASSERT_TRUE(contains(ok, "Content-Length: 11\r\nConnection: close\r\n\r\n{\"ok\":true}"));
    const std::string failed = request.finalReply(UpdateErrorCode::HashMismatch);
    TEST_ASSERT_EQUAL(0, failed.rfind("HTTP/1.1 500 Internal Server Error\r\n", 0));
    TEST_ASSERT_TRUE(contains(failed, "{\"error\":\"hash-mismatch\"}"));
}

}  // namespace

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_only_the_client_that_asked_for_the_token_is_served);
    RUN_TEST(test_the_upload_is_accepted_with_the_body_that_came_with_the_head);
    RUN_TEST(test_a_head_arriving_in_pieces_waits_for_the_blank_line);
    RUN_TEST(test_a_head_longer_than_2_kb_is_ignored);
    RUN_TEST(test_a_wrong_or_missing_token_or_path_is_ignored);
    RUN_TEST(test_only_an_http_1_post_with_the_exact_length_is_the_upload);
    RUN_TEST(test_expect_100_continue_is_honoured);
    RUN_TEST(test_a_preflight_is_answered_and_leaves_the_token_valid);
    RUN_TEST(test_cors_is_allowed_only_for_an_http_origin_without_a_port);
    RUN_TEST(test_the_final_reply_says_whether_the_image_was_written);
    return UNITY_END();
}
