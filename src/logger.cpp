/**
 * @file    logger.cpp
 * @brief   异步日志系统实现
 *
 * 本文件实现了 Logger 单例类的所有方法：
 *   - getInstance()：Meyer's Singleton，线程安全的懒加载单例
 *   - init()：打开日志文件，启动后台写入线程
 *   - log()：将消息加入队列（线程安全），自动附加毫秒级时间戳
 *   - stop()：关闭日志系统，等待后台线程完成
 *   - writeLoop()：后台线程主循环，从队列取出消息写入文件
 *   - ~Logger()：析构函数自动调用 stop()
 *
 * 架构位置：全局基础服务，所有模块均可通过 LOG() 宏调用。
 * 线程模型：单生产者-单消费者（多业务线程 log -> 单写入线程 writeLoop）。
 */

#include <iostream>
#include <iomanip>
#include "logger.h"

/**
 * @brief 获取 Logger 单例实例（Meyer's Singleton）
 * @return Logger 全局唯一实例的引用
 *
 * C++11 保证 static 局部变量初始化的线程安全：
 * 多线程同时首次调用 getInstance() 时，只有一个线程执行构造函数，
 * 其他线程阻塞等待初始化完成。后续调用直接返回已构造的实例。
 *
 * 程序结束时，static 局部变量按构造的逆序析构。
 */
Logger& Logger::getInstance(){

    static Logger instance;
    return instance;

}

/**
 * @brief 初始化日志系统
 * @param file_path 日志文件路径
 *
 * 操作：
 *   1. 以追加模式（std::ios::app）打开日志文件
 *   2. 设置 running = true
 *   3. 启动后台写入线程（执行 writeLoop）
 *
 * 注意：
 *   - 打开失败时仅输出错误信息到 stderr，程序继续运行
 *   - 日志文件按追加模式打开，重启服务器不会覆盖之前的日志
 *   - 使用 std::make_unique 管理线程对象的生命周期
 */
void Logger::init(const std::string& file_path){

    // 以追加(out | app)的形式打开文件
    // std::ios::out：输出模式
    // std::ios::app：每次写入前定位到文件末尾（追加模式）
    log_file.open(file_path, std::ios::out | std::ios::app);
    if (!log_file.is_open()) {
        std::cerr << "无法打开日志文件: " << file_path << "\n";
        return;
    }
    running = true;

    // 启动后台写入线程
    // std::make_unique 创建 unique_ptr，自动管理线程对象的生命周期
    writer_thread = std::make_unique<std::thread>(&Logger::writeLoop, this);

}

/**
 * @brief 记录一条日志消息（自动添加毫秒级时间戳）
 * @param message 日志消息内容（不含时间戳、不含换行符）
 *
 * 处理流程：
 *   1. 获取当前系统时间（system_clock，精确到毫秒）
 *   2. 格式化为 "[YYYY-MM-DD HH:MM:SS.mmm]" 格式的时间戳
 *   3. 拼接时间戳 + 消息内容 + 换行符
 *   4. 加锁入队
 *   5. cv.notify_one() 唤醒后台写入线程
 *
 * 时间戳格式示例：[2025-06-25 14:30:45.123] 客户端连接 fd=5 IP=192.168.1.1
 *
 * 线程安全：加锁保护队列操作，notify_one 在锁外调用以避免
 * "hurry up and wait" 问题。
 */
