#include <iostream>
#include <iomanip>
#include "logger.h"

Logger& Logger::getInstance(){

    static Logger instance;
    return instance;

}

// 初始化
void Logger::init(const std::string& file_path){

    // 以追加的形式打开文件
    log_file.open(file_path, std::ios::out | std::ios::app);
    if (!log_file.is_open()) {
        std::cerr << "无法打开日志文件: " << file_path << "\n";
        return;
    }
    running = true;

    // 启动线程
    writer_thread = std::make_unique<std::thread>(&Logger::writeLoop, this);

}

// 日志消息添加到队列
void Logger::log(const std::string& message){

    // 添加时间
    auto now = std::chrono::system_clock::now();
    auto time_t_now = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()) % 1000;

    std::ostringstream timeStamp;
    timeStamp << std::put_time(std::localtime(&time_t_now),
        "%Y-%m-%d %H:%M:%S") << "." << std::setfill('0')
        << std::setw(3) << ms.count();

    // 加上时间，完整的消息
    std::string fullMsg = "[" + timeStamp.str() + "]" + message + "\n";

    // 加锁，并加入队列
    {
        std::lock_guard<std::mutex> lock(mtx);
        log_queue.push(fullMsg);
    }

    // 通知后台
    cv.notify_one();

}

void Logger::stop(){

    {
        std::lock_guard<std::mutex> lcok(mtx);
        running = false;
    }

    cv.notify_all();

    if(writer_thread && writer_thread->joinable()){
        writer_thread->join();
    }
}

// 取出日志并写入文件
void Logger::writeLoop(){

    while(1){

        std::unique_lock<std::mutex> lock(mtx);

        // 等待，直到队列不为空，或者停止信号
        cv.wait(lock, [this](){
            return !log_queue.empty() || !running;
        });

        // 取出队列里面的日志
        while(!log_queue.empty()){

            std::string msg = log_queue.front();
            log_queue.pop();

            // 写入的时候释放锁，提高性能
            lock.unlock();

            if(log_file.is_open()){

                log_file << msg;
                log_file.flush();      // 刷新

            }

            lock.lock();
        }

        if(!running && log_queue.empty()){
            break;
        }
    }

    log_file.close();
}

Logger::~Logger(){

    stop();
    
}