/**
 * @file    tcp_server.cpp
 * @brief   TCP 服务器实现（基于 epoll 的事件驱动架构，含 WebSocket 支持）
 *
 * 本文件实现了 TcpServer 类的所有方法：
 *   - init()：创建 socket、bind、listen、创建 epoll 实例
 *   - start()：主事件循环（epoll_wait + 事件分发 + WebSocket 清理）
 *   - shutdown()：优雅关闭（等待现有连接完成，含 WebSocket 清理）
 *   - addConnection/removeConnection：连接管理
 *   - handleClientRead：委托给 HttpConnection
 *   - addEpollEvent：向 epoll 注册监听事件
 *
 * epoll 事件循环架构：
 * @code
 * while(running) {
 *     epoll_wait(timeout=10ms)    // 等待 I/O 事件
 *     tick()                      // 清理超时连接
 *     for each ready fd:
 *         listen_fd?  -> accept 新连接
 *         event_fd?   -> processResponse() 发送异步响应
 *         client_fd?  -> handleRead() 处理 HTTP/WebSocket 数据
 *                        返回 false -> WebSocketManager.removeConnection + erase
 * }
 * @endcode
 *
 * 模块交互：
 *   - Timer：每次事件迭代调用 tick() 清理空闲连接
 *   - HttpConnection：管理每个客户端的 HTTP/WebSocket 处理
 *   - AsyncResponse：通过 eventfd 处理工作线程的异步响应
 *   - WebSocketManager：连接关闭时同步清理 WebSocket 状态
 *   - Logger：记录连接事件
 */

#include "tcp_server.h"
#include "utils.h"
#include "timer.h"
#include "logger.h"
#include "async_response.h"
#include "websocket.h"      // WebSocketManager：连接关闭时清理 WebSocket 状态
#include <iostream>
#include <unistd.h>          // close()
#include <sys/socket.h>      // socket(), bind(), listen(), accept()
#include <netinet/in.h>      // sockaddr_in, INADDR_ANY, htons()
#include <sys/epoll.h>       // epoll_create1(), epoll_ctl(), epoll_wait()
#include <arpa/inet.h>       // inet_ntop()
#include <csignal>

/**
 * @brief 析构函数：关闭 epoll 实例和监听 socket
 *
 * 注意：不直接关闭客户端连接（由 HttpConnection 析构处理）。
 * 仅释放服务器自身资源。
 */
TcpServer::~TcpServer(){

    close(epoll_fd);
    close(listen_fd);

}

/**
 * @brief 初始化 TCP 服务器
 * @param port         监听端口号
 * @param queue_length listen() 的 backlog（等待 accept 队列的最大长度）
 * @return true 初始化成功，false 任一步骤失败
 *
 * 完整流程：
 *   1. socket(AF_INET, SOCK_STREAM, 0)：创建 IPv4 TCP socket
 *   2. setsockopt(SO_REUSEADDR)：允许端口复用（快速重启）
 *   3. bind(INADDR_ANY, port)：绑定到所有网络接口
 *   4. listen(queue_length)：开始监听
 *   5. epoll_create1(0)：创建 epoll 实例
 *   6. setNonBlocking(listen_fd)：设为非阻塞
 *   7. epoll_ctl(EPOLL_CTL_ADD, listen_fd, EPOLLIN)：注册监听
 *   8. LOG 记录启动信息
 */
bool TcpServer::init(int port, int queue_length){

    // 创建 TCP 流式 socket（AF_INET=IPv4, SOCK_STREAM=TCP）
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd == -1) {
        std::cerr << "socket 创建失败\n";
        return false;
    }

    /**
     * SO_REUSEADDR：允许在 TIME_WAIT 状态的端口上重新绑定
     *
     * 意义：服务器重启时，之前的连接可能处于 TIME_WAIT（TCP 四次挥手最后阶段），
     * 默认情况下无法立即绑定同一端口。此选项允许忽略 TIME_WAIT 快速重启。
     */
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // 配置绑定地址结构
    sockaddr_in addr{};

    addr.sin_family = AF_INET;           // IPv4
    addr.sin_addr.s_addr = INADDR_ANY;   // 绑定到所有网络接口（0.0.0.0）
    addr.sin_port = htons(port);         // 主机字节序 -> 网络字节序（大端）

    // 绑定 socket 到指定地址和端口
    if(bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) == -1){
        std::cerr << "bind 失败\n";
        return false;
    }

    /**
     * listen() 将 socket 设为被动模式
     * queue_length (backlog)：内核维护的未完成连接队列最大长度。
     * 超出 backlog 的新连接将被拒绝。
     */
    if(listen(listen_fd, queue_length) == -1){
        std::cerr << "listen 失败\n";
        return false;
    }

    /**
     * epoll_create1(0) 创建 epoll 实例
     *
     * epoll 是 Linux 特有的高性能 I/O 多路复用：
     *   - O(1) 事件添加/删除（基于红黑树）
     *   - 只返回就绪事件（无需遍历全部 fd）
     *   - 这里使用默认的 LT（水平触发）模式
     */
    epoll_fd = epoll_create1(0);
    if (epoll_fd == -1) {
        std::cerr << "epoll 创建失败\n";
        return false;
    }

    // 将 listen_fd 设为非阻塞（epoll 配合非阻塞 I/O 的标准实践）
    setNonBlocking(listen_fd);

    // 将 listen_fd 注册到 epoll，监听 EPOLLIN（新连接到达时触发）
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

/**
 * @brief 启动主事件循环（阻塞调用）
 *
 * 核心调度循环，不会返回直到 running 被设为 false 或发生致命错误。
 *
 * 每次迭代流程：
 *   1. epoll_wait(timeout=10ms)：等待 I/O 事件
 *      - 10ms 超时确保 tick() 及时检查超时连接
 *   2. EINTR 检查：被信号中断时 continue
 *   3. tick()：遍历定时器堆，清理所有超时连接
 *   4. 遍历就绪事件：
 *      a. fd == listen_fd：新连接 -> accept + 创建 HttpConnection
 *      b. connections 中找不到 fd：eventfd -> processResponse()
 *      c. 已知客户端 fd -> handleRead()
 *         返回 false -> WebSocketManager.removeConnection() + erase
 */
void TcpServer::start(){

    const int MAX_EVENTS = 64;   // 每次 epoll_wait 最多返回的事件数
    epoll_event events[MAX_EVENTS];   // 就绪事件数组

    while(running){

        /**
         * epoll_wait 参数：
         *   epoll_fd：epoll 实例
         *   events：输出数组
         *   MAX_EVENTS：最大事件数
         *   10：超时 10ms（确保 tick() 即使无事件也能定期检查）
         */
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 10);

        if(nfds < 0){
            // EINTR：被信号中断，非错误，continue 继续
            if (errno == EINTR)     continue;
            break;   // 其他致命错误，退出循环
        }

        /**
         * 清理超时连接
         *
         * tick() 每次迭代都调用，即使没有网络事件也能每 10ms 检查一次。
         * 超时精度 ≈ epoll_wait 超时时间(10ms) + 处理开销。
         */
        tick();

        // 遍历所有就绪事件
        for(int i = 0; i < nfds; i++){

            int fd = events[i].data.fd;   // 触发事件的文件描述符

            // ==================== 分支 1：新连接 ====================
            if(fd == listen_fd){

                sockaddr_in client_addr{};   // 存储客户端地址
                socklen_t client_len = sizeof(client_addr);

                /**
                 * accept 接受新连接
                 *
                 * listen_fd 为非阻塞，accept 不会阻塞。
                 * 无待处理连接时返回 -1 并设置 errno=EAGAIN。
                 */
                int client_fd = accept(listen_fd, (sockaddr*)&client_addr, &client_len);

                if (client_fd == -1) {
                    // EAGAIN/EWOULDBLOCK：无待处理连接（非阻塞下正常行为）
                    if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
                    if (!running) break;   // 服务器正在关闭
                    continue;
                }

                // 设置客户端 socket 为非阻塞
                setNonBlocking(client_fd);

                /**
                 * inet_ntop：将二进制 IP 地址转换为点分十进制字符串
                 * INET_ADDRSTRLEN：IPv4 地址字符串最大长度（含 '\0'）
                 */
                char client_ip[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));

                // 将客户端 fd 注册到 epoll，监听可读事件
                epoll_event ev{};
                ev.events = EPOLLIN;
                ev.data.fd = client_fd;
                epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &ev);

                /**
                 * emplace 原地构造 HttpConnection(client_fd)
                 * 返回 pair<iterator, bool>，C++17 结构化绑定获取迭代器。
                 * 设置客户端 IP 后用于访问日志记录。
                 */
                auto [it, _] = connections.emplace(client_fd, client_fd);
                it->second.setClientIP(client_ip);

                LOG("新连接 fd=" + std::to_string(client_fd) + " IP=" + client_ip);
            }

            // ==================== 分支 2：异步响应通知 ====================
            /**
             * fd 不在连接表中 -> 只能是 eventfd
             *
             * 当前设计中，只有三种 fd 注册到 epoll：
             *   listen_fd（已在上分支处理）、eventfd、client_fd
             * 因此不在 connections 中的 fd 必然是 eventfd。
             *
             * processResponse() 从全局响应队列取出所有待发任务并发送。
             */
            else if(connections.find(fd) == connections.end()){

                // eventfd：工作线程通知有响应待发送
                processResponse();
            }

            // ==================== 分支 3：客户端数据 ====================
            else{

                auto it = connections.find(fd);

                /**
                 * handleRead() 处理 HTTP 请求或 WebSocket 帧
                 * 返回 true：连接存活
                 * 返回 false：需要关闭（客户端断开、协议错误、超时等）
                 */
                bool alive = it->second.handleRead();
                if(!alive){
                    /**
                     * 连接关闭时的清理工作：
                     *   1. WebSocketManager.removeConnection(fd)
                     *      如果是 WebSocket 连接，从全局管理器中移除
                     *      （防止管理器中残留已关闭的连接引用）
                     *   2. connections.erase(it)
                     *      触发 HttpConnection 析构 -> close(fd)
                     *      close 会自动将该 fd 从 epoll 中移除
                     */
                    WebSocketManager::getInstance().removeConnection(fd);
                    connections.erase(it);
                }
            }
        }
    }
}

/**
 * @brief 添加一个新连接到 connections 哈希表
 * @param fd 客户端文件描述符
 *
 * emplace 原地构造 HttpConnection(fd)，键和值均为 fd。
 * 如果 fd 已存在，emplace 不覆盖（返回 false），无副所用。
 */
void TcpServer::addConnection(int fd){

    connections.emplace(fd, fd);
}

/**
 * @brief 从 connections 中移除一个连接
 * @param fd 要移除的客户端文件描述符
 *
 * 执行两步操作：
 *   1. WebSocketManager.removeConnection(fd)：清理 WebSocket 状态
 *      （如果是普通 HTTP 连接，removeConnection 通常是无操作）
 *   2. connections.erase(fd)：触发 HttpConnection 析构 -> close(fd)
 */
void TcpServer::removeConnection(int fd){

    connections.erase(fd);
    // 同时从 WebSocket 管理器中移除（如果是 WebSocket 连接）
    // 如果是普通 HTTP 连接，removeConnection 通常是无操作
    WebSocketManager::getInstance().removeConnection(fd);

}

/**
 * @brief 处理客户端可读事件（委托给 HttpConnection）
 * @param fd 触发可读事件的客户端 fd
 * @return true 连接存活，false 需要关闭
 *
 * 查找 connections 表中的 HttpConnection 并调用其 handleRead()。
 * 如果 fd 不在表中，返回 false。
 */
bool TcpServer::handleClientRead(int fd){

    auto it = connections.find(fd);
    if (it == connections.end()) return false;
    return it->second.handleRead();
}

/**
 * @brief 向 epoll 添加一个文件描述符的监听事件
 * @param fd     要监听的文件描述符
 * @param events 事件掩码（如 EPOLLIN、EPOLLOUT）
 * @return true 添加成功，false 失败
 *
 * 主要用于 main.cpp 中将 eventfd 注册到 epoll。
 */
bool TcpServer::addEpollEvent(int fd, uint32_t events){

    epoll_event ev{};
    ev.events = events;
    ev.data.fd = fd;

    return epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev) != -1;
}


/**
 * @brief 优雅关闭服务器
 * @param timeout_sec 等待现有连接完成的最大秒数
 *
 * 关闭流程分为两个阶段：
 *
 * 阶段 1：停止接受新连接
 *   - close(listen_fd) 关闭监听 socket
 *   - 新连接请求将被内核拒绝（发送 RST 或不响应 SYN）
 *
 * 阶段 2：等待现有连接完成（最多 timeout_sec 秒）
 *   - 继续运行事件循环处理现有连接数据
 *   - 每次 epoll_wait(timeout=100ms)
 *   - 检查经过时间，超时后强制执行：
 *     * connections.clear() 清空所有连接
 *     * 触发所有 HttpConnection 析构（close(fd)）
 *     * break 退出循环
 *
 * 设计考量：
 *   使用 steady_clock（单调时钟）确保不受系统时间调整影响。
 *   连接关闭时同步清理 WebSocketManager 中的注册记录。
 */
void TcpServer::shutdown(int timeout_sec){

    std::cout << "正在关闭服务器..." << std::endl;

    /**
     * 关闭监听 socket：立即停止接受新连接
     *
     * 已 accept 的连接不受影响（TCP 全双工连接独立于监听 socket）。
     */
    close(listen_fd);
    std::cout << "等待现有连接完成（最多 " << timeout_sec << "秒）..." << std::endl;

    const int MAX_EVENTS = 64;
    epoll_event events[MAX_EVENTS];

    // 记录关闭开始时间（使用单调时钟，不受系统时间调整影响）
    auto shutdown_start = std::chrono::steady_clock::now();

    /**
     * 等待所有现有连接自然关闭
     *
     * 继续处理 epoll 事件，让连接有机会：
     *   - 完成正在进行的 HTTP 响应发送
     *   - 接收客户端的 FIN 关闭信号
     *   - 自然超时或主动关闭
     */
    while(!connections.empty()){

        // 100ms 超时：比正常运行时更长，不需要高响应性
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 100);

        if(nfds > 0){

            for(int i = 0; i < nfds; i++){

                int fd = events[i].data.fd;
                auto it = connections.find(fd);

                if(it != connections.end()){

                    bool alive = it->second.handleRead();
                    if(!alive) {
                        /**
                         * 连接关闭时同步清理：
                         *   1. WebSocketManager.removeConnection(fd)
                         *      清理 WebSocket 注册（如果是 WebSocket 连接）
                         *   2. connections.erase(it)
                         *      触发 HttpConnection 析构 -> close(fd)
                         */
                        WebSocketManager::getInstance().removeConnection(fd);
                        connections.erase(it);
                    }
                }
            }
        }

        /**
         * 超时检测
         *
         * 计算从 shutdown_start 到现在的经过时间。
         * 超过 timeout_sec 秒后强制终止所有连接：
         *   - connections.clear() 清空哈希表
         *   - 触发所有 HttpConnection 析构 -> close(fd)
         */
        auto elapsed = std::chrono::steady_clock::now() - shutdown_start;

        if (std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() > timeout_sec) {
            std::cout << "强制关闭所有连接" << std::endl;
            // clear 会触发所有 HttpConnection 析构
            connections.clear();
            break;
        }


    }
    std::cout << "服务器已关闭" << std::endl;
}