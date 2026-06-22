#pragma once
#include "http.h"
#include <unordered_map>
#include <functional>
#include <cstdint>   // uint32_t

class TcpServer{

public:

    TcpServer() = default;
    
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    bool init(int port, int queue_length);

    // 回调
    using ReadCallback = std::function<void(int fd, const std::string& request)>;
    void setReadCallback(const ReadCallback& cb)    {read_callback = cb;}

    void start();

    void stop() { running = false;}

    int getEpollFD() const { return epoll_fd; };

     void addConnection(int fd);

    void removeConnection(int fd);

    // 处理客户端可读事件，返回连接是否存活
    bool handleClientRead(int fd);

    bool addEpollEvent(int fd, uint32_t events);    

    void shutdown(int timeout_sec);

private:

    int listen_fd = -1;
    int epoll_fd = -1;
    bool running = true;

    std::unordered_map<int, HttpConnection> connections;

    ReadCallback read_callback;
};