/**
 * @file    threadpool.h
 * @brief   固定大小线程池实现
 *
 * 本文件定义了一个固定大小的线程池（ThreadPool），用于将耗时的
 * 文件 I/O 操作（文件打开、mmap、响应构造等）从主事件循环中
 * 分离出来，避免阻塞 epoll 线程。
 *
 * 设计模式：
 *   - 生产者-消费者模型：主线程 submit 任务，工作线程消费执行
 *   - 使用 std::condition_variable 实现线程的等待和唤醒
 *   - stop 标志 + 条件变量确保析构时所有线程安全退出
 *
 * 使用场景：
 *   在 HttpConnection::handleGET() 中，将文件读取和响应构造
 *   通过 g_pool->submit(lambda) 提交到线程池异步执行。
 *   工作线程完成后通过 enqueueResponse() 将响应入队，
 *   最终由主线程统一发送。
 *
 * 架构位置：与 async_response.h 协同工作 —— 线程池负责计算，
 * 响应队列负责将结果传回主线程。
 */

#pragma once
#include <functional>
#include <thread>
#include <vector>
#include <mutex>
#include <queue>
#include <condition_variable>
#include <atomic>

/**
 * @class ThreadPool
 * @brief 固定大小的线程池
 *
 * 构造函数创建指定数量的工作线程，每个线程在 workerLoop() 中
 * 循环等待任务。析构函数安全关闭所有线程。
 * 不可拷贝，不可赋值（单例式使用，但不强制单例）。
 */
class ThreadPool{

public:

    /**
     * @brief 构造线程池并启动工作线程
     * @param s_threads 工作线程数量（通常由配置文件指定）
     *
     * 创建 s_threads 个 std::thread，每个线程执行 workerLoop()。
     */
    explicit ThreadPool(size_t s_threads);

    /**
     * @brief 析构函数：通知所有线程退出并等待它们结束
     *
     * 设置 stop = true，通过 cv.notify_all() 唤醒所有线程，
     * 然后逐一 join() 等待所有线程安全退出。
     */
    ~ThreadPool();

    /**
     * @brief 提交一个任务到线程池
     * @param task 要执行的可调用对象（通常是一个 lambda）
     *
     * 将任务加入队列（加锁），然后通过 cv.notify_one() 唤醒
     * 一个等待中的工作线程。任务使用 std::move 转移所有权
     * 以避免不必要的拷贝。
     */
    void submit(std::function<void()> task);

    /** @brief 禁止拷贝构造 */
    ThreadPool(const ThreadPool&) = delete;
    /** @brief 禁止拷贝赋值 */
    ThreadPool& operator=(const ThreadPool&) = delete;

private:

    /**
     * @brief 工作线程的主循环
     *
     * 每个工作线程在无限循环中：
     *   1. 等待条件变量（任务队列非空 或 停止信号）
     *   2. 被唤醒后检查：如果是 stop 且队列为空，则退出循环
     *   3. 否则从队列头部取出一个任务
     *   4. 释放锁后执行任务（执行期间不持有锁，提高并发度）
     */
    void workerLoop();

    /** @brief 工作线程列表 */
    std::vector<std::thread> workers;
    /** @brief 待执行的任务队列（FIFO） */
    std::queue<std::function<void()>> tasks;
    /** @brief 保护任务队列的互斥锁 */
    std::mutex mtx;
    /** @brief 用于唤醒等待线程的条件变量 */
    std::condition_variable cv;
    /** @brief 停止标志：true 时工作线程应退出（原子类型，线程安全） */
    std::atomic<bool> stop{false};

};