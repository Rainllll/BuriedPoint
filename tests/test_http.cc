#include <stdexcept>

#include "gtest/gtest.h"
#include "src/report/http_report.h"

using buried::HttpResponse;
using buried::HttpTarget;

TEST(BuriedHttpTest, Endpoint) {
  const auto http = HttpTarget::Parse("localhost", "5678", "buried");
  EXPECT_EQ(http.path, "/buried");
  EXPECT_EQ(http.port, 5678);
  EXPECT_FALSE(http.secure);
  const auto https = HttpTarget::Parse("https://example.org", "443", "//events?v=1");
  EXPECT_EQ(https.host, "example.org");
  EXPECT_EQ(https.path, "/events?v=1");
  EXPECT_TRUE(https.secure);
  EXPECT_EQ(HttpTarget::Parse("127.0.0.1", "1", "").path, "/");
  for (auto port : {"", "-1", "0", "65536", "8080x"}) {
    EXPECT_THROW(HttpTarget::Parse("localhost", port, "/"), std::invalid_argument);
  }
  for (auto host : {"", "data@host", "ftp://host", "host/path", "host:80", "host\n"}) {
    EXPECT_THROW(HttpTarget::Parse(host, "80", "/"), std::invalid_argument);
  }
  EXPECT_THROW(HttpTarget::Parse("host", "80", "data\r\nx"), std::invalid_argument);
}

TEST(BuriedHttpTest, RequirePositiveAcknowledgment) {
  HttpResponse response{200, R"({"code":0,"message":"ok"})"};
  EXPECT_TRUE(response.Acknowledged());
  response.status = 503;
  EXPECT_FALSE(response.Acknowledged());
  response.status = 200;
  for (auto text : {"", "{}", "not-json", "null", R"({"code":1})", R"({"code":"0"})", R"({"code":false})",
                    R"({"code":0.0})"}) {
    response.body = text;
    EXPECT_FALSE(response.Acknowledged()) << text;
  }
  response.body = R"({"code":0})" + std::string(HttpResponse::kMaxBytes, ' ');
  EXPECT_FALSE(response.Acknowledged());
  response.body = R"({"code":0})" + std::string(1, '\0') + "invalid";
  EXPECT_FALSE(response.Acknowledged());
}
