/**
 * @file    timer.h
 * @brief   连接超时管理模块（定时器堆）
 *
 * 本文件定义了基于小根堆的连接超时管理机制。
 * 核心数据结构是 std::priority_queue<TimerNode>，堆顶始终是
 * 最早超时的连接。提供两个接口：
 *   - addTimer(fd)：为连接添加/刷新定时器
 *   - tick()：在主事件循环中定期调用，清理所有超时连接
 *
 * 设计特点：
 *   - 使用单调时钟 std::chrono::steady_clock，不受系统时间调整影响
 *   - 旧的定时器节点会残留在堆中，tick() 通过 close(fd) 惰性清理
 *     （重复 close 已关闭的 fd 通常无害）
 *   - CONNECTION_TIMEOUT 可由配置文件覆盖默认值
 *
 * 架构位置：定时器与 epoll 事件循环协同工作 —— 主循环每次迭代
 * 都调用 tick()，确保空闲连接不会无限期占用资源。
 */

#ifndef TIMER_H
#define TIMER_H

#include <queue>         // std::priority_queue
#include <vector>        // std::vector
#include <chrono>        // std::chrono::steady_clock, std::chrono::seconds

/**
 * @struct TimerNode
 * @brief  定时器节点：记录一个连接的 fd 和它的绝对超时时间点
 *
 * 每个活跃的 HTTP 连接对应一个（或多个残留在堆中的）TimerNode。
 * 当 fd 收到新数据时，旧节点不会被移除，而是追加一个新节点；
 * tick() 扫描到旧节点对应的 fd 已关闭时，重复 close 无害。
 */
struct TimerNode {
    /** 要监视的文件描述符 */
    int fd;
    /** 超时的截止时间（绝对时间点，基于 steady_clock） */
    std::chrono::steady_clock::time_point expire_time;
};

/**
 * @struct TimerCompare
 * @brief  小根堆比较器：让超时时间最小的节点在堆顶
 *
 * std::priority_queue 默认是大根堆，这里通过反转比较结果
 * （expire_time 大的排在下面）实现小根堆，使得堆顶始终是
 * 最早超时的节点，便于 tick() 高效扫描。
 */
struct TimerCompare {
    /**
     * @brief 比较两个定时器节点的超时时间
     * @param a 左操作数
     * @param b 右操作数
     * @return true 表示 a 的优先级低于 b（即 a 的超时时间晚于 b）
     *
     * 时间小的优先级高（排在堆顶），所以 a > b 时返回 true。
     */
    bool operator()(const TimerNode& a, const TimerNode& b) {
        return a.expire_time > b.expire_time;
    }
};

/**
 * @brief 连接超时时间常量（秒）
 *
 * 默认值为 10 秒，在 timer.cpp 中定义。
 * main.cpp 在加载配置后可覆盖此值。
 */
extern int CONNECTION_TIMEOUT;

/**
 * @brief 为 fd 添加/刷新定时器
 * @param fd 要监视的文件描述符
 *
 * 创建一个新的 TimerNode，超时时间为 当前时间 + CONNECTION_TIMEOUT 秒，
 * 并压入定时器堆。旧的定时器节点不会被显式移除，由 tick() 惰性处理。
 * 当连接收到新数据时，调用此函数可"刷新"超时计时。
 */
void addTimer(int fd);

/**
 * @brief 检查并清理所有超时连接
 *
 * 在事件循环中定期调用（每次 epoll_wait 返回后）。
 * 查看堆顶：如果堆顶的超时时间早于当前时间，说明该连接已超时，
 * 则 close(fd) 并从堆中弹出。重复此过程直到堆顶未超时或堆为空。
 * 注意：被正常关闭的连接的旧节点也会作为"超时"被扫到，
 * 此时 close 已关闭的 fd 通常无害。
 */
void tick();

#endif