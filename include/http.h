#pragma once
#include <string>
#include <unordered_map>
#include <sys/types.h>

// 前置声明
class ThreadPool;

static constexpr size_t MAX_HEADER_SIZE = 8192;  // 请求头最大 8KB

extern std::unordered_map<std::string, std::string> mime_types;

// 从原始 HTTP 请求中解析出 方法、URL、HTTP 版本
// 返回 true 表示解析成功
bool parseRequestLine(const std::string& request,
                      std::string& method,
                      std::string& url,
                      std::string& version);

// 根据 URL 获取文件路径，并进行安全检查
// 成功返回 true，同时通过 file_path 传出真实路径
bool getFilePath(const std::string& url, std::string& file_path);

// 根据文件扩展名获取 MIME 类型
std::string getMimeType(const std::string& file_path);

// 发送 HTTP 响应头
void sendResponseHead(int fd, int code, const std::string& content_type, off_t content_length);

// 将文件内容通过 fd 发送给客户端（使用 mmap 提高性能）
// 成功返回 true
bool sendFile(int fd, const std::string& file_path, off_t file_size);

// 在线程池工作线程中执行：读取文件内容、构造完整响应、放入发送队列
void generateGetResponse(int fd, const std::string& url, const std::string& client_ip, 
    const std::string& range, bool send_body);

// 生成目录列表的 HTML 页面
std::string generateDirectoryListing(const std::string& dir_path, const std::string& url);

// keep-alive连接
class HttpConnection{

public:
    
    explicit HttpConnection(int fd);
    ~HttpConnection();

    // 返回 true 表示连接仍然存活，返回 false 表示需要关闭
    bool handleRead();

    // 获取连接的fd
    int getFd() const {return fd;};

    // 刷新该连接的定时器（收到新数据时调用）
    void refreshTimer();

    // 设置客户端 IP（accept 后由 main 调用）
    void setClientIP(const std::string& ip) { client_ip = ip; }

private:

    int fd;
    std::string read_buffer;
    // Keep-Alive 状态标记：发送失败后置为 true，下次 handleRead 返回 false 关闭连接
    bool close_after_write = false;
    // 客户端 IP 地址（用于访问日志）
    std::string client_ip;

    // 尝试从 read_buffer 中解析出一个完整的 HTTP 请求
    bool tryParseRequest(std::string& method,
                         std::string& url,
                         std::string& version,
                        int& content_length);

    // 处理一个完整的 HTTP 请求
    void processRequest(const std::string& method,
                        const std::string& url,
                        const std::string& version,
                        int content_length);

    // 处理 GET 请求
    void handleGET(const std::string& url);

    // 返回 true 表示成功读取了完整的 body
    bool tryParseBody(int content_length, std::string& body);

    // 处理 POST 请求
    void handlePOST(const std::string& url, const std::string& body);

    // 处理head请求
    void handleHEAD(const std::string& url);    

    // 处理 /favicon.ico 请求，若无图标则返回 204 No Content
    void handleFavicon();

    // Range头部值，断点续传
    std::string range_header;
};