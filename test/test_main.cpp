/**
 * @file    test_main.cpp
 * @brief   测试入口点 — 提供 main() 函数和测试所需的全局变量定义
 *
 * 本文件作为所有单元测试的入口，定义：
 *   1. main() — 调用 tiny_gtest 的 runAllTests() 启动测试
 *   2. g_pool — 供 http.cpp 引用的 ThreadPool 全局指针（测试中为 nullptr）
 */

#include "tiny_gtest.h"
#include "threadpool.h"

// 全局线程池指针（http.cpp 需要此全局变量）
// 测试环境中设为 nullptr，http.cpp 中的代码会走同步回退分支
ThreadPool* g_pool = nullptr;

// 运行所有已注册的测试用例
int main() {
    return runAllTests();
}
