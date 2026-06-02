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


// 宏定义，记录文件名和行号的日志
#define LOG(message) \
    do { \
        std::ostringstream oss; \
        oss << message; \
        Logger::getInstance().log(oss.str()); \
    } while(0)
// #define LOG(message) do { } while(0)  // 压测时关闭日志

//单例模式，异步日志，线程日志定期写入文件
class Logger{

private:

    Logger() = default;
    ~Logger();

    // 主线程
    void writeLoop();

    // 日志文件流
    std::ofstream log_file;
    // 待写入日志的队列
    std::queue<std::string> log_queue;
    // 锁
    std::mutex mtx;
    // 条件变量
    std::condition_variable cv;
    // 线程,使用智能指针
    std::unique_ptr<std::thread> writer_thread;
    // flag
    bool running = false;

public:

    // 单例模式
    static Logger& getInstance();

    // 初始化文件路径
    void init(const std::string& file_path);

    // 记录，并添加时间
    void log(const std::string& message);

    // 停止
    void stop();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
};
