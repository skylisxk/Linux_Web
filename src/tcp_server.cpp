#include "tcp_server.h"
#include "utils.h"
#include "timer.h"
#include "logger.h"
#include "async_response.h"
#include <iostream>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <arpa/inet.h>      //inet_ntop
#include <csignal>

TcpServer::~TcpServer(){

    close(epoll_fd);
    close(listen_fd);

}

// 设置端口， socket, bind， listen, epoll
bool TcpServer::init(int port, int queue_length){

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd == -1) {
        std::cerr << "socket 创建失败\n";
        return false;
    }

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};

    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if(bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) == -1){
        std::cerr << "bind 失败\n";
        return false;
    }

    if(listen(listen_fd, queue_length) == -1){
        std::cerr << "listen 失败\n";
        return false;
    }

    epoll_fd = epoll_create1(0);
    if (epoll_fd == -1) {
        std::cerr << "epoll 创建失败\n";
        return false;
    }

    setNonBlocking(listen_fd);

    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;

    if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev) == -1){
        std::cerr << "epoll_ctl 失败\n";
        return false;
    }

    LOG("服务器启动，监听端口 " + std::to_string(port));
    return true;
}

void TcpServer::start(){

    const int MAX_EVENTS = 64;
    epoll_event events[MAX_EVENTS];

    while(running){

        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 10);

        if(nfds < 0){
            if (errno == EINTR)     continue;  
            break;
        }

        tick();

        for(int i = 0; i < nfds; i++){

            int fd = events[i].data.fd;

            if(fd == listen_fd){

                sockaddr_in client_addr{};
                socklen_t client_len = sizeof(client_addr);
                
                int client_fd = accept(listen_fd, (sockaddr*)&client_addr, &client_len);

                if (client_fd == -1) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
                    if (!running) break;
                    continue;
                }

                setNonBlocking(client_fd);

                char client_ip[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));

                epoll_event ev{};
                ev.events = EPOLLIN;
                ev.data.fd = client_fd;
                epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &ev);

                auto [it, _] = connections.emplace(client_fd, client_fd);
                it->second.setClientIP(client_ip);

                LOG("新连接 fd=" + std::to_string(client_fd) + " IP=" + client_ip);
            }

            else if(connections.find(fd) == connections.end()){

                // eventfd
                processResponse();
            }

            else{

                auto it = connections.find(fd);

                bool alive = it->second.handleRead();
                if(!alive){
                    connections.erase(it);
                }
            }
        }
    }
}

void TcpServer::addConnection(int fd){
    
    connections.emplace(fd, fd);
}

void TcpServer::removeConnection(int fd){

    connections.erase(fd);

}

bool TcpServer::handleClientRead(int fd){

    auto it = connections.find(fd);
    if (it == connections.end()) return false;
    return it->second.handleRead();
}

bool TcpServer::addEpollEvent(int fd, uint32_t events){

    epoll_event ev{};
    ev.events = events;
    ev.data.fd = fd;

    return epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev) != -1;
}


void TcpServer::shutdown(int timeout_sec){

    std::cout << "正在关闭服务器..." << std::endl;
    close(listen_fd);  // 不再接受新连接
    std::cout << "等待现有连接完成（最多 " << timeout_sec << "秒）..." << std::endl;

    const int MAX_EVENTS = 64;
    epoll_event events[MAX_EVENTS];
    auto shutdown_start = std::chrono::steady_clock::now();

    while(!connections.empty()){

        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 100);

        if(nfds > 0){

            for(int i = 0; i < nfds; i++){

                int fd = events[i].data.fd;
                auto it = connections.find(fd);

                if(it != connections.end()){

                    bool alive = it->second.handleRead();
                    if(!alive)  connections.erase(it);
                }
            }
        }

        auto elapsed = std::chrono::steady_clock::now() - shutdown_start;

        if (std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() > timeout_sec) {
            std::cout << "强制关闭所有连接" << std::endl;
            connections.clear();
            break;
        }


    }        
    std::cout << "服务器已关闭" << std::endl;
}