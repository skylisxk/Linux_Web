/**
 * @file    tiny_gtest.h
 * @brief   极简 Google Test 兼容层
 *
 * 在网络不可用环境下替代 Google Test，支持 TEST、TEST_F、EXPECT_*、
 * ASSERT_* 等常用宏。自带 main() 函数运行所有已注册的测试。
 *
 * 支持的宏：
 *   - TEST(suite, name)              独立测试用例
 *   - TEST_F(fixture, name)          带 SetUp/TearDown 的测试用例
 *   - EXPECT_TRUE / EXPECT_FALSE / EXPECT_EQ / EXPECT_NE
 *   - ASSERT_TRUE / ASSERT_FALSE / ASSERT_EQ / ASSERT_NE
 */

#pragma once

#include <iostream>
#include <string>
#include <vector>
#include <functional>
#include <stdexcept>
#include <sstream>

// ============================================================
// 测试注册表
// ============================================================

struct TestCase {
    std::string suite;
    std::string name;
    std::function<void()> body;
};

inline std::vector<TestCase>& allTests() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const std::string& suite, const std::string& name,
                  std::function<void()> body) {
        allTests().push_back({suite, name, std::move(body)});
    }
};

// ============================================================
// 颜色输出辅助
// ============================================================

inline std::string red(const std::string& s)   { return "\033[1;31m" + s + "\033[0m"; }
inline std::string green(const std::string& s) { return "\033[1;32m" + s + "\033[0m"; }
inline std::string cyan(const std::string& s)  { return "\033[1;36m" + s + "\033[0m"; }

// ============================================================
// testing::Test 基类（与 Google Test 兼容）
// ============================================================

namespace testing {
    class Test {
    public:
        virtual ~Test() = default;
        virtual void SetUp()    {}
        virtual void TearDown() {}
        virtual void TestBody() = 0;
    };
}

// ============================================================
// 测试宏定义
// ============================================================

// TEST 宏：定义一个独立的测试函数并自动注册
#define TEST(suite, name) \
    static void test_##suite##_##name(); \
    static TestRegistrar reg_##suite##_##name(#suite, #name, test_##suite##_##name); \
    static void test_##suite##_##name()

// TEST_F 宏：定义一个使用 fixture 类的测试
// fixture 必须继承自 ::testing::Test 并实现 SetUp/TearDown
// 测试体中可以访问 fixture 的所有 public/protected 成员
//
// 实现方式：派生类覆盖 TestBody()，在其中依次调用 SetUp()、用户测试体、TearDown()
// 这样 protected 的 SetUp/TearDown 可以通过派生类的 this 指针访问
#define TEST_F(fixture, name) \
    class test_##fixture##_##name##_impl : public fixture { \
    public: \
        void TestBody() override; \
        void run() { \
            this->SetUp(); \
            this->TestBody(); \
            this->TearDown(); \
        } \
    }; \
    static void test_##fixture##_##name##_runner() { \
        test_##fixture##_##name##_impl obj; \
        obj.run(); \
    } \
    static TestRegistrar reg_##fixture##_##name(#fixture, #name, test_##fixture##_##name##_runner); \
    void test_##fixture##_##name##_impl::TestBody()

// ============================================================
// 断言宏
// ============================================================

// 记录断言失败（用于 ASSERT_* 宏）
class AssertionFailure : public std::runtime_error {
public:
    AssertionFailure(const std::string& msg) : std::runtime_error(msg) {}
};

#define EXPECT_TRUE(cond)  do { \
    if (!(cond)) std::cerr << "  " << red("EXPECT_TRUE 失败") \
        << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
} while(0)

#define EXPECT_FALSE(cond) do { \
    if (cond) std::cerr << "  " << red("EXPECT_FALSE 失败") \
        << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
} while(0)

#define EXPECT_EQ(a, b) do { \
    if (!((a) == (b))) { \
        std::cerr << "  " << red("EXPECT_EQ 失败") << " at " << __FILE__ << ":" << __LINE__ \
                  << ": " << #a << " != " << #b << std::endl; \
    } \
} while(0)

#define EXPECT_NE(a, b) do { \
    if ((a) == (b)) { \
        std::cerr << "  " << red("EXPECT_NE 失败") << " at " << __FILE__ << ":" << __LINE__ \
                  << ": " << #a << " == " << #b << std::endl; \
    } \
} while(0)

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        std::cerr << "  " << red("ASSERT_TRUE 失败") << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
        throw AssertionFailure("ASSERT_TRUE"); \
    } \
} while(0)

#define ASSERT_FALSE(cond) do { \
    if (cond) { \
        std::cerr << "  " << red("ASSERT_FALSE 失败") << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
        throw AssertionFailure("ASSERT_FALSE"); \
    } \
} while(0)

#define ASSERT_EQ(a, b) do { \
    if (!((a) == (b))) { \
        std::cerr << "  " << red("ASSERT_EQ 失败") << " at " << __FILE__ << ":" << __LINE__ \
                  << ": " << #a << "=" << (a) << " != " << #b << "=" << (b) << std::endl; \
        throw AssertionFailure("ASSERT_EQ"); \
    } \
} while(0)

#define ASSERT_NE(a, b) do { \
    if ((a) == (b)) { \
        std::cerr << "  " << red("ASSERT_NE 失败") << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
        throw AssertionFailure("ASSERT_NE"); \
    } \
} while(0)

// ============================================================
// main() 函数：运行所有已注册的测试
// 注意：main() 不在此头文件中定义，而是在 test_main.cpp 中。
// 这样避免每个 .cpp 文件都生成一个 main() 导致链接冲突。
// 如需独立使用本头文件，请在恰好一个 .cpp 文件中调用 runAllTests()。
// ============================================================

int runAllTests();   // 声明（实现在下方）

inline int runAllTests() {
    int total = static_cast<int>(allTests().size());
    std::cout << cyan("[==========]") << " 运行 " << total
              << " 个测试用例" << std::endl;
    std::cout << cyan("[----------]") << " 环境: tiny_gtest (Google Test 兼容层)" << std::endl;

    int passed = 0, failed = 0;

    for (auto& tc : allTests()) {
        std::string full_name = tc.suite + "." + tc.name;
        std::cout << cyan("[ RUN      ]") << " " << full_name << std::endl;

        try {
            tc.body();
            passed++;
            std::cout << green("[       OK ]") << " " << full_name << std::endl;
        } catch (const AssertionFailure& e) {
            failed++;
            std::cout << red("[  FAILED  ]") << " " << full_name
                      << " (" << e.what() << ")" << std::endl;
        } catch (const std::exception& e) {
            failed++;
            std::cout << red("[  FAILED  ]") << " " << full_name
                      << " (异常: " << e.what() << ")" << std::endl;
        } catch (...) {
            failed++;
            std::cout << red("[  FAILED  ]") << " " << full_name << " (未知异常)" << std::endl;
        }
    }

    std::cout << cyan("[==========]") << " " << total << " 个测试完成" << std::endl;
    std::cout << green("[  PASSED  ]") << " " << passed << " 个测试" << std::endl;
    if (failed > 0) {
        std::cout << red("[  FAILED  ]") << " " << failed << " 个测试" << std::endl;
    }
    return failed > 0 ? 1 : 0;
}
