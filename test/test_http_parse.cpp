/**
 * @file    test_http_parse.cpp
 * @brief   HTTP 请求行解析函数 parseRequestLine 单元测试
 *
 * 测试从原始 HTTP 请求报文中提取方法、URL 和 HTTP 版本的能力。
 * 函数签名：
 *   bool parseRequestLine(const std::string& request,
 *                         std::string& method,
 *                         std::string& url,
 *                         std::string& version);
 */

#include "tiny_gtest.h"
#include "http.h"

// ============================================================
// parseRequestLine 基本功能测试
// ============================================================

// 测试：解析有效的 GET 请求行（仅请求行）
TEST(ParseRequestLineTest, ValidGetRequest_OnlyRequestLine) {
    std::string method, url, version;
    bool ok = parseRequestLine("GET /index.html HTTP/1.1\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "GET");
    EXPECT_EQ(url, "/index.html");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：解析有效的 GET 请求（带多余空白）
TEST(ParseRequestLineTest, ValidGetRequest_RootPath) {
    std::string method, url, version;
    bool ok = parseRequestLine("GET / HTTP/1.1\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "GET");
    EXPECT_EQ(url, "/");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：解析有效的 POST 请求行
TEST(ParseRequestLineTest, ValidPostRequest) {
    std::string method, url, version;
    bool ok = parseRequestLine("POST /api/data HTTP/1.1\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "POST");
    EXPECT_EQ(url, "/api/data");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：空字符串应返回 false
TEST(ParseRequestLineTest, EmptyRequest) {
    std::string method, url, version;
    bool ok = parseRequestLine("", method, url, version);

    EXPECT_FALSE(ok);
}

// 测试：缺少 HTTP 方法的请求行应返回 false
TEST(ParseRequestLineTest, MissingMethod) {
    std::string method, url, version;
    // 该字符串没有以方法开头，iss >> method 提取不到任何 token
    bool ok = parseRequestLine("/index.html HTTP/1.1\r\n", method, url, version);

    // iss >> method 得到 "/index.html", >> url 得到 "HTTP/1.1", >> version 为空
    // 因此 version.empty() → true → 返回 false
    EXPECT_FALSE(ok);
}

// 测试：缺少 URL 的请求行应返回 false
TEST(ParseRequestLineTest, MissingUrl) {
    std::string method, url, version;
    // 只有两个 token，version 为空
    bool ok = parseRequestLine("GET HTTP/1.1\r\n", method, url, version);

    EXPECT_FALSE(ok);
}

// 测试：没有 \r\n 结束符的请求行应返回 false
TEST(ParseRequestLineTest, NoCRLF) {
    std::string method, url, version;
    // 缺少 \r\n，find 返回 npos
    bool ok = parseRequestLine("GET / HTTP/1.1", method, url, version);

    EXPECT_FALSE(ok);
}

// 测试：只有 \n 没有 \r 也返回 false
TEST(ParseRequestLineTest, OnlyLF_NoCR) {
    std::string method, url, version;
    bool ok = parseRequestLine("GET / HTTP/1.1\n", method, url, version);

    EXPECT_FALSE(ok);
}

// 测试：带完整请求头的请求（多行），应只解析第一行
TEST(ParseRequestLineTest, RequestWithHeaders) {
    std::string request =
        "GET /index.html HTTP/1.1\r\n"
        "Host: localhost:8080\r\n"
        "User-Agent: Mozilla/5.0\r\n"
        "Accept: text/html\r\n"
        "\r\n";

    std::string method, url, version;
    bool ok = parseRequestLine(request, method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "GET");
    EXPECT_EQ(url, "/index.html");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：HEAD 请求解析正确
TEST(ParseRequestLineTest, HEADRequest) {
    std::string method, url, version;
    bool ok = parseRequestLine("HEAD /api/status HTTP/1.1\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "HEAD");
    EXPECT_EQ(url, "/api/status");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：PUT 请求解析正确
TEST(ParseRequestLineTest, PUTRequest) {
    std::string method, url, version;
    bool ok = parseRequestLine("PUT /files/upload HTTP/1.1\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "PUT");
    EXPECT_EQ(url, "/files/upload");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：DELETE 请求解析正确
TEST(ParseRequestLineTest, DELETERequest) {
    std::string method, url, version;
    bool ok = parseRequestLine("DELETE /api/item/123 HTTP/1.1\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "DELETE");
    EXPECT_EQ(url, "/api/item/123");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：带查询参数的 URL 被正确解析
TEST(ParseRequestLineTest, URLWithQueryString) {
    std::string method, url, version;
    bool ok = parseRequestLine("GET /search?q=hello&page=1 HTTP/1.1\r\n",
                               method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "GET");
    EXPECT_EQ(url, "/search?q=hello&page=1");
    EXPECT_EQ(version, "HTTP/1.1");
}

// 测试：HTTP/1.0 请求也正确解析（只检查非空，不限制版本号）
TEST(ParseRequestLineTest, HTTP10Version) {
    std::string method, url, version;
    bool ok = parseRequestLine("GET /oldpage.html HTTP/1.0\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "GET");
    EXPECT_EQ(url, "/oldpage.html");
    EXPECT_EQ(version, "HTTP/1.0");
}

// 测试：请求行中的 token 之间可以有多个空格
TEST(ParseRequestLineTest, ExtraSpacesBetweenTokens) {
    std::string method, url, version;
    // istringstream >> 会跳过连续空白
    bool ok = parseRequestLine("GET    /path    HTTP/1.1\r\n", method, url, version);

    EXPECT_TRUE(ok);
    EXPECT_EQ(method, "GET");
    EXPECT_EQ(url, "/path");
    EXPECT_EQ(version, "HTTP/1.1");
}
