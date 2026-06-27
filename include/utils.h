/**
 * @file    utils.h
 * @brief   Web 服务器通用工具函数声明
 *
 * 本文件声明了服务器中各处使用的通用工具函数和常量：
 *   - BUFFER_SIZE：读缓冲区大小常量
 *   - WEB_ROOT：Web 服务静态文件根目录（可被配置文件覆盖）
 *   - setNonBlocking：将 fd 设置为非阻塞模式
 *   - sendError：向客户端发送 HTTP 错误响应
 *   - sendAll：确保完整发送指定长度的数据
 *
 * 这些函数被 http.cpp、tcp_server.cpp 等模块广泛使用。
 */

#pragma once

#include <string>

// const int PORT = 8080;  // 端口号由配置文件决定，此处注释保留作参考

/** @brief 读缓冲区大小（字节），用于 recv 调用 */
const int BUFFER_SIZE = 4096;

/**
 * @brief Web 服务静态文件根目录
 *
 * 默认为 "./resources"，启动时由 main.cpp 通过配置文件覆盖。
 * 所有 URL 映射到文件系统路径时，都以该目录为根。
 */
extern std::string WEB_ROOT;

/**
 * @brief 将文件描述符设置为非阻塞模式
 * @param fd 要设置的文件描述符
 *
 * 非阻塞模式下，recv()/accept() 在无数据时立即返回 -1（errno=EAGAIN），
 * 而不是阻塞等待。这是 epoll 边沿触发(ET)模式工作的前提。
 * 实现：fcntl(fd, F_SETFL, flags | O_NONBLOCK)
 */
void setNonBlocking(int fd);

/**
 * @brief 向客户端发送 HTTP 错误响应
 * @param fd      客户端连接的文件描述符
 * @param code    HTTP 状态码（如 404, 500）
 * @param message HTTP 状态消息（如 "Not Found"）
 *
 * 优先查找 WEB_ROOT/{code}.html 作为自定义错误页面；
 * 若文件存在，用 mmap 映射后发送；否则发送简单的内嵌 HTML 错误页面。
 * 注意：此函数在主线程中同步执行，会阻塞事件循环。
 */
void sendError(int fd, int code, const std::string& message);

/**
 * @brief 确保完整发送指定长度的数据
 * @param fd   目标文件描述符
 * @param data 要发送的数据缓冲区起始地址
 * @param len  要发送的字节总数
 * @return true 表示全部数据发送成功，false 表示发送过程中出错或对方关闭连接
 *
 * TCP 的 send() 可能只发送部分数据，本函数通过 while 循环确保
 * 所有数据都被发送出去。发送失败时返回 false。
 */
bool sendAll(int fd, const char* data, size_t len);