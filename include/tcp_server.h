/**
 * @file    tcp_server.h
 * @brief   TCP 服务器主类（基于 epoll 的事件驱动架构）
 *
 * 本文件定义了 TcpServer 类，是整个 Web 服务器的核心调度器。
 * 它负责：
 *   - 创建 TCP 监听 socket，绑定端口，开始监听
 *   - 使用 epoll 进行 I/O 多路复用，高效管理大量并发连接
 *   - accept 新连接并创建 HttpConnection 实例
 *   - 事件分发：读事件 -> HttpConnection::handleRead()
 *   - 优雅关闭：停止接受新连接，等待现有连接完成
 *
 * 事件循环架构：
 *   main() -> TcpServer::start() -> while(running) {
 *       epoll_wait()           // 等待 I/O 事件（超时 10ms）
 *       tick()                 // 清理超时连接
 *       for each fd:
 *         listen_fd -> accept  // 接受新连接
 *         eventfd   -> processResponse()  // 处理异步响应队列
 *         client_fd -> handleRead()       // 处理 HTTP 请求
 *   }
 *
 * 与其他模块的关系：
 *   - Timer：每次 epoll 迭代调用 tick() 清理空闲连接
 *   - HttpConnection：每个客户端连接的管理单元
 *   - AsyncResponse：通过 eventfd 接收工作线程的响应通知
 *   - ThreadPool：HttpConnection 内部使用，非直接依赖
 */

#pragma once
#include "http.h"
#include <unordered_map>
#include <functional>
#include <cstdint>   // uint32_t

/**
 * @class TcpServer
 * @brief 基于 epoll 的事件驱动 TCP 服务器
 *
 * 不可拷贝，不可赋值。生命周期由 main() 管理：
 *   init() -> start() -> shutdown() -> ~TcpServer()
 *
 * 使用 epoll 水平触发(LT)模式管理所有 fd：
 *   - listen_fd：监听新连接
 *   - event_fd：跨线程异步响应通知
 *   - client_fd：每个客户端连接的读写事件
 */
class TcpServer{

public:

    /** @brief 默认构造函数 */
    TcpServer() = default;

    /** @brief 析构函数关闭 epoll_fd 和 listen_fd */
    ~TcpServer();

    /** @brief 禁止拷贝构造 */
    TcpServer(const TcpServer&) = delete;
    /** @brief 禁止拷贝赋值 */
    TcpServer& operator=(const TcpServer&) = delete;

    /**
     * @brief 初始化服务器：创建 socket、bind、listen、创建 epoll 实例
     * @param port         监听端口号
     * @param queue_length listen() 的 backlog 值
     * @return true 表示初始化成功，false 表示任一步骤失败
     *
     * 初始化流程：
     *   1. socket(AF_INET, SOCK_STREAM, 0) 创建 TCP socket
     *   2. setsockopt(SO_REUSEADDR) 允许端口复用（快速重启）
     *   3. bind() 绑定到 INADDR_ANY:port
     *   4. listen() 开始监听
     *   5. epoll_create1(0) 创建 epoll 实例
     *   6. setNonBlocking(listen_fd) 设置为非阻塞
     *   7. epoll_ctl(EPOLL_CTL_ADD) 将 listen_fd 加入 epoll
     */
    bool init(int port, int queue_length);

    /**
     * @brief 读事件回调类型定义
     * @param fd      触发读事件的文件描述符
     * @param request 读到的数据（预留接口，当前未使用）
     */
    using ReadCallback = std::function<void(int fd, const std::string& request)>;
    /** @brief 设置读事件回调（预留扩展接口） */
    void setReadCallback(const ReadCallback& cb)    {read_callback = cb;}

    /**
     * @brief 启动事件循环（阻塞调用）
     *
     * 进入主事件循环 while(running)：
     *   - epoll_wait(timeout=10ms) 等待事件
     *   - tick() 清理超时连接
     *   - 遍历就绪事件：
     *       listen_fd -> accept 新连接，创建 HttpConnection
     *       event_fd  -> processResponse() 发送异步响应
     *       client_fd -> connections[fd].handleRead()
     *
     * 循环退出条件：running == false 或 epoll_wait 返回致命错误。
     */
    void start();

    /** @brief 设置 running = false，通知事件循环退出 */
    void stop() { running = false;}

    /** @return epoll 实例的文件描述符 */
    int getEpollFD() const { return epoll_fd; };

    /**
     * @brief 添加一个新连接到 connections 哈希表
     * @param fd 客户端文件描述符
     *
     * 使用 emplace 原地构造 HttpConnection(fd)。
     */
    void addConnection(int fd);

    /**
     * @brief 从 connections 中移除一个连接
     * @param fd 要移除的文件描述符
     */
    void removeConnection(int fd);

    /**
     * @brief 处理客户端可读事件
     * @param fd 触发可读事件的客户端 fd
     * @return true 表示连接存活，false 表示需要关闭
     *
     * 查找 connections 中的 HttpConnection 并调用其 handleRead()。
     */
    bool handleClientRead(int fd);

    /**
     * @brief 向 epoll 添加一个文件描述符的监听事件
     * @param fd     要监听的文件描述符
     * @param events 要监听的事件类型（EPOLLIN / EPOLLOUT 等）
     * @return true 表示添加成功
     *
     * 主要用于在 main() 中将 eventfd 加入 epoll 监听。
     */
    bool addEpollEvent(int fd, uint32_t events);

    /**
     * @brief 优雅关闭服务器
     * @param timeout_sec 等待现有连接完成的最大秒数
     *
     * 关闭流程：
     *   1. close(listen_fd)：停止接受新连接
     *   2. 在 timeout_sec 秒内继续处理现有连接的数据
     *   3. 超时后强制清除所有连接
     *
     * 注意：此函数是阻塞的，在 main() 中 start() 返回后调用。
     */
    void shutdown(int timeout_sec);

private:

    /** @brief TCP 监听 socket 的文件描述符 */
    int listen_fd = -1;
    /** @brief epoll 实例的文件描述符 */
    int epoll_fd = -1;
    /** @brief 事件循环运行标志 */
    bool running = true;

    /**
     * @brief 客户端连接哈希表
     *
     * 键：客户端 fd，值：HttpConnection 实例。
     * 使用 unordered_map 支持 O(1) 查找和删除。
     * 连接在此处创建（emplace），handleRead 返回 false 时在此处删除（erase）。
     */
    std::unordered_map<int, HttpConnection> connections;

    /** @brief 可选的读事件回调（预留扩展接口） */
    ReadCallback read_callback;
};