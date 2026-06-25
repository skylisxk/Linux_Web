#pragma once
#include <string>

class HttpClient{

public:

    HttpClient() = default;
    ~HttpClient() = default;

    bool connect(const std::string& ip, int port);

    void disconnect();

    std::string get(const std::string& path);

    std::string post(const std::string& path, const std::string& body);

private:

    int sock = -1;
    std::string server_ip;
    int server_port = 0;

    std::string sendRequest(const std::string& request);

    
};