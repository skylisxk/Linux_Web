/**
 * @file    test_timer.cpp
 * @brief   连接超时管理模块（定时器堆）单元测试
 *
 * 测试定时器的核心数据结构和行为：
 *   - CONNECTION_TIMEOUT 默认值
 *   - TimerNode 结构体构造与字段
 *   - TimerCompare 小根堆比较器
 *   - addTimer 和 tick 的基本行为（使用 pipe() 创建真实 fd）
 */

#include "tiny_gtest.h"
#include "timer.h"

#include <chrono>
#include <thread>
#include <unistd.h>    // pipe(), close(), read(), write()
#include <fcntl.h>     // fcntl()

// ============================================================
// CONNECTION_TIMEOUT 默认值测试
// ============================================================

// 测试：CONNECTION_TIMEOUT 默认值为 10 秒
TEST(TimerTest, DefaultTimeoutValue) {
    EXPECT_EQ(CONNECTION_TIMEOUT, 10);
}

// ============================================================
// TimerNode 结构体测试
// ============================================================

// 测试：TimerNode 可以构造并访问其字段
TEST(TimerTest, TimerNodeConstruction) {
    TimerNode node;
    node.fd = 42;
    node.expire_time = std::chrono::steady_clock::now();

    EXPECT_EQ(node.fd, 42);
}

// 测试：两个 TimerNode 的过期时间可以互相比较
TEST(TimerTest, TimerNodeTimeComparison) {
    auto now = std::chrono::steady_clock::now();

    TimerNode earlier;
    earlier.fd = 1;
    earlier.expire_time = now - std::chrono::seconds(10);  // 10秒前

    TimerNode later;
    later.fd = 2;
    later.expire_time = now + std::chrono::seconds(10);    // 10秒后

    // 直接比较时间点
    EXPECT_TRUE(earlier.expire_time < later.expire_time);
    EXPECT_TRUE(later.expire_time > earlier.expire_time);
}

// ============================================================
// TimerCompare 比较器测试（小根堆）
// ============================================================

// 测试：TimerCompare 让时间小的节点优先级更高（排在堆顶）
// std::priority_queue 默认是大根堆，TimerCompare 反转比较使成为小根堆
TEST(TimerTest, TimerCompareOrdering) {
    TimerCompare cmp;
    auto now = std::chrono::steady_clock::now();

    TimerNode a;
    a.fd = 1;
    a.expire_time = now + std::chrono::seconds(5);   // 5 秒后超时

    TimerNode b;
    b.fd = 2;
    b.expire_time = now + std::chrono::seconds(10);  // 10 秒后超时

    // TimerCompare::operator() 返回 true 表示 a 优先级低于 b
    // 即 a.expire_time > b.expire_time 时返回 true
    // 因此 b 的时间更大，cmp(a, b) 应为 false（a 优先级不低于 b，a 时间更小）
    EXPECT_FALSE(cmp(a, b));

    // cmp(b, a) 应为 true（b 时间更大，优先级低于 a）
    EXPECT_TRUE(cmp(b, a));

    // 相等时间的情况：两者都不应"低于"对方
    TimerNode c;
    c.fd = 3;
    c.expire_time = a.expire_time;  // 和 a 相同的时间

    EXPECT_FALSE(cmp(a, c));  // a 不晚于 c
    EXPECT_FALSE(cmp(c, a));  // c 不晚于 a
}

// 测试：使用 priority_queue 验证 TimerCompare 产生小根堆行为
TEST(TimerTest, PriorityQueueMinHeapBehavior) {
    auto now = std::chrono::steady_clock::now();

    // 创建三个节点，超时时间不同
    TimerNode n1{1, now + std::chrono::seconds(30)};  // 最晚
    TimerNode n2{2, now + std::chrono::seconds(5)};   // 最早
    TimerNode n3{3, now + std::chrono::seconds(15)};  // 中间

    std::priority_queue<TimerNode, std::vector<TimerNode>, TimerCompare> heap;
    heap.push(n1);
    heap.push(n2);
    heap.push(n3);

    // 堆顶应该是最早超时的节点（fd=2，5秒后）
    EXPECT_EQ(heap.top().fd, 2);

    heap.pop();
    // 堆顶应该是次早超时的节点（fd=3，15秒后）
    EXPECT_EQ(heap.top().fd, 3);

    heap.pop();
    // 堆顶应该是最晚超时的节点（fd=1，30秒后）
    EXPECT_EQ(heap.top().fd, 1);
}

// ============================================================
// addTimer / tick 行为测试（使用 pipe）
// ============================================================

// 测试：使用 pipe() 创建真实 fd，验证 addTimer 和 tick 能正常关闭超时 fd
TEST(TimerTest, TickClosesExpiredFd) {
    // 创建管道获得真实 fd
    int pipe_fds[2];
    ASSERT_EQ(pipe(pipe_fds), 0);

    int read_fd = pipe_fds[0];
    int write_fd = pipe_fds[1];

    // 减少超时时间为 1 秒（简化测试）
    int original_timeout = CONNECTION_TIMEOUT;
    CONNECTION_TIMEOUT = 1;

    // 添加定时器（超时时间 = 当前时间 + 1 秒）
    addTimer(read_fd);

    // 等待超过超时时间
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));

    // tick() 应该检测到超时并 close(read_fd)
    tick();

    // 恢复超时时间
    CONNECTION_TIMEOUT = original_timeout;

    // 验证 fd 已被关闭：read() 应返回 -1（EBADF）
    char buf[1];
    ssize_t ret = read(read_fd, buf, sizeof(buf));
    EXPECT_EQ(ret, -1);

    // 清理：关闭 write_fd（如果 tick 没关它）
    close(write_fd);
}

// 测试：addTimer 之后立即 tick 不会关闭未超时的 fd
TEST(TimerTest, TickDoesNotCloseNonExpiredFd) {
    int pipe_fds[2];
    ASSERT_EQ(pipe(pipe_fds), 0);

    int read_fd = pipe_fds[0];
    int write_fd = pipe_fds[1];

    // 设置较长的超时时间
    int original_timeout = CONNECTION_TIMEOUT;
    CONNECTION_TIMEOUT = 60;  // 60 秒

    // 添加定时器
    addTimer(read_fd);

    // 立即 tick（不应关闭 fd，因为还没超时）
    tick();

    // 恢复超时时间
    CONNECTION_TIMEOUT = original_timeout;

    // 验证 fd 仍然有效：使用 fcntl 检查 fd 是否有效
    int flags = fcntl(read_fd, F_GETFL);
    EXPECT_NE(flags, -1);

    // 清理
    close(read_fd);
    close(write_fd);
}
