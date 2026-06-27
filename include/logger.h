/**
 * @file    logger.h
 * @brief   异步日志系统
 *
 * 本文件实现了基于单例模式的异步日志系统。
 *
 * 设计特点：
 *   - 单例模式（Meyer's Singleton）：通过 static 局部变量保证线程安全
 *   - 异步写入：日志消息先入队列，由后台线程批量写入文件
 *   - 时间戳自动添加：每条日志自动附带精确到毫秒的时间戳
 *   - LOG 宏：简化调用，支持流式语法
 *
 * 线程模型：
 *   多个业务线程调用 LOG() 宏 -> log() 方法将消息入队（加锁）
 *   单个后台 writer_thread 从队列中取出消息并写入文件
 *   写入时释放锁（lock.unlock()），减少锁竞争
 *
 * 性能考量：
 *   压力测试时可以 #define LOG(message) do{}while(0) 完全关闭日志。
 *
 * 架构位置：全局基础服务，所有模块均可通过 LOG() 宏记录日志。
 */

#pragma once
#include <string>
#include <memory>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <fstream>
#include <chrono>
#include <sstream>

/**
 * @brief 日志宏定义，简化日志调用
 *
 * 使用 do-while(0) 技巧确保宏在任何上下文（if/else 等）中安全展开。
 * 通过 std::ostringstream 支持流式语法：LOG("hello " << 123) 等价于
 * LOG(std::string("hello ") + std::to_string(123))。
 *
 * 压测时可取消下面注释以完全关闭日志：
 *
 * @code
 * #define LOG(message) do { } while(0)  // 压测时关闭日志
 * @endcode
 */
#define LOG(message) \
    do { \
        std::ostringstream oss; \
        oss << message; \
        Logger::getInstance().log(oss.str()); \
    } while(0)
// #define LOG(message) do { } while(0)  // 压测时关闭日志

/**
 * @class Logger
 * @brief 单例模式异步日志类
 *
 * 全局唯一的日志实例，通过 getInstance() 获取引用。
 * 使用方式：
 *   1. 启动时调用 Logger::getInstance().init("server.log") 初始化
 *   2. 业务代码中使用 LOG("消息内容") 宏记录日志
 *   3. 关闭时调用 Logger::getInstance().stop() 等待后台线程结束
 *
 * 不可拷贝，不可赋值。构造函数私有，通过 getInstance() 访问。
 */
class Logger{

private:

    /** @brief 私有构造函数（单例模式） */
    Logger() = default;
    /** @brief 析构函数自动调用 stop() */
    ~Logger();

    /**
     * @brief 后台写入线程的主循环
     *
     * 循环等待日志队列非空或收到停止信号。
     * 取出一条消息后释放锁再写入文件，减少锁争用。
     */
    void writeLoop();

    /** @brief 日志输出文件流 */
    std::ofstream log_file;
    /** @brief 待写入日志的队列（FIFO） */
    std::queue<std::string> log_queue;
    /** @brief 保护队列的互斥锁 */
    std::mutex mtx;
    /** @brief 用于唤醒写入线程的条件变量 */
    std::condition_variable cv;
    /** @brief 后台写入线程（智能指针管理生命周期） */
    std::unique_ptr<std::thread> writer_thread;
    /** @brief 运行标志：false 时写入线程退出循环 */
    bool running = false;

public:

    /**
     * @brief 获取 Logger 单例实例
     * @return Logger 全局唯一实例的引用
     *
     * 使用 C++11 的 static 局部变量实现线程安全的懒汉单例
     * （Meyer's Singleton）。首次调用时构造，程序结束时析构。
     */
    static Logger& getInstance();

    /**
     * @brief 初始化日志系统
     * @param file_path 日志文件路径（以追加模式打开）
     *
     * 打开日志文件并启动后台写入线程。如果文件无法打开，
     * 日志功能静默失败（日志不会写入，但程序继续运行）。
     */
    void init(const std::string& file_path);

    /**
     * @brief 记录一条日志消息（自动添加时间戳）
     * @param message 日志消息内容（不含时间戳）
     *
     * 线程安全：加锁后将带时间戳的完整消息入队，然后通知后台线程。
     * 时间戳格式：[YYYY-MM-DD HH:MM:SS.mmm]
     */
    void log(const std::string& message);

    /**
     * @brief 停止日志系统
     *
     * 设置 running = false，唤醒后台线程，等待其处理完剩余日志后退出。
     */
    void stop();

    /** @brief 禁止拷贝构造 */
    Logger(const Logger&) = delete;
    /** @brief 禁止拷贝赋值 */
    Logger& operator=(const Logger&) = delete;
};