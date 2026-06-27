/**
 * @file    test_config.cpp
 * @brief   Config 类单元测试
 *
 * 测试 INI 风格配置文件解析器 Config 的各个功能：
 *   - trimSpace 空白去除（通过预处理器技巧访问 private static 方法）
 *   - loadFile 加载各种格式的配置文件
 *   - getString / getInt 查询接口
 *
 * 特别验证了 config.cpp 中已修复的 Bug（file.close 曾经在
 * while 循环内部，导致只读第一行）；LoadFile_MultipleKeyValues
 * 是该回归测试用例。
 */

#include "tiny_gtest.h"

// 通过预处理器技巧访问 Config 的 private 成员以便测试 trimSpace
#define private public
#include "config.h"
#undef private

#include <fstream>
#include <cstdio>
#include <cstdlib>

// ============================================================
// 测试夹具：ConfigTest
// 负责创建临时配置文件、写入内容、加载并清理
// ============================================================
class ConfigTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 使用随机数生成唯一的临时文件名，避免并行测试冲突
        test_file = "/tmp/test_config_" + std::to_string(std::rand()) + ".ini";
    }

    void TearDown() override {
        // 删除临时文件
        std::remove(test_file.c_str());
    }

    // 辅助函数：将给定内容写入临时配置文件
    void writeConfig(const std::string& content) {
        std::ofstream f(test_file);
        f << content;
        f.close();
    }

    std::string test_file;
};

// ============================================================
// trimSpace 测试 — 去除前后空白字符
// ============================================================

// 测试：去除字符串前后的空格和制表符
TEST_F(ConfigTest, TrimSpaces_BasicWhitespace) {
    EXPECT_EQ(Config::trimSpace("  hello  "), "hello");
    EXPECT_EQ(Config::trimSpace("\t tab \t"), "tab");
    EXPECT_EQ(Config::trimSpace("no_space"), "no_space");
}

// 测试：去除前后的换行符和回车符
TEST_F(ConfigTest, TrimSpaces_NewlinesAndReturns) {
    EXPECT_EQ(Config::trimSpace("\nvalue\r\n"), "value");
}

// 测试：全空白字符串应返回空串
TEST_F(ConfigTest, TrimSpaces_AllWhitespace) {
    EXPECT_EQ(Config::trimSpace("   \t  "), "");
    EXPECT_EQ(Config::trimSpace(""), "");
}

// 测试：混合多种空白字符
TEST_F(ConfigTest, TrimSpaces_MixedWhitespace) {
    EXPECT_EQ(Config::trimSpace(" \t\n hello world \r\n\t "), "hello world");
}

// ============================================================
// loadFile 测试 — 文件加载
// ============================================================

// 测试：加载不存在的文件应返回 false
TEST_F(ConfigTest, LoadFile_FileNotFound) {
    Config config;
    bool result = config.loadFile("/tmp/nonexistent_config_99999.ini");
    EXPECT_FALSE(result);
}

// 测试：解析单个键值对
TEST_F(ConfigTest, LoadFile_SingleKeyValue) {
    writeConfig("port=8080\n");
    Config config;
    EXPECT_TRUE(config.loadFile(test_file));
    EXPECT_EQ(config.getString("port"), "8080");
    EXPECT_EQ(config.getInt("port"), 8080);
}

// 测试：解析多行键值对
// 【关键回归测试】config.cpp 曾有一个 Bug：file.close() 和 return true
// 放在了 while 循环内部，导致只读取第一行就返回。此用例验证修复后的行为。
TEST_F(ConfigTest, LoadFile_MultipleKeyValues) {
    writeConfig(
        "port=8080\n"
        "threads=4\n"
        "web_root=./resources\n"
        "timeout=10\n"
    );
    Config config;
    EXPECT_TRUE(config.loadFile(test_file));

    // 验证所有键都被正确解析
    EXPECT_EQ(config.getString("port"), "8080");
    EXPECT_EQ(config.getString("threads"), "4");
    EXPECT_EQ(config.getString("web_root"), "./resources");
    EXPECT_EQ(config.getString("timeout"), "10");

    // 验证整数类型解析
    EXPECT_EQ(config.getInt("port"), 8080);
    EXPECT_EQ(config.getInt("threads"), 4);
    EXPECT_EQ(config.getInt("timeout"), 10);
}

// 测试：跳过以 # 开头的注释行
TEST_F(ConfigTest, LoadFile_SkipsComments) {
    writeConfig(
        "# 这是注释\n"
        "port=8080\n"
        "# 另一行注释\n"
        "threads=4\n"
    );
    Config config;
    EXPECT_TRUE(config.loadFile(test_file));

    // 注释行不应出现在配置中
    EXPECT_EQ(config.getString("# 这是注释"), "");
    EXPECT_EQ(config.getString("port"), "8080");
    EXPECT_EQ(config.getString("threads"), "4");
}

// 测试：跳过以 ; 开头的注释行（INI 风格）
TEST_F(ConfigTest, LoadFile_SkipsSemicolonComments) {
    writeConfig(
        "; 分号注释\n"
        "host=localhost\n"
        "; 另一条注释\n"
        "port=9090\n"
    );
    Config config;
    EXPECT_TRUE(config.loadFile(test_file));

    EXPECT_EQ(config.getString("host"), "localhost");
    EXPECT_EQ(config.getString("port"), "9090");
}

// 测试：跳过空行
TEST_F(ConfigTest, LoadFile_SkipsEmptyLines) {
    writeConfig(
        "\n"
        "key1=value1\n"
        "\n\n"
        "key2=value2\n"
        "\n"
    );
    Config config;
    EXPECT_TRUE(config.loadFile(test_file));

    EXPECT_EQ(config.getString("key1"), "value1");
    EXPECT_EQ(config.getString("key2"), "value2");
}

// 测试：缺少等号的行被跳过（不会导致崩溃）
TEST_F(ConfigTest, LoadFile_MissingEqualsSign) {
    writeConfig(
        "valid_key=valid_value\n"
        "this_line_has_no_equals\n"
        "another_valid=42\n"
    );
    Config config;
    // 加载应当成功（跳过格式错误行）
    EXPECT_TRUE(config.loadFile(test_file));

    EXPECT_EQ(config.getString("valid_key"), "valid_value");
    EXPECT_EQ(config.getString("another_valid"), "42");
    // 格式错误行不应成为配置项
    EXPECT_EQ(config.getString("this_line_has_no_equals"), "");
}

// 测试：键或值为空时，去除空白后 key 为空则跳过
TEST_F(ConfigTest, LoadFile_KeyWithWhitespaceAroundEquals) {
    writeConfig("  key_with_spaces  =  value_with_spaces  \n");
    Config config;
    EXPECT_TRUE(config.loadFile(test_file));

    EXPECT_EQ(config.getString("key_with_spaces"), "value_with_spaces");
}

// ============================================================
// getString 测试 — 字符串查询
// ============================================================

// 测试：查询已存在的键返回对应值
TEST_F(ConfigTest, GetString_ExistingKey) {
    writeConfig("name=mywebserver\n");
    Config config;
    config.loadFile(test_file);

    EXPECT_EQ(config.getString("name"), "mywebserver");
}

// 测试：查询不存在的键返回默认值
TEST_F(ConfigTest, GetString_MissingKey) {
    writeConfig("port=8080\n");
    Config config;
    config.loadFile(test_file);

    EXPECT_EQ(config.getString("nonexistent"), "");
    EXPECT_EQ(config.getString("nonexistent", "default_value"), "default_value");
}

// ============================================================
// getInt 测试 — 整数查询
// ============================================================

// 测试：解析有效的整数值
TEST_F(ConfigTest, GetInt_ValidNumber) {
    writeConfig("port=8080\nthreads=8\n");
    Config config;
    config.loadFile(test_file);

    EXPECT_EQ(config.getInt("port"), 8080);
    EXPECT_EQ(config.getInt("threads"), 8);
}

// 测试：查询不存在的键返回默认值
TEST_F(ConfigTest, GetInt_MissingKey) {
    writeConfig("port=8080\n");
    Config config;
    config.loadFile(test_file);

    EXPECT_EQ(config.getInt("nonexistent"), 0);
    EXPECT_EQ(config.getInt("nonexistent", 42), 42);
}

// 测试：空值（无等号右侧内容）→ getInt 返回默认值
TEST_F(ConfigTest, GetInt_EmptyValue) {
    writeConfig("empty=\nvalid=100\n");
    Config config;
    config.loadFile(test_file);

    // 空字符串作为值时，getInt 返回默认值
    EXPECT_EQ(config.getInt("empty", -1), -1);
    EXPECT_EQ(config.getInt("valid"), 100);
}

// ============================================================
// 综合测试
// ============================================================

// 测试：模拟完整的 config.ini 加载场景
TEST_F(ConfigTest, LoadFile_RealWorldConfig) {
    writeConfig(
        "# 服务器配置\n"
        "port=8080\n"
        "threads=8\n"
        "; 监听队列长度\n"
        "poll_queueLength=20\n"
        "\n"
        "web_root=./resources\n"
        "timeout=15\n"
    );
    Config config;
    EXPECT_TRUE(config.loadFile(test_file));

    EXPECT_EQ(config.getInt("port"), 8080);
    EXPECT_EQ(config.getInt("threads"), 8);
    EXPECT_EQ(config.getInt("poll_queueLength"), 20);
    EXPECT_EQ(config.getInt("poll_waitTime", 10), 10);  // 未定义，取默认
    EXPECT_EQ(config.getString("web_root"), "./resources");
    EXPECT_EQ(config.getInt("timeout"), 15);
    EXPECT_EQ(config.getString("timeout"), "15");
}
