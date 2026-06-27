/**
 * @file    async_response.h
 * @brief   异步响应发送模块
 *
 * 本文件定义了异步响应系统，用于将 HTTP 响应的发送从工作线程
 * 安全地转移回主线程（epoll 线程）。
 *
 * 设计动机：
 *   工作线程（ThreadPool）构造好完整的 HTTP 响应报文后，
 *   不能直接调用 send()，因为：
 *     1. send() 可能阻塞，阻塞工作线程会降低吞吐量
 *     2. 多线程同时 send() 到同一个 fd 不安全
 *   因此工作线程将响应入队，由主线程统一发送。
 *
 * 线程间通信机制：
 *   使用 Linux eventfd 作为跨线程通知机制：
 *   - 工作线程入队后 write(eventfd, 1)，唤醒 epoll
 *   - 主线程 epoll_wait 检测到 eventfd 可读后，
 *     调用 process() 发送队列中所有响应
 *
 * 架构位置：桥梁角色 —— 连接工作线程池和主事件循环。
 */

#pragma once
#include <string>
#include <mutex>
#include <queue>
#include <unistd.h>
#include <iostream>

/**
 * @class ResponseTask
 * @brief 单个待发送的 HTTP 响应任务
 *
 * 封装了目标 fd 和完整的 HTTP 响应报文（头+体），
 * 提供 send() 方法执行实际发送。
 * 由工作线程构造，由主线程消费。
 */
class ResponseTask{

private:
    /** 客户端连接的文件描述符 */
    int fd;
    /** 完整的 HTTP 响应报文（已包含全部头部和正文） */
    std::string data;

public:

    /**
     * @brief 构造一个响应任务
     * @param fd   目标客户端文件描述符
     * @param data 完整的 HTTP 响应报文字符串（使用 std::move 转移所有权）
     */
    ResponseTask(int fd, std::string data);

    /**
     * @brief 执行发送操作
     * @return true 表示发送成功，false 表示发送失败（此时会 close(fd)）
     *
     * 调用 sendAll 确保数据完整发送。
     * 如果 sendAll 返回 false，则关闭 fd 并返回 false。
     */
    bool send() const;

    /** @return 目标客户端文件描述符 */
    int getFd() const {return fd;}

    /** @return 响应报文的大小（字节数） */
    size_t size() const {return data.size();}
};

/**
 * @class ResponseQueue
 * @brief 线程安全的响应任务队列
 *
 * 生产者-消费者模式：
 *   - 生产者：工作线程调用 enqueue() 添加任务
 *   - 消费者：主线程调用 process() 发送所有排队的任务
 *
 * 线程安全通过 std::mutex 保证。
 * 使用 swap 技巧减少锁的持有时间：process() 在锁内将 queue
 * swap 到本地栈对象，然后释放锁，遍历本地队列进行发送。
 *
 * 使用 eventfd 实现跨线程 epoll 唤醒：
 *   - init() 创建 eventfd 并注册到 epoll
 *   - enqueue() 写入 eventfd 唤醒阻塞在 epoll_wait 的主线程
 *   - process() 先读取 eventfd 清空计数，再处理队列
 */
class ResponseQueue{

private:

    /** @brief 任务队列（FIFO 顺序） */
    std::queue<ResponseTask> queue;
    /** @brief 保护队列的互斥锁 */
    std::mutex mtx;
    /**
     * @brief 跨线程通知的 eventfd
     *
     * eventfd 是一个内核维护的计数器：
     *   - write 增加计数
     *   - read 将计数归零并返回原值（SEMAPHORE 模式下每次 -1）
     * 被添加到 epoll 中后，只要计数 > 0 就触发可读事件。
     */
    int event_fd = -1;

public:

    /**
     * @brief 初始化 eventfd
     * @return 成功返回 eventfd 的文件描述符（需加入 epoll），失败返回 -1
     *
     * 创建非阻塞的 eventfd，使用 EFD_SEMAPHORE 模式：
     * 每次 read 只消耗一个单位计数，而不是全部清零，
     * 这样 enqueue 多次后 process 可分批处理。
     */
    int init();

    /**
     * @brief 将响应任务加入队列并通知主线程
     * @param fd   目标客户端文件描述符
     * @param data 完整的 HTTP 响应报文
     *
     * 线程安全：加锁后将任务入队，解锁后通过 eventfd 通知主线程。
     * 此函数由工作线程调用。
     */
    void enqueue(int fd, const std::string& data);

    /**
     * @brief 主线程使用：发送队列中的所有任务
     *
     * 先读取 eventfd 清空计数，然后：
     *   1. 加锁后 swap 队列到本地栈对象（减少锁持有时间）
     *   2. 解锁后遍历本地队列，逐个调用 task.send()
     *
     * 此函数由主线程在 epoll 检测到 eventfd 可读时调用。
     */
    void process();
};

/**
 * @brief 全局响应队列实例
 *
 * 在 async_response.cpp 中定义。
 * 所有工作线程和主线程共享此队列。
 */
extern ResponseQueue g_responseQueue;

/**
 * @brief 便捷函数：将响应加入全局队列
 * @param fd   目标客户端文件描述符
 * @param data 完整的 HTTP 响应报文
 *
 * 由工作线程调用，封装了对 g_responseQueue.enqueue() 的调用。
 * 由于是 inline 函数，在头文件中定义以避免链接错误。
 */
inline void enqueueResponse(int fd, const std::string& data){

    g_responseQueue.enqueue(fd, data);
}

/**
 * @brief 便捷函数：处理全局队列中的所有响应
 *
 * 由主线程在 epoll 检测到 eventfd 可读时调用。
 */
inline void processResponse(){

    g_responseQueue.process();
}