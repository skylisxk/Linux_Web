/**
 * @file    main.cpp
 * @brief   Web 服务器入口：初始化所有模块、启动事件循环、优雅关闭
 *
 * 本文件是程序的入口点，负责按顺序完成以下工作：
 *   1. 信号处理注册（SIGPIPE 忽略，SIGINT/SIGTERM 优雅退出）
 *   2. 加载 INI 配置文件（端口号、线程数、Web 根目录、超时时间等）
 *   3. 初始化日志系统（异步写入）
 *   4. 初始化线程池（异步处理文件 I/O）
 *   5. 初始化异步响应队列（eventfd + 全局队列）
 *   6. 初始化 TCP 服务器（socket/bind/listen/epoll）
 *   7. 将 eventfd 注册到 epoll（响应队列通知）
 *   8. 启动事件循环（TcpServer::start()）
 *   9. 优雅关闭：等待现有连接完成、清理资源
 *
 * 架构位置：顶层 orchestrator —— 创建并连接所有子系统，
 * 不参与具体的 HTTP 请求处理逻辑。
 */

#include "tcp_server.h"
#include "config.h"
#include "logger.h"
#include "timer.h"
#include "threadpool.h"
#include "async_response.h"
#include "utils.h"
#include "websocket.h"      // WebSocket 模块：提供 ws_enabled 配置项和 WebSocketManager
#include <iostream>
#include <csignal>
#include <sys/epoll.h>

/**
 * @brief 全局线程池指针，供 http.cpp 使用
 *
 * 在 main() 中初始化为栈上 ThreadPool 对象的地址。
 * http.cpp 通过 `extern ThreadPool* g_pool` 引用此指针，
 * 在 handleGET/handleHEAD 中检查非空后提交异步任务。
 */
ThreadPool* g_pool = nullptr;

/**
 * @brief 程序运行标志（信号安全类型）
 *
 * sig_atomic_t 保证在信号处理函数中赋值的原子性。
 * volatile 防止编译器优化掉对变量的读取。
 * 信号处理函数将其置 0，事件循环检查此变量决定是否退出。
 *
 * 注意：当前代码中 TcpServer 使用自己的 running 成员，
 * 此变量主要是预留给信号处理器使用。
 */
volatile sig_atomic_t running = 1;

/**
 * @brief 信号处理函数：收到 SIGINT/SIGTERM 时设置 running 为 0
 * @param signum 信号编号（未使用，C 风格接口要求）
 *
 * 在 signal() 注册后，当用户按下 Ctrl+C (SIGINT) 或
 * 系统发送 SIGTERM 时被调用。
 * 仅设置标志位，不执行复杂操作（信号处理函数中应尽量简单）。
 */
void signalHandler(int) {
    running = 0;
}

int main(){

	/**
	 * 忽略 SIGPIPE 信号
	 *
	 * 当向一个已关闭的 socket 写入数据时，内核会发送 SIGPIPE 信号。
	 * 默认行为是终止进程。这里忽略该信号，让 send() 返回 -1
	 * 并设置 errno=EPIPE，由代码自行处理（避免一个客户端异常断开
	 * 导致整个服务器崩溃）。
	 */
	signal(SIGPIPE, SIG_IGN);


	// ======================== 加载配置 ========================
	Config config;
	if (!config.loadFile("config.ini")) {
        std::cerr << "配置文件加载失败，将使用默认参数\n";
    }

	/**
	 * 从配置文件中读取各项参数，使用默认值作为后备。
	 *
	 * 配置项说明：
	 *   - port：服务器监听端口（默认 8080）
	 *   - threads：线程池工作线程数（默认 4）
	 *   - poll_queueLength：listen() 的 backlog（默认 10）
	 *   - poll_waitTime：epoll_wait 超时时间（默认 10ms）
	 *   - web_root：静态文件根目录（默认 "./resources"）
	 *   - timeout：空闲连接超时秒数（默认 10）
	 */
	int PORT = config.getInt("port", 8080);
	int threads = config.getInt("threads", 4);
	int poll_queueLength = config.getInt("poll_queueLength", 10);
	int poll_waitTime = config.getInt("poll_waitTime", 10);
	WEB_ROOT = config.getString("web_root", "./resources");
	CONNECTION_TIMEOUT = config.getInt("timeout", 10);
	/**
	 * ws_enabled：是否启用 WebSocket 支持
	 * 默认值为 1（启用），设为 0 可禁用 WebSocket 升级功能。
	 * 此变量在 websocket.cpp 中定义，由 http.cpp 在处理连接时读取。
	 */
	g_ws_enabled = config.getInt("ws_enabled", 1) != 0;

	// ======================== 日志系统 ========================
	// 初始化单例日志，以追加模式打开 server.log
	Logger::getInstance().init("./server.log");

	// ======================== 线程池 ========================
	// 创建固定大小的线程池，工作线程用于执行文件 I/O 和响应构造
	ThreadPool pool(threads);
	g_pool = &pool;

	// ======================== 异步响应队列 ========================
	// 初始化 eventfd，用于工作线程向主线程通知响应就绪
	int event_fd = g_responseQueue.init();
	if(event_fd == -1)	return 1;	// eventfd 创建失败，无法继续

	// ======================== TCP 服务器 ========================
	TcpServer server;
	if (!server.init(PORT, poll_queueLength)) return 1;

	// 将 eventfd 注册到 epoll，监听 EPOLLIN 事件
	// 当工作线程向 eventfd 写入数据时，epoll_wait 会被唤醒
	server.addEpollEvent(event_fd, EPOLLIN);

	// 注册信号处理（在事件循环中使用）
	signal(SIGINT, signalHandler);
	signal(SIGTERM, signalHandler);

	// ======================== 启动事件循环 ========================
	// 阻塞调用，直到 stop() 被调用或发生致命错误
	server.start();

	// ======================== 清理 ========================
	// 优雅关闭：停止接受新连接，等待现有连接完成（最多 CONNECTION_TIMEOUT 秒）
	server.shutdown(CONNECTION_TIMEOUT);
    close(event_fd);

    // 停止日志系统：等待后台线程写完剩余的日志
    Logger::getInstance().stop();
    return 0;

}