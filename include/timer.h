#ifndef TIMER_H
#define TIMER_H

#include <queue>         // std::priority_queue
#include <vector>        // std::vector
#include <chrono>        // std::chrono::steady_clock, std::chrono::seconds

// 定时器节点：记录一个连接的 fd 和它的绝对超时时间点
struct TimerNode {
    int fd;                                          // 要监视的文件描述符
    std::chrono::steady_clock::time_point expire_time; // 超时的截止时间
};

// 小根堆比较器：让超时时间最小的节点在堆顶
struct TimerCompare {
    bool operator()(const TimerNode& a, const TimerNode& b) {
        return a.expire_time > b.expire_time;   // 时间小的优先级高
    }
};

// 超时时间常量：10 秒内无数据就断开
extern int CONNECTION_TIMEOUT;

// 为 fd 添加/刷新定时器
void addTimer(int fd);

// 检查并清理所有超时连接（在事件循环中定期调用）
void tick();


#endif