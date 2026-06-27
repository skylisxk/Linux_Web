/**
 * @file    test_directory_listing.cpp
 * @brief   目录列表生成函数 generateDirectoryListing 单元测试
 *
 * 测试根据目录路径和 URL 生成 HTML 目录列表页面。
 * 函数签名：
 *   std::string generateDirectoryListing(const std::string& dir_path,
 *                                         const std::string& url);
 *
 * 使用 mkdtemp() 创建临时目录和测试文件。
 */

#include "tiny_gtest.h"
#include "http.h"

#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

// ============================================================
// 测试夹具：DirectoryListingTest
// 使用 mkdtemp 创建临时目录，在其中创建测试文件
// ============================================================
class DirectoryListingTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 创建临时目录模板
        std::string tmpl = "/tmp/test_dir_XXXXXX";
        char* dir_name = mkdtemp(&tmpl[0]);
        ASSERT_NE(dir_name, nullptr);
        test_dir = dir_name;

        // 创建测试用的文件和子目录
        createFile("readme.txt");
        createFile("index.html");
        createFile("style.css");
        createFile("a_file_without_ext");
        createDir("subdir");
        createDir("images");
    }

    void TearDown() override {
        // 删除测试文件和子目录
        removeFile("readme.txt");
        removeFile("index.html");
        removeFile("style.css");
        removeFile("a_file_without_ext");
        removeDir("subdir");
        removeDir("images");
        // 删除临时目录
        rmdir(test_dir.c_str());
    }

    // 辅助函数：在临时目录中创建文件
    void createFile(const std::string& name) {
        std::string path = test_dir + "/" + name;
        std::ofstream f(path);
        f;
        f.close();
    }

    // 辅助函数：在临时目录中创建子目录
    void createDir(const std::string& name) {
        std::string path = test_dir + "/" + name;
        mkdir(path.c_str(), 0755);
    }

    // 辅助函数：删除文件
    void removeFile(const std::string& name) {
        std::string path = test_dir + "/" + name;
        std::remove(path.c_str());
    }

    // 辅助函数：删除子目录
    void removeDir(const std::string& name) {
        std::string path = test_dir + "/" + name;
        rmdir(path.c_str());
    }

    std::string test_dir;
};

// ============================================================
// generateDirectoryListing 测试
// ============================================================

// 测试：生成的 HTML 包含基本结构
TEST_F(DirectoryListingTest, GeneratesHtml) {
    std::string html = generateDirectoryListing(test_dir, "/files/");

    // 检查 HTML 基本结构
    EXPECT_NE(html.find("<!DOCTYPE html>"), std::string::npos);
    EXPECT_NE(html.find("<html>"), std::string::npos);
    EXPECT_NE(html.find("<table>"), std::string::npos);
    EXPECT_NE(html.find("</table>"), std::string::npos);
    EXPECT_NE(html.find("</html>"), std::string::npos);
}

// 测试：标题中包含请求的 URL
TEST_F(DirectoryListingTest, TitleContainsUrl) {
    std::string html = generateDirectoryListing(test_dir, "/files/");

    EXPECT_NE(html.find("Index of /files/"), std::string::npos);
}

// 测试：目录列表不包含 "." 和 ".."
TEST_F(DirectoryListingTest, SkipsDotAndDotDot) {
    std::string html = generateDirectoryListing(test_dir, "/files/");

    // "." 和 ".." 不应出现在链接中
    // 注意：只是检查不出现 "." 不可靠（扩展名中有点），
    // 所以检查不应出现 `>..<` 这类 pattern
    EXPECT_EQ(html.find(">..<"), std::string::npos);
    // 也不应出现 `>.<` pattern（单独的 .）
    EXPECT_EQ(html.find("\">.</a>"), std::string::npos);
}

// 测试：目录条目以 "/" 结尾
TEST_F(DirectoryListingTest, DirectoriesHaveSlash) {
    std::string html = generateDirectoryListing(test_dir, "/files/");

    // 子目录 "subdir" 应显示为 "subdir/"
    EXPECT_NE(html.find("subdir/"), std::string::npos);
    // 子目录 "images" 应显示为 "images/"
    EXPECT_NE(html.find("images/"), std::string::npos);
}

// 测试：文件中包含常规文件条目
TEST_F(DirectoryListingTest, ContainsFileEntries) {
    std::string html = generateDirectoryListing(test_dir, "/files/");

    // 验证文件出现在列表中
    EXPECT_NE(html.find("readme.txt"), std::string::npos);
    EXPECT_NE(html.find("index.html"), std::string::npos);
    EXPECT_NE(html.find("style.css"), std::string::npos);
    EXPECT_NE(html.find("a_file_without_ext"), std::string::npos);
}

// 测试：URL 不以 "/" 结尾时自动补全
TEST_F(DirectoryListingTest, UrlWithoutTrailingSlash) {
    std::string html = generateDirectoryListing(test_dir, "/files");

    // 链接中的 URL 应以 "/" 结尾（因为 base_url 被补全了）
    EXPECT_NE(html.find("/files/readme.txt"), std::string::npos);
}

// 测试：不存在的目录返回空字符串
TEST_F(DirectoryListingTest, NonExistentDirectory) {
    std::string html = generateDirectoryListing("/tmp/nonexistent_dir_xyz", "/");

    EXPECT_TRUE(html.empty());
}

// 测试：空目录生成有效的 HTML 表格结构（无条目但结构完整）
TEST_F(DirectoryListingTest, EmptyDirectory) {
    // 创建临时空目录
    std::string tmpl = "/tmp/test_empty_dir_XXXXXX";
    char* dir_name = mkdtemp(&tmpl[0]);
    ASSERT_NE(dir_name, nullptr);

    std::string empty_dir = dir_name;

    std::string html = generateDirectoryListing(empty_dir, "/empty/");

    // 表格标签应该存在
    EXPECT_NE(html.find("<table>"), std::string::npos);
    EXPECT_NE(html.find("</table>"), std::string::npos);

    // 清理
    rmdir(empty_dir.c_str());
}
