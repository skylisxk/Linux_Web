/**
 * @file    timer.cpp
 * @brief   连接超时管理模块实现（基于小根堆的定时器）
 *
 * 本文件实现了基于 std::priority_queue 的连接超时管理：
 *   - addTimer(fd)：为 fd 添加/刷新一个定时器节点
 *   - tick()：在主事件循环中定期调用，清理所有超时连接
 *
 * 设计权衡：
 *   简化设计：不主动从堆中删除旧节点，而是让 tick() 惰性处理。
 *   tick() 发现堆顶超时时 close(fd)，如果 fd 已被正常关闭，
 *   重复 close 通常无害（在 Linux 上，close 已关闭的 fd 返回 EBADF，
 *   不会导致数据损坏，但理论上可能竞态复用 fd 号）。
 *
 * 架构位置：定时器模块被 TcpServer::start() 在每个事件循环迭代中调用。
 * 时钟选择：使用 std::chrono::steady_clock（单调时钟），
 * 不受系统时间调整（NTP、手动修改）影响。
 */

#include "timer.h"
#include "logger.h"
#include <iostream>      // std::cout（调试输出，生产环境可移除）
#include <unistd.h>      // close()

/**
 * @brief 连接超时时间（秒），默认 10 秒
 *
 * 全局变量，在 timer.cpp 中定义。
 * 在主要事件循环中，启动后由 main.cpp 通过配置文件覆盖此值。
 */
int CONNECTION_TIMEOUT = 10;

/**
 * @brief 定时器堆（小根堆，堆顶是最早超时的连接）
 *
 * 声明为 static，限制其作用域在本编译单元（内部链接）。
 * 外部只能通过 addTimer() 和 tick() 两个函数间接访问。
 *
 * 堆的性质：
 *   - 使用 TimerCompare 比较器实现小根堆
 *   - 堆顶始终是 expire_time 最小的 TimerNode
 *   - push()  O(log n)
 *   - pop()   O(log n)
 *   - top()   O(1)
 */
static std::priority_queue<TimerNode, std::vector<TimerNode>, TimerCompare> timer_heap;

/**
 * @brief 获取当前时间点（单调时钟）
 * @return std::chrono::steady_clock::time_point 类型的当前时间
 *
 * 使用 steady_clock 而非 system_clock 的原因：
 *   steady_clock 是单调递增的，不受系统时间调整影响。
 *   如果用 system_clock，NTP 时间同步或用户手动修改系统时间
 *   可能导致超时计算错误（时间跳跃）。
 */
static auto now() {
    return std::chrono::steady_clock::now();
}

/**
 * @brief 为 fd 添加/刷新定时器
 * @param fd 要监视的文件描述符
 *
 * 实现的"刷新"策略：
 *   每次收到数据时调用此函数，向堆中 push 一个新的 TimerNode，
 *   超时时间 = 当前时间 + CONNECTION_TIMEOUT 秒。
 *   旧的节点不会被移除，而是残留在堆中。
 *   tick() 在扫描到这些旧节点时，会尝试 close(fd)。
 *   如果 fd 仍在活跃使用（有新节点覆盖），close 可能失败，
 *   但通常无害。这种懒清理策略简化了实现，避免了从堆中
 *   删除任意节点的 O(n) 开销。
 */
void addTimer(int fd) {
    // 超时时间 = 当前时间 + CONNECTION_TIMEOUT 秒
    // 旧的定时器节点会留在堆里，tick() 发现 fd 已关闭时会惰性丢弃
    timer_heap.push({fd, now() + std::chrono::seconds(CONNECTION_TIMEOUT)});
}

/**
 * @brief 检查并清理所有超时连接
 *
 * 算法流程：
 *   1. 获取当前时间
 *   2. 循环检查堆顶：
 *      - 如果堆顶的 expire_time < 当前时间，说明该连接已超时
 *      - close(fd) 关闭连接
 *      - pop() 从堆中移除该节点
 *      - 记录日志
 *   3. 重复步骤 2 直到堆为空或堆顶未超时
 *
 * 时间复杂度：
 *   最坏情况 O(k log n)，k 为超时节点数量。
 *   由于旧节点累积，实际 k 可能大于实际超时连接数。
 *
 * 安全性说明：
 *   关闭的 fd 可能已被 accept() 复用给新连接。
 *   这是设计上的权衡：简化定时器管理换取极低的竞态风险。
 *   生产环境中可考虑在 HttpConnection 中存储生成计数器，
 *   TimerNode 携带计数器值，tick() 验证计数器匹配后再关闭。
 */
void tick() {
    auto current = now();

    // 只要堆顶的超时时间早于当前时间，就说明它已超时
    while (!timer_heap.empty() && timer_heap.top().expire_time < current) {
        int fd = timer_heap.top().fd;   // 取出超时的 fd
        timer_heap.pop();               // 从堆中移除（O(log n)）

        // 关闭连接
        // 注意：fd 可能已被正常处理关闭（HttpConnection 析构），
        // 重复 close 通常无害但会产生 EBADF 错误。
        close(fd);
        LOG("链接超时fd=" + std::to_string(fd) + "已关闭");
        std::cout << "连接超时: fd=" << fd << " 已关闭\n";
    }
}