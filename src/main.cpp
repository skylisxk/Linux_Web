#include "tcp_server.h"
#include "config.h"
#include "logger.h"
#include "timer.h"
#include "threadpool.h"
#include "async_response.h"
#include "utils.h"
#include <iostream>
#include <csignal>
#include <sys/epoll.h>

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

	ThreadPool pool(threads);
	g_pool = &pool;

	int event_fd = g_responseQueue.init();
	if(event_fd == -1)	return 1;

	TcpServer server;
	if (!server.init(PORT, poll_queueLength)) return 1;
	   
	server.addEpollEvent(event_fd, EPOLLIN);

	server.start();

	// 清理
	server.shutdown(CONNECTION_TIMEOUT);
    close(event_fd);
    Logger::getInstance().stop();
    return 0;

}