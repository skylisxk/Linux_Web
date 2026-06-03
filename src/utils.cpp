#include "utils.h"
#include <unistd.h>      // close(), send()
#include <fcntl.h>       // fcntl()
#include <string>        // std::string, std::to_string
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/mman.h>

std::string WEB_ROOT = "./resources";

// 设置 fd 为非阻塞模式
// 非阻塞：recv()/accept() 没有数据时立即返回 -1，而不是阻塞等待
void setNonBlocking(int fd) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

// 发送 HTTP 错误响应
void sendError(int fd, int code, const std::string& message) {
    
    std::string custom_path = WEB_ROOT + "/" + std::to_string(code) + ".html";

    struct stat file_stat;
    // 检查自定义错误页面是否存在且为普通文件
    if (stat(custom_path.c_str(), &file_stat) == 0 && S_ISREG(file_stat.st_mode)){

        int src_fd = open(custom_path.c_str(), O_RDONLY);

        if (src_fd >= 0) {

            void* addr = mmap(nullptr, file_stat.st_size, PROT_READ, MAP_PRIVATE, src_fd, 0);
            close(src_fd);
            if (addr != MAP_FAILED) {
                // 构造响应头
                std::string head = 
                    "HTTP/1.1 " + std::to_string(code) + " " + message + "\r\n"
                    "Content-Type: text/html\r\n"
                    "Content-Length: " + std::to_string(file_stat.st_size) + "\r\n"
                    "Connection: keep-alive\r\n"
                    "\r\n";

                sendAll(fd, head.c_str(), head.size());
                sendAll(fd, static_cast<const char*>(addr), file_stat.st_size);
                munmap(addr, file_stat.st_size);

                return;
            }
        }
    }

    std::string body = "<html><body><h1>" + std::to_string(code) + " " + message + "</h1></body></html>";
    std::string response =
        "HTTP/1.1 " + std::to_string(code) + " " + message + "\r\n"
        "Content-Type: text/html\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: keep-alive\r\n"
        "\r\n" + body;

    sendAll(fd, response.c_str(), response.size());
}

// 确保发送全部数据，应对 send() 可能只发一部分的情况
bool sendAll(int fd, const char* data, size_t len){

    size_t total = 0;

    while(total < len){

        // 发送total后，总发送量就减少total
        ssize_t n = ::send(fd, data+total, len-total, 0);

        if (n <= 0) {
            // n == 0：对方关闭连接；n < 0：出错
            return false;
        }

        total += n;
    }

    return true;
}