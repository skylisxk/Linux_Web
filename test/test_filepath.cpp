/**
 * @file    test_filepath.cpp
 * @brief   文件路径映射函数 getFilePath 单元测试
 *
 * 测试 URL 到文件系统路径的安全映射，包括路径穿越攻击防护。
 * 函数签名：
 *   bool getFilePath(const std::string& url, std::string& file_path);
 *
 * 注意：该函数依赖外部变量 WEB_ROOT（定义在 utils.cpp 中）。
 */

#include "tiny_gtest.h"
#include "http.h"
#include "utils.h"   // WEB_ROOT  extern 声明在此

// ============================================================
// 测试夹具：FilePathTest
// 每个测试前重置 WEB_ROOT 到已知值
// ============================================================
class FilePathTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 保存原始值并设置为测试用根路径
        original_web_root = WEB_ROOT;
        WEB_ROOT = "/var/www";
    }

    void TearDown() override {
        // 恢复原始值
        WEB_ROOT = original_web_root;
    }

    std::string original_web_root;
};

// ============================================================
// getFilePath 测试 — 正常路径映射
// ============================================================

// 测试：根 URL "/" 映射到 WEB_ROOT + "/index.html"
TEST_F(FilePathTest, RootUrl) {
    std::string file_path;
    bool ok = getFilePath("/", file_path);

    EXPECT_TRUE(ok);
    EXPECT_EQ(file_path, "/var/www/index.html");
}

// 测试：简单路径映射
TEST_F(FilePathTest, SimplePath) {
    std::string file_path;
    bool ok = getFilePath("/test.txt", file_path);

    EXPECT_TRUE(ok);
    EXPECT_EQ(file_path, "/var/www/test.txt");
}

// 测试：嵌套路径映射
TEST_F(FilePathTest, NestedPath) {
    std::string file_path;
    bool ok = getFilePath("/css/style.css", file_path);

    EXPECT_TRUE(ok);
    EXPECT_EQ(file_path, "/var/www/css/style.css");
}

// 测试：深层嵌套路径
TEST_F(FilePathTest, DeeplyNestedPath) {
    std::string file_path;
    bool ok = getFilePath("/a/b/c/d/file.html", file_path);

    EXPECT_TRUE(ok);
    EXPECT_EQ(file_path, "/var/www/a/b/c/d/file.html");
}

// ============================================================
// getFilePath 测试 — 路径穿越攻击防护
// ============================================================

// 测试：包含 ".." 的路径穿越攻击被阻止
TEST_F(FilePathTest, PathTraversalPrevention) {
    std::string file_path;
    bool ok = getFilePath("/../etc/passwd", file_path);

    // 应返回 false 阻止访问
    EXPECT_FALSE(ok);
}

// 测试：复杂的路径穿越攻击被阻止
TEST_F(FilePathTest, ComplexTraversal) {
    std::string file_path;
    bool ok = getFilePath("/foo/../../secret", file_path);

    EXPECT_FALSE(ok);
}

// 测试：深层路径穿越攻击
TEST_F(FilePathTest, DeepTraversal) {
    std::string file_path;
    bool ok = getFilePath("/a/b/c/../../../etc/shadow", file_path);

    EXPECT_FALSE(ok);
}

// 测试：URL 编码的路径穿越（".." 作为子串）也应被阻止
// 注：当前实现只是简单检查 ".." 子串，不是语义化路径解析
TEST_F(FilePathTest, DotsInFilename_ContainingDotDot) {
    std::string file_path;
    // 文件名包含 ".." 作为子串也会被拒绝（简单子串匹配）
    bool ok = getFilePath("/folder/some..file.txt", file_path);

    // 当前实现用 find("..") 检测，因此任何包含 ".." 的路径都被拒绝
    EXPECT_FALSE(ok);
}

// 测试：仅有一个点的路径不受影响
TEST_F(FilePathTest, SingleDotInPath) {
    std::string file_path;
    bool ok = getFilePath("/file.name.txt", file_path);

    EXPECT_TRUE(ok);
    EXPECT_EQ(file_path, "/var/www/file.name.txt");
}

// ============================================================
// getFilePath 测试 — 边界情况
// ============================================================

// 测试：带有查询参数的 URL（仅路径部分会被处理）
// 注：当前 getFilePath 不处理查询参数，会原样映射
TEST_F(FilePathTest, URLWithQueryString) {
    std::string file_path;
    bool ok = getFilePath("/search?q=test", file_path);

    // 当前实现不会去除查询参数，直接拼接
    EXPECT_TRUE(ok);
    EXPECT_EQ(file_path, "/var/www/search?q=test");
}

// 测试：仅有一个斜杠的路径
TEST_F(FilePathTest, SingleSlashPath) {
    std::string file_path;
    bool ok = getFilePath("/a", file_path);

    EXPECT_TRUE(ok);
    EXPECT_EQ(file_path, "/var/www/a");
}
