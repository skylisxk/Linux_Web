#include "async_response.h"
#include <sys/eventfd.h>
#include <unistd.h>
#include <cstring>
#include <sys/socket.h>
#include "utils.h"

// 全局的实例
ResponseQueue g_responseQueue;

ResponseTask::ResponseTask(int fd, std::string data){

    this->fd = fd;
    this->data = std::move(data);
}

bool ResponseTask::send() const {

    // 调用c++库的send函数
    ssize_t ret = sendAll(fd, data.c_str(), data.size());
    if (ret < 0) {
            std::cerr << "发送响应失败 fd=" << fd << std::endl;
            ::close(fd);   // 发送失败，关闭连接
            return false;
    }

    return true;
}

int ResponseQueue::init(){

    event_fd = eventfd(0, EFD_NONBLOCK | EFD_SEMAPHORE);
    if (event_fd == -1) {
        std::cerr << "创建 eventfd 失败\n";
    }

    return event_fd;
}

void ResponseQueue::enqueue(int fd, const std::string& data){

    {
        std::lock_guard<std::mutex> lock(mtx);
        queue.emplace(fd, data);                // 传参构造task
    }

    // 向event_fd写入1,唤醒epoll
    uint64_t val = 1;
    write(event_fd, &val, sizeof(val));
}

void ResponseQueue::process(){

    // 清空eventfd的计数
    uint64_t dummy;
    read(event_fd, &dummy, sizeof(dummy));

    // swap，避免在锁内遍历队列，以及send
    std::queue<ResponseTask> tasks;
    {
        std::lock_guard<std::mutex> lock(mtx);
        tasks.swap(queue);
    }
    // 取出所有任务
    while(!tasks.empty()){

        ResponseTask& task = tasks.front();
        // 发送
        task.send();
        
        tasks.pop();
    }
}