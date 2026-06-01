#include "timer.h"
#include "logger.h"
#include <iostream>      // std::cout
#include <unistd.h>      // close()

// 默认超时时间 10 秒，启动后会被配置文件覆盖
int CONNECTION_TIMEOUT = 10;

// 定时器堆（小根堆，堆顶是最早超时的连接）
// 声明为 static，限制作用域在本文件内
static std::priority_queue<TimerNode, std::vector<TimerNode>, TimerCompare> timer_heap;

// 获取当前时间点
static auto now() {
    return std::chrono::steady_clock::now();
}

// 为 fd 添加/刷新定时器
void addTimer(int fd) {
    // 超时时间 = 当前时间 + 10秒
    // 旧的定时器节点会留在堆里，tick() 发现 fd 已关闭时会惰性丢弃
    timer_heap.push({fd, now() + std::chrono::seconds(CONNECTION_TIMEOUT)});
}

// 检查并清理所有超时连接
void tick() {
    auto current = now();

    // 只要堆顶的超时时间早于当前时间，就说明它已超时
    while (!timer_heap.empty() && timer_heap.top().expire_time < current) {
        int fd = timer_heap.top().fd;   // 取出超时的 fd
        timer_heap.pop();               // 从堆中移除

        // 关闭连接
        // 注意：fd 可能已被正常处理关闭，重复 close 一般无害
        close(fd);
        LOG("链接超时fd=" + std::to_string(fd) + "已关闭");
        std::cout << "连接超时: fd=" << fd << " 已关闭\n";
    }
}
