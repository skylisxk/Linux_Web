#include "utils.h"
#include <unistd.h>      // close(), send()
#include <fcntl.h>       // fcntl()
#include <string>        // std::string, std::to_string
#include <sys/socket.h>

std::string WEB_ROOT = "./resources";

// 设置 fd 为非阻塞模式
// 非阻塞：recv()/accept() 没有数据时立即返回 -1，而不是阻塞等待
void setNonBlocking(int fd) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

// 发送 HTTP 错误响应
void sendError(int fd, int code, const std::string& message) {
    std::string body = "<html><body><h1>" + std::to_string(code)
        + " " + message + "</h1></body></html>";

    std::string response =
        "HTTP/1.1 " + std::to_string(code) + " " + message + "\r\n"
        "Content-Type: text/html\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: close\r\n"
        "\r\n" + body;

    send(fd, response.c_str(), response.size(), 0);
}