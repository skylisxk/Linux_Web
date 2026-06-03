#include "utils.h"       // setNonBlocking, sendError, PORT, BUFFER_SIZE
#include "http.h"        // handleRequest
#include "timer.h"       // addTimer, tick
#include "logger.h"
#include "config.h"
#include "threadpool.h"
#include "async_response.h"

#include <iostream>      // std::cout, std::cerr
#include <cstring>       // C 风格字符串
#include <unistd.h>      // close()
#include <sys/socket.h>  // socket(), bind(), listen(), accept(), setsockopt()
#include <netinet/in.h>  // sockaddr_in, htons(), INADDR_ANY
#include <sys/epoll.h>   // epoll
#include <csignal>
#include <arpa/inet.h>

// 全局线程池指针，供 http.cpp 使用
ThreadPool* g_pool = nullptr;

// 信号变量,原子操作
// running变量保留在内存中，这样信号函数可以修改
volatile sig_atomic_t running = 1;

// 信号处理函数：收到 SIGINT/SIGTERM 时设置 running 为 0
void signalHandler(int) {
    running = 0;
}

int main(){

	// 防止一个客户端异常断开导致整个服务器崩溃
	signal(SIGPIPE, SIG_IGN);
	// 关闭信号， SIGINT表示ctrl+c， SIGNTERM kill<pid>
	signal(SIGINT, signalHandler);
	signal(SIGTERM, signalHandler);

	// ----------------------------加载配置--------------------------
	Config config;
	if (!config.loadFile("config.ini")) {
        std::cerr << "配置文件加载失败，将使用默认参数\n";
    }
	// 获取配置的值
	int PORT = config.getInt("port", 8080);
	int threads = config.getInt("threads", 4);
	int poll_queueLength = config.getInt("poll_queueLength", 10);
	int poll_waitTime = config.getInt("poll_waitTime", 10);
	WEB_ROOT = config.getString("web_root", "./resources");
	CONNECTION_TIMEOUT = config.getInt("timeout", 10);

	// ---------------------------日志系统--------------------------
	Logger::getInstance().init("./server.log");

	// ----------------------------获取fd---------------------------
	int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	if(listen_fd == -1){
		std::cerr << "socket 创建失败\n";
		return 1;
	}

	int opt = 1;
	setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = htons(PORT);

	if(bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) == -1){
		std::cerr << "bind 失败\n";
        close(listen_fd);
        return 1;
	}

	// 高并发时设置为1024
	if(listen(listen_fd, poll_queueLength) == -1){
		std::cerr << "listen 失败\n";
        close(listen_fd);
        return 1;
	}

	//std::cout << "服务器启动，监听端口 " << PORT << " ...\n";
	LOG("服务器启动，监听端口 " + std::to_string(PORT));

	// --------------------------EPOLL--------------------------
	int epoll_fd = epoll_create1(0);
	if(epoll_fd == -1){
		std::cerr << "epoll 创建失败\n";
        close(listen_fd);
        return 1;
	}

	setNonBlocking(listen_fd);

	epoll_event ev{};
	ev.events = EPOLLIN;
	ev.data.fd = listen_fd;

	if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev) == -1){
		std::cerr << "epoll_ctl 失败\n";
        close(listen_fd);
        close(epoll_fd);
        return 1;
	}

	const int MAX_EVENTS = 64;
	epoll_event events[MAX_EVENTS];

	// --------------------------创建线程池-------------------------
	ThreadPool pool(threads);
	g_pool = &pool;

	// -------------------------初始化异步系统----------------------
	int event_fd = g_responseQueue.init();
	if (event_fd == -1) {
        std::cerr << "异步响应初始化失败\n";
        close(listen_fd);
        close(epoll_fd);
        return 1;
    }

    // 将 event_fd 注册到 epoll，监视 event_fd
	epoll_event ev_resp{};
	ev_resp.events = EPOLLIN;
	ev_resp.data.fd = event_fd;
	if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, event_fd, &ev_resp) == -1) {
        std::cerr << "无法将 eventfd 加入 epoll\n";
        close(event_fd);
        close(listen_fd);
        close(epoll_fd);
        return 1;
    }

	// ---------------------fd->HttpConnection映射-------------------
	std::unordered_map<int, HttpConnection> connections;

	while(running){

		int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, poll_waitTime);

		if(nfds < 0){

			// 信号中断发生时
			if(errno == EINTR)	continue;

			break;
		}

		tick();

		for(int i = 0; i < nfds; i++){

			int fd = events[i].data.fd;

			// ---- 异步响应通知 ----
			if(fd == event_fd){

				processResponse();
				continue;
			}

			if(listen_fd == fd){

				sockaddr_in client_addr{};
				socklen_t client_len = sizeof(client_addr);
				int client_fd = accept(listen_fd, (sockaddr*)&client_addr, &client_len);

				if(client_fd == -1){

					// 无数据可读，或不可写
					if(errno == EAGAIN || errno == EWOULDBLOCK)		continue;
				
					// fd关闭时退出循环
					if(!running)	break;

					continue;
				}
				
				setNonBlocking(client_fd);

				// 获取客户端的ip地址,16位
				char client_ip[INET_ADDRSTRLEN];
				inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));

				ev.events = EPOLLIN;
				ev.data.fd = client_fd;
				epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &ev);

				// 创建connection对象,设置ip地址
				// it绑定这一对fd和HttpConnection
				auto [it, _] = connections.emplace(client_fd, client_fd);
				it->second.setClientIP(client_ip);

				LOG("新连接 fd=" + std::to_string(client_fd) + " IP=" + client_ip);
                //std::cout << "新连接: fd=" << client_fd << "\n";

			}

			else{

				auto it = connections.find(fd);
				if (it == connections.end()) {
                    // 连接已被清理（如定时器超时），忽略
                    close(fd);
                    continue;
                }

				// true表示仍然存活，处理
				bool alive = it->second.handleRead();

				if (!alive) {
                    //std::cout << "连接关闭: fd=" << fd << "\n";
                    connections.erase(it);
                    // close 在 HttpConnection 析构中自动调用
                }
			}
		}
	}

	// 关闭
	std::cout << "正在关闭服务器..." << std::endl;
	close(listen_fd);
	std::cout << "等待现有连接完成（最多5秒）..." << std::endl;
	
	auto shutdown_start = std::chrono::steady_clock::now();

	while(!connections.empty()){

		// 先处理完剩下的事件
		int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 100);

		if(nfds > 0){

			for(int i = 0; i < nfds; i++){

				int fd = events[i].data.fd;

				if(fd == event_fd){

					processResponse();

				}
				else{

					auto it = connections.find(fd);

					if(it != connections.end()){

						bool alive = it->second.handleRead();

						if(!alive){

							connections.erase(it);
						}
					}
				}
			}
		}

		// 检查超时
		auto elapsed = std::chrono::steady_clock::now() - shutdown_start;

		if (std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() > 5) {
            
			std::cout << "强制关闭所有连接" << std::endl;
            connections.clear();  // 触发 HttpConnection 析构，关闭 fd
            
			break;
        }
	}

	Logger::getInstance().stop();

	close(event_fd);
	close(epoll_fd);

	std::cout << "服务器已关闭" << std::endl;
	
	return 0;
}