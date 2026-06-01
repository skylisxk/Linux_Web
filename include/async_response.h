#pragma once
#include <string>
#include <mutex>
#include <queue>
#include <unistd.h>
#include <iostream>

// 等待发送的任务
class ResponseTask{

private:
    // 客户端fd
    int fd;
    // 完整的http报文
    std::string data;

public:

    ResponseTask(int fd, std::string data);

    bool send() const;

    int getFd() const {return fd;}

    size_t size() const {return data.size();}
};

// ResponseTask的队列
class ResponseQueue{

private:

    std::queue<ResponseTask> queue;
    std::mutex mtx;
    int event_fd = -1;

public:

    int init();         // 成功时返回fd

    // 添加task，并通知主线程
    void enqueue(int fd, const std::string& data);

    // 主线程使用，发送队列所有task
    void process();
};

// 队列示例，全局
extern ResponseQueue g_responseQueue;

inline void enqueueResponse(int fd, const std::string& data){

    g_responseQueue.enqueue(fd, data);
}

inline void processResponse(){

    g_responseQueue.process();
}
