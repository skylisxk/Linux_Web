#include "http_client.h"
#include <iostream>
#include <string>

int main(){

    std::cout << "===== HTTP 测试客户端 =====\n";
    std::cout << "输入请求路径，或 quit 退出\n\n";

    HttpClient client;

    if (!client.connect("127.0.0.1", 8080)) {
        std::cerr << "无法连接服务器\n";
        return 1;
    }
    
    std::string line;

    while(1){

        std::cout << "> ";
        std::getline(std::cin, line);

        if (line.empty()) continue;
        if (line == "quit" || line == "exit") break;

        // GET 请求
        std::string response = client.get(line);

        std::cout << "\n--- 响应 ---\n";
        std::cout << response << "\n";
        std::cout << "-------------\n\n";
    }

    std::cout << "客户端已退出\n";
    return 0;
}