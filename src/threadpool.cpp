/**
 * @file    threadpool.cpp
 * @brief   固定大小线程池实现
 *
 * 本文件实现了 ThreadPool 类的方法：
 *   - 构造函数：创建指定数量的工作线程
 *   - 析构函数：安全停止所有线程并回收资源
 *   - submit()：生产任务到队列
 *   - workerLoop()：工作线程的消费循环
 *
 * 线程同步机制：
 *   使用 std::mutex + std::condition_variable 实现生产者-消费者模型。
 *   主线程（生产者）：submit() 加锁入队，notify_one 唤醒一个工作线程。
 *   工作线程（消费者）：workerLoop() 中 cv.wait 等待任务，被唤醒后取出并执行。
 *
 * 优雅退出：
 *   析构时设置 stop=true，notify_all 唤醒所有线程。
 *   每个线程检查 stop && tasks.empty() 后退出循环，最后 join 回收。
 *
 * 架构位置：与 async_response.h 协同 —— 工作线程执行耗时 I/O，
 * 结果通过响应队列传回主线程发送。
 */

#include <iostream>
#include "threadpool.h"

/**
 * @brief 构造线程池并启动工作线程
 * @param s_threads 工作线程数量
 *
 * 创建 s_threads 个 std::thread，每个线程执行 this->workerLoop()。
 * 线程在创建后立即进入等待状态（workerLoop 中 first thing 是 wait）。
 * 输出每个线程的创建信息和初始化完成信息（用于调试）。
 */
ThreadPool::ThreadPool(size_t s_threads){

    for(size_t i = 0; i < s_threads; i++){

        /**
         * emplace_back 原地构造 std::thread 对象。
         * 参数：&ThreadPool::workerLoop 成员函数指针，this 实例指针。
         * 线程创建后立即开始执行 workerLoop()。
         */
        workers.emplace_back(&ThreadPool::workerLoop, this);
        std::cout << "线程 " << workers.size() << " 已创建" << std::endl;

    }

    std::cout << "线程池初始化完成，共 " << workers.size() << " 个线程" << std::endl;

}

/**
 * @brief 析构函数：安全停止所有工作线程
 *
 * 停止流程（按序执行）：
 *   1. 加锁设置 stop = true
 *   2. cv.notify_all() 唤醒所有等待中的线程
 *   3. 遍历所有 worker 线程，逐一 join() 等待退出
 *
 * 每个线程在 workerLoop 中被唤醒后，检测到 stop==true 且 tasks.empty()，
 * 则退出循环。join() 等待线程完全结束。
 *
 * 注意：lock_guard 的作用域被大括号限定，确保在 notify_all 之前锁已释放。
 * 这避免了"唤醒的线程立即尝试获取锁却因为析构函数持有锁而再次阻塞"的情况。
 */
ThreadPool::~ThreadPool(){

    // 加锁设置停止标志（作用域限定，锁在此大括号结束时自动释放）
    {
        std::lock_guard<std::mutex> lock(mtx);
        stop = true;
    }

    // 唤醒所有等待中的工作线程（锁已释放）
    cv.notify_all();

    // 等待所有工作线程结束
    for(std::thread& worker : workers){

        if(worker.joinable()){
            // join() 阻塞直到该线程的 workerLoop 返回
            worker.join();
        }
    }
}

/**
 * @brief 提交一个任务到线程池
 * @param task 要执行的可调用对象（lambda、函数指针、std::function 等）
 *
 * 操作流程：
 *   1. 加锁将 task push 到任务队列（使用 std::move 避免拷贝）
 *   2. 解锁（lock_guard 析构）
 *   3. cv.notify_one() 唤醒一个等待中的工作线程
 *
 * 线程安全：
 *   - 入队操作在锁保护下进行
 *   - notify_one 在锁外调用（更高效，避免"hurry up and wait"问题）
 *
 * 注意：当前代码中有调试用的 std::cout 输出，
 * 在高并发场景下可考虑移除以提高性能。
 */
void ThreadPool::submit(std::function<void()> task){

    // 添加任务到队列（加锁）
    {
        std::lock_guard<std::mutex> lock(mtx);
        tasks.push(std::move(task));   // 使用 move 避免拷贝 std::function
    }
    std::cout << "任务已入队，队列大小=" << tasks.size() << std::endl;

    // 唤醒一个等待中的工作线程
    cv.notify_one();

    std::cout << "已发送通知" << std::endl;

}

/**
 * @brief 工作线程的主循环（消费者）
 *
 * 每个工作线程在此函数中无限循环：
 *
 * 循环体流程：
 *   1. 声明一个空的 std::function<void()> task
 *   2. 获取 unique_lock（支持条件变量的 wait）
 *   3. cv.wait(lock, predicate)：
 *      - 如果 predicate 为 false（队列空 且 未停止）：
 *        释放锁，阻塞等待 notify
 *      - 被唤醒后重新获取锁，再次检查 predicate
 *   4. 检查退出条件：stop == true 且 tasks.empty()
 *      -> 退出循环，线程结束
 *   5. 从队列头部取出一个任务（std::move）
 *   6. 释放锁（unique_lock 析构或作用域结束）
 *   7. 执行任务 task()（不在锁内执行，提高并发度）
 *
 * 条件变量使用要点：
 *   - 使用 unique_lock 而非 lock_guard，因为 cv.wait 需要解锁和重新加锁
 *   - predicate lambda 防止虚假唤醒（spurious wakeup）
 *   - 任务执行在锁外进行，其他线程可以同时入队或取任务
 */
void ThreadPool::workerLoop() {

    //std::cerr << "[POOL] 工作线程 " << std::this_thread::get_id() << " 启动" << std::endl;

    while (1) {

        std::function<void()> task;   // 用于存放取出的任务

        {
            std::unique_lock<std::mutex> lock(mtx);

            //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 等待任务..." << std::endl;

            /**
             * cv.wait(lock, predicate) 的行为：
             *   1. 检查 predicate：
             *      - true：立即返回（不阻塞）
             *      - false：释放锁并阻塞
             *   2. 被 notify 唤醒后重新获取锁，再次检查 predicate
             *   3. 如果是虚假唤醒，predicate 仍为 false，继续阻塞
             *
             * predicate: !tasks.empty() || stop
             *   即：有任务可做 或 收到停止信号
             */
            cv.wait(lock, [this]() { return !tasks.empty() || stop; });

            //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 被唤醒" << std::endl;

            // 退出条件：收到了停止信号 且 队列已空（处理完所有剩余任务）
            if (stop && tasks.empty()) {
                //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 退出" << std::endl;
                return;
            }

            // 取出队列头部的任务（使用 move 转移所有权）
            task = std::move(tasks.front());
            tasks.pop();   // 从队列中移除
        }
        // 此处锁已释放（unique_lock 析构），其他线程可以继续入队/取任务

        //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 执行任务" << std::endl;

        /**
         * 执行任务（在锁外执行）
         *
         * 对于 HTTP 服务器，task 通常是 generateGetResponse 等函数。
         * 任务执行完成后，结果通过 enqueueResponse() 入队到
         * 全局响应队列，由主线程发送。
         */
        task();
    }
}