/**
 * @file    test_mime.cpp
 * @brief   MIME 类型检测函数 getMimeType 单元测试
 *
 * 测试根据文件扩展名返回正确的 Content-Type 字符串。
 * 函数签名：
 *   std::string getMimeType(const std::string& file_path);
 */

#include "tiny_gtest.h"
#include "http.h"

// ============================================================
// getMimeType 测试 — 已知扩展名
// ============================================================

// 测试：HTML 文件返回 text/html
TEST(GetMimeTypeTest, HtmlFile) {
    EXPECT_EQ(getMimeType("index.html"), "text/html");
    EXPECT_EQ(getMimeType("page.htm"), "text/html");
}

// 测试：CSS 文件返回 text/css
TEST(GetMimeTypeTest, CssFile) {
    EXPECT_EQ(getMimeType("style.css"), "text/css");
}

// 测试：JavaScript 文件返回 application/javascript
TEST(GetMimeTypeTest, JavaScriptFile) {
    EXPECT_EQ(getMimeType("script.js"), "application/javascript");
}

// 测试：JPEG 图片返回 image/jpeg（包括 .jpg 和 .jpeg）
TEST(GetMimeTypeTest, JpegFile) {
    EXPECT_EQ(getMimeType("photo.jpg"), "image/jpeg");
    EXPECT_EQ(getMimeType("photo.jpeg"), "image/jpeg");
}

// 测试：PNG 图片返回 image/png
TEST(GetMimeTypeTest, PngFile) {
    EXPECT_EQ(getMimeType("icon.png"), "image/png");
}

// 测试：GIF 图片返回 image/gif
TEST(GetMimeTypeTest, GifFile) {
    EXPECT_EQ(getMimeType("animation.gif"), "image/gif");
}

// 测试：纯文本文件返回 text/plain
TEST(GetMimeTypeTest, TxtFile) {
    EXPECT_EQ(getMimeType("readme.txt"), "text/plain");
}

// 测试：ICO 图标文件返回 image/x-icon
TEST(GetMimeTypeTest, IcoFile) {
    EXPECT_EQ(getMimeType("favicon.ico"), "image/x-icon");
}

// ============================================================
// getMimeType 测试 — 未知 / 无扩展名
// ============================================================

// 测试：未知扩展名返回 application/octet-stream
TEST(GetMimeTypeTest, UnknownExtension) {
    EXPECT_EQ(getMimeType("data.xyz"), "application/octet-stream");
    EXPECT_EQ(getMimeType("archive.bin"), "application/octet-stream");
}

// 测试：无扩展名的文件返回 application/octet-stream
TEST(GetMimeTypeTest, NoExtension) {
    EXPECT_EQ(getMimeType("Makefile"), "application/octet-stream");
    EXPECT_EQ(getMimeType("README"), "application/octet-stream");
}

// ============================================================
// getMimeType 测试 — 带路径
// ============================================================

// 测试：带完整路径的文件名也能正确检测扩展名
TEST(GetMimeTypeTest, FullPath) {
    EXPECT_EQ(getMimeType("/var/www/html/index.html"), "text/html");
    EXPECT_EQ(getMimeType("/usr/share/images/logo.png"), "image/png");
    EXPECT_EQ(getMimeType("./resources/css/style.css"), "text/css");
}

// 测试：路径中的点（目录名含点）不影响扩展名检测（rfind 取最后一个点）
TEST(GetMimeTypeTest, PathWithDotInDirectory) {
    // 最后一个点是 .html 的，应返回 text/html
    EXPECT_EQ(getMimeType("/var/www.v1/index.html"), "text/html");
}

// 测试：隐藏文件（以点开头但没有扩展名）
TEST(GetMimeTypeTest, HiddenFileWithoutExtension) {
    // .gitignore 的最后一部分是 .gitignore，rfind 找到第一个字符就是 '.' 位于 pos=0
    // 此时 suffix = ".gitignore"，不在 mime_types 中 → application/octet-stream
    EXPECT_EQ(getMimeType(".gitignore"), "application/octet-stream");
}

// 测试：隐藏文件但有扩展名
TEST(GetMimeTypeTest, HiddenFileWithExtension) {
    // .htaccess 找不到在 mime_types 中 → application/octet-stream
    EXPECT_EQ(getMimeType(".htaccess"), "application/octet-stream");
}