void Logger::log(const std::string& message){

    /**
     * 生成毫秒级精度的时间戳
     *
     * 步骤：
     *   1. system_clock::now() 获取当前时间点
     *   2. to_time_t() 转换为 time_t（秒级）
     *   3. time_since_epoch() % 1000 取毫秒部分
     *   4. std::put_time + std::localtime 格式化输出
     */
    auto now = std::chrono::system_clock::now();
    auto time_t_now = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()) % 1000;

    // 格式化为 "YYYY-MM-DD HH:MM:SS" 的字符串
    std::ostringstream timeStamp;
    timeStamp << std::put_time(std::localtime(&time_t_now),
        "%Y-%m-%d %H:%M:%S")
        << "."                          // 毫秒分隔符
        << std::setfill('0')            // 不足 3 位左侧补零
        << std::setw(3)                 // 固定宽度 3 位
        << ms.count();                  // 毫秒数值

    // 拼接完整日志行：[时间戳] 消息内容\n
    std::string fullMsg = "[" + timeStamp.str() + "]" + message + "\n";

    // 加锁入队（锁的作用域限定在大括号内）
    {
        std::lock_guard<std::mutex> lock(mtx);
        log_queue.push(fullMsg);
    }

    // 唤醒后台写入线程（锁已释放）
    cv.notify_one();

}

/**
 * @brief 停止日志系统
 *
 * 停止流程：
 *   1. 加锁设置 running = false
 *   2. cv.notify_all() 唤醒后台写入线程
 *   3. 如果写入线程可 join，则 join() 等待其退出
 *
 * 后台线程被唤醒后，发现 running==false，处理完队列中剩余日志后
 * 退出 writeLoop 循环，关闭文件并返回。
 * join() 确保所有剩余日志都被写入磁盘后才返回。
 */
void Logger::stop(){

    // 加锁设置停止标志
    {
        std::lock_guard<std::mutex> lcok(mtx);
        running = false;
    }

    // 唤醒后台线程（锁已释放，避免 hurry up and wait）
    cv.notify_all();

    // 等待后台线程结束（处理完剩余日志）
    if(writer_thread && writer_thread->joinable()){
        writer_thread->join();
    }
}

/**
 * @brief 后台写入线程的主循环（消费者）
 *
 * 循环行为：
 *   1. 加锁等待条件变量（log_queue 非空 或 收到停止信号）
 *   2. 被唤醒后，循环取出队列中的所有日志：
 *      a. 取出队列头部的一条日志
 *      b. 释放锁（让生产者可以继续入队）
 *      c. 写入文件流并 flush（强制刷新到磁盘）
 *      d. 重新获取锁
 *   3. 检查退出条件：!running 且 log_queue 为空 → 退出循环
 *   4. 关闭日志文件
 *
 * 性能优化：
 *   每条日志写入时都释放锁，减少生产者（业务线程）的锁等待时间。
 *   flush() 确保每条日志立即写入磁盘，避免进程崩溃时丢失日志。
 *   如果追求更高吞吐量，可以改为定期或批量 flush。
 */
void Logger::writeLoop(){

    while(1){

        std::unique_lock<std::mutex> lock(mtx);

        /**
         * 等待队列非空或收到停止信号
         *
         * cv.wait(lock, predicate) 会：
         *   - 检查 predicate，false 则释放锁并阻塞
         *   - 被 notify 唤醒后重新获取锁并再次检查 predicate
         *   - 防止虚假唤醒
         */
        cv.wait(lock, [this](){
            return !log_queue.empty() || !running;
        });

        // 批量取出队列中的所有日志并写入
        while(!log_queue.empty()){

            std::string msg = log_queue.front();
            log_queue.pop();

            /**
             * 写入时释放锁，提高并发性能
             *
             * 这使得生产者在后台线程执行 I/O 时仍然可以入队新日志，
             * 而不是被阻塞在 log() 中的 lock_guard 上。
             */
            lock.unlock();

            if(log_file.is_open()){
                // 写入日志到文件
                log_file << msg;
                log_file.flush();      // 立即刷新到磁盘（保证崩溃时日志不丢失）
            }

            lock.lock();   // 重新获取锁，继续处理下一条日志
        }

        // 退出条件：收到停止信号且队列已清空
        if(!running && log_queue.empty()){
            break;
        }
    }

    // 循环结束，关闭日志文件
    log_file.close();
}

/**
 * @brief 析构函数：确保后台线程被停止
 *
 * 如果在程序结束时 Logger 实例未被显式 stop()，
 * 析构函数会调用 stop() 安全关闭后台线程。
 */
Logger::~Logger(){

    stop();

}