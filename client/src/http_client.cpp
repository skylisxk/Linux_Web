#include "http_client.h"
#include <iostream>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <cstring>

bool HttpClient::connect(const std::string& ip, int port){

    server_ip = ip;
    server_port = port;

    sock = socket(AF_INET, SOCK_STREAM, 0);
    if(sock == -1){
        std::cerr << "socket 创建失败\n";
        return false;
    }

    // 设置服务器地址
    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(server_port);

    inet_pton(AF_INET, server_ip.c_str(), &server_addr.sin_addr);

    if(::connect(sock, (sockaddr*)&server_addr, sizeof(server_addr)) == -1){
        std::cerr << "连接服务器失败\n";
        close(sock);
        sock = -1;
        return false;
    }

    std::cout << "已连接到 " << server_ip << ":" << server_port << "\n";
    return true;
}

void HttpClient::disconnect(){

    if(sock >= 0){

        close(sock);
        sock = -1;
        std::cout << "连接已断开\n";

    }
}

std::string HttpClient::get(const std::string& path){

    // 路径以 / 开头
    std::string p = (path.empty() || path[0] != '/') ? "/" + path : path;

    std::string request = "GET " + p + " HTTP/1.1\r\n"
                            "Host: " + server_ip + ":" + std::to_string(server_port) + "\r\n"
                            "Connection: close\r\n"
                            "\r\n";
    
    return sendRequest(request);
}

std::string HttpClient::post(const std::string& path, const std::string& body){

    std::string p = (path.empty() || path[0] != '/') ? "/" + path : path;

    std::string request = "POST " + p + " HTTP/1.1\r\n"
                            "Host: " + server_ip + ":" + std::to_string(server_port) + "\r\n"
                            "Content-Type: application/x-www-form-urlencoded\r\n"
                            "Content-Length: " + std::to_string(body.size()) + "\r\n"
                            "Connection: close\r\n"
                            "\r\n" + body;

    return sendRequest(request);

}

std::string HttpClient::sendRequest(const std::string& request){

    if (sock < 0) {
        std::cerr << "未连接服务器\n";
        return "";
    }

    ssize_t sent = ::send(sock, request.c_str(), request.size(), 0);
    if (sent == -1) {
        std::cerr << "发送请求失败\n";
        disconnect();
        return "";
    }

    //接收响应
    std::string response;
    char buffer[4096];

    while(1){

        ssize_t n = recv(sock, buffer, sizeof(buffer)-1, 0);

        if(n <= 0)   break;

        buffer[n] = '\0';

        response += buffer;
    }

    disconnect();

    return response;
}