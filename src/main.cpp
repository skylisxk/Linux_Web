#include "utils.h"       // setNonBlocking, sendError, PORT, BUFFER_SIZE
#include "http.h"        // handleRequest
#include "timer.h"       // addTimer, tick
#include "logger.h"
#include "config.h"
#include "threadpool.h"

#include <iostream>      // std::cout, std::cerr
#include <cstring>       // C 风格字符串
#include <unistd.h>      // close()
#include <sys/socket.h>  // socket(), bind(), listen(), accept(), setsockopt()
#include <netinet/in.h>  // sockaddr_in, htons(), INADDR_ANY
#include <sys/epoll.h>   // epoll


int main(){

	// ---------加载配置---------
	Config config;
	if (!config.loadFile("config.ini")) {
        std::cerr << "配置文件加载失败，将使用默认参数\n";
    }
	// 获取配置的值
	int PORT = config.getInt("port", 8080);
	int threads = config.getInt("threads", 4);
	WEB_ROOT = config.getString("web_root", "./resources");
	CONNECTION_TIMEOUT = config.getInt("timeout", 10);

	// --------日志系统----------
	Logger::getInstance().init("./server.log");

	// ---------获取fd----------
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

	if(listen(listen_fd, 5) == -1){
		std::cerr << "listen 失败\n";
        close(listen_fd);
        return 1;
	}

	std::cout << "服务器启动，监听端口 " << PORT << " ...\n";
	LOG("服务器启动，监听端口 " + std::to_string(PORT));

	// ----------EPOLL---------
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

	// ----------创建线程池-----------
	ThreadPool pool(threads);

	// ----------fd->HttpConnection映射------------
	std::unordered_map<int, HttpConnection> connections;

	while(1){

		int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 1000);

		if(nfds < 0){
			continue;
		}

		tick();

		for(int i = 0; i < nfds; i++){

			int fd = events[i].data.fd;

			if(listen_fd == fd){

				int client_fd = accept(listen_fd, nullptr, nullptr);

				if(client_fd == -1){
					continue;
				}

				setNonBlocking(client_fd);

				ev.events = EPOLLIN;
				ev.data.fd = client_fd;
				epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &ev);

				// 创建connection对象,第二个client_fd作为为参数传给httpConnection
				connections.emplace(client_fd, client_fd);

				LOG("新链接fd=" + std::to_string(client_fd));
                std::cout << "新连接: fd=" << client_fd << "\n";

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
                    std::cout << "连接关闭: fd=" << fd << "\n";
                    connections.erase(it);
                    // close 在 HttpConnection 析构中自动调用
                }
			}
		}
	}

	close(listen_fd);
	close(epoll_fd);
	
	return 0;
}