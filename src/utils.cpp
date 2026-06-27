/**
 * @file    utils.cpp
 * @brief   通用工具函数实现
 *
 * 本文件实现了跨模块使用的通用工具函数：
 *   - setNonBlocking：设置 fd 为非阻塞模式
 *   - sendError：发送 HTTP 错误响应（优先使用自定义错误页面）
 *   - sendAll：确保完整发送所有数据（处理 TCP 部分发送问题）
 *
 * 另外定义了全局变量 WEB_ROOT 的默认值。
 * WEB_ROOT 会在 main.cpp 加载配置后被覆盖。
 *
 * 架构位置：基础工具层，被 http.cpp、tcp_server.cpp 等模块调用。
 */

#include "utils.h"
#include <unistd.h>      // close(), send()
#include <fcntl.h>       // fcntl()
#include <string>        // std::string, std::to_string
#include <sys/socket.h>  // ::send()
#include <sys/stat.h>    // stat()
#include <sys/mman.h>    // mmap(), munmap()

/**
 * @brief Web 服务静态文件根目录（默认值）
 *
 * 默认为 "./resources"，启动时 main.cpp 通过配置文件的值覆盖。
 * 所有 URL 到文件系统的映射以此目录为根。
 */
std::string WEB_ROOT = "./resources";

/**
 * @brief 设置 fd 为非阻塞模式
 * @param fd 要设置的文件描述符
 *
 * 通过 fcntl 获取当前标志位，添加 O_NONBLOCK 后写回。
 * 非阻塞模式下：
 *   - recv()/accept() 没有数据时立即返回 -1（errno=EAGAIN/EWOULDBLOCK）
 *   - send() 缓冲区满时立即返回 -1（errno=EAGAIN/EWOULDBLOCK）
 *
 * 这是 epoll 边沿触发(ET)和水平触发(LT)模式的共同前提。
 */
void setNonBlocking(int fd) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

/**
 * @brief 发送 HTTP 错误响应
 * @param fd      客户端连接的文件描述符
 * @param code    HTTP 状态码（如 404, 500）
 * @param message HTTP 状态消息（如 "Not Found"）
 *
 * 响应策略（优先级从高到低）：
 *   1. 如果 WEB_ROOT/{code}.html 文件存在且为普通文件：
 *      使用 mmap 映射自定义错误页面，发送该文件内容
 *   2. 回退方案：发送简单的内嵌 HTML 错误页面
 *
 * mmap 生命周期说明：
 *   - mmap() 将文件映射到进程地址空间
 *   - 映射后立即 close(fd)，映射仍然有效
 *   - sendAll() 发送映射区域的数据（零拷贝）
 *   - munmap() 解除映射，释放虚拟内存
 *
 * 注意：此函数在主线程中同步调用，会阻塞事件循环。
 * 仅用于错误响应（非热路径，频率低）。
 */
void sendError(int fd, int code, const std::string& message) {

    // 构造自定义错误页面路径：WEB_ROOT/{code}.html
    std::string custom_path = WEB_ROOT + "/" + std::to_string(code) + ".html";

    struct stat file_stat;
    // 检查自定义错误页面是否存在且为普通文件（非目录、非符号链接等）
    if (stat(custom_path.c_str(), &file_stat) == 0 && S_ISREG(file_stat.st_mode)){

        // 打开自定义错误页面文件
        int src_fd = open(custom_path.c_str(), O_RDONLY);

        if (src_fd >= 0) {

            /**
             * mmap 参数说明：
             *   nullptr  - 让内核选择映射地址
             *   size     - 映射文件大小
             *   PROT_READ - 只读权限
             *   MAP_PRIVATE - 写时复制（实际上只读，不写回文件）
             *   src_fd   - 要映射的文件描述符
             *   0        - 从文件开头开始映射
             */
            void* addr = mmap(nullptr, file_stat.st_size, PROT_READ, MAP_PRIVATE, src_fd, 0);
            close(src_fd);   // 映射完成后文件描述符可以安全关闭

            if (addr != MAP_FAILED) {
                // 构造 HTTP 响应头（状态码 + 消息 + Content-Type + Content-Length）
                std::string head =
                    "HTTP/1.1 " + std::to_string(code) + " " + message + "\r\n"
                    "Content-Type: text/html\r\n"
                    "Content-Length: " + std::to_string(file_stat.st_size) + "\r\n"
                    "Connection: keep-alive\r\n"
                    "\r\n";

                // 先发送响应头，再发送文件内容
                sendAll(fd, head.c_str(), head.size());
                sendAll(fd, static_cast<const char*>(addr), file_stat.st_size);
                munmap(addr, file_stat.st_size);   // 解除内存映射

                return;
            }
        }
    }

    /**
     * 回退方案：发送简单的 HTML 错误页面（内嵌在代码中）
     * 格式：<html><body><h1>CODE MESSAGE</h1></body></html>
     */
    std::string body = "<html><body><h1>" + std::to_string(code) + " " + message + "</h1></body></html>";
    std::string response =
        "HTTP/1.1 " + std::to_string(code) + " " + message + "\r\n"
        "Content-Type: text/html\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: keep-alive\r\n"
        "\r\n" + body;   // 头部和正文拼接成完整响应

    sendAll(fd, response.c_str(), response.size());
}

/**
 * @brief 确保发送全部数据，应对 send() 可能只发一部分的情况
 * @param fd   目标文件描述符
 * @param data 要发送的数据缓冲区起始地址
 * @param len  要发送的字节总数
 * @return true 全部发送成功，false 发送过程中出错或对方关闭连接
 *
 * TCP 的 send() 函数在非阻塞模式下可能只发送部分数据
 * （返回已发送字节数 < 请求发送字节数）。
 * 本函数通过 while 循环持续发送剩余数据直到完成。
 *
 * 循环逻辑：
 *   - 每次 send(data + total, len - total)：从已发位置继续
 *   - n <= 0：发送失败（n==0 对方关闭，n<0 出错），返回 false
 *   - total += n：累计已发送字节数
 *   - total == len：全部发送完成，返回 true
 *
 * 使用 ::send 确保调用 C 库的 send 而非其他同名函数。
 */
bool sendAll(int fd, const char* data, size_t len){

    size_t total = 0;   // 已发送的字节数

    while(total < len){

        // 从 data+total 位置开始发送剩余 (len-total) 字节
        ssize_t n = ::send(fd, data+total, len-total, 0);

        if (n <= 0) {
            // n == 0：对方关闭连接（TCP FIN）
            // n < 0：发送出错（errno 可能为 EPIPE/EAGAIN/ECONNRESET 等）
            return false;
        }

        total += n;   // 累计已发送字节数
    }

    return true;   // 所有数据发送完毕
}