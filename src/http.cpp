#include "http.h"
#include "utils.h"
#include <sys/stat.h>    // stat()
#include <sys/mman.h>    // mmap(), munmap()
#include <fcntl.h>       // open()
#include <unistd.h>      // close()
#include "logger.h"
#include <sstream>       // std::istringstream
#include <iostream>
#include <sys/socket.h>
#include "timer.h"

// 根据文件扩展名返回对应的 Content-Type
std::unordered_map<std::string, std::string> mime_types = {
	{".html", "text/html"},
	{".htm", "text/html"},
	{".css", "text/css"},
    {".js", "application/javascript"},
    {".jpg", "image/jpeg"},
    {".jpeg", "image/jpeg"},
    {".png", "image/png"},
    {".gif", "image/gif"},
    {".txt", "text/plain"},
    {".ico", "image/x-icon"}
};

// 从 raw HTTP 请求中解析出方法、URL 和 HTTP 版本
bool parseRequestLine(const std::string& request,std::string& method,
					std::string& url,std::string& version)
{
	// 找到第一行结束的位置（\r\n）
	size_t pos = request.find("\r\n");
	// 如果查找失败
	if(pos == std::string::npos){
		return false;
	}

	std::string request_line = request.substr(0, pos);
	std::istringstream iss(request_line);

	//读取get, index.html, HTTP/1.1
	iss >> method >> url >> version;

	return !method.empty() && !url.empty() && !version.empty();
	
}

// 根据 URL 获取文件路径，并进行安全检查
bool getFilePath(const std::string& url, std::string& file_path){

	// 首页
	std::string safe_url = (url == "/") ? "/index.html" : url;
	// 检查 ".."
    if (safe_url.find("..") != std::string::npos) return false;

	file_path = WEB_ROOT + safe_url;

	return true;
}

// 根据文件扩展名获取 MIME 类型
std::string getMimeType(const std::string& file_path){

	// 截取扩展名
	size_t dot = file_path.rfind('.');
	if(dot == std::string::npos){
		return "application/octet-stream";
	}

	std::string suffix = file_path.substr(dot);
	auto it = mime_types.find(suffix);

	return (it != mime_types.end()) ? it->second : "application/octet-stream"; 
}

// 将文件内容通过 fd 发送给客户端（使用 mmap 提高性能）, off_t是long int
bool sendFile(int fd, const std::string& file_path, off_t file_size){

	// 打开文件
	int src_fd = open(file_path.c_str(), O_RDONLY);
	if(src_fd < 0){
		return false;
	}

	// 将文件内容映射到内存，返回映射区域的起始地址
	// 参数：映射的内存地址（不指定地址，让内核选）， 文件的大小， 只读， 不写回， 要映射的文件描述符， 从头开始映射
	void * file_addr = mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, src_fd, 0);

	//映射完成，关闭fd
	close(src_fd);

	if(file_addr == MAP_FAILED){
		return false;
	}

	// 发送响应头
	sendResponseHead(fd, 200, getMimeType(file_path), file_size);
	// 发送文件内容
	send(fd, static_cast<const char*>(file_addr), file_size, 0);

	// 解除映射
	munmap(file_addr, file_size);
	
	return true;
}

// 发送http响应头
void sendResponseHead(int fd, int code, const std::string& content_type, off_t content_length){
	
	static std::unordered_map<int, std::string> status_msg = {
		{200, "OK"},
        {400, "Bad Request"},
        {403, "Forbidden"},
        {404, "Not Found"},
        {405, "Method Not Allowed"},
        {500, "Internal Server Error"}
	};

	std::string msg = status_msg.count(code) ? status_msg[code] : "Unkown";

	std::string head =
        "HTTP/1.1 " + std::to_string(code) + " " + msg + "\r\n"
        "Content-Type: " + content_type + "\r\n"
        "Content-Length: " + std::to_string(content_length) + "\r\n"
        "Connection: keep-alive\r\n"
        "\r\n";

		send(fd, head.c_str(), head.size(), 0);
}


/* ----------------------HTTPCONNECTION ------------------------ */
HttpConnection::HttpConnection(int fd){
	this->fd = fd;
}

HttpConnection::~HttpConnection(){

	if(fd >= 0){
		close(fd);
	}
}

void HttpConnection::refreshTimer(){
    addTimer(fd);
}

bool HttpConnection::handleRead(){

	char buf[4096];
	ssize_t n = recv(fd, buf, sizeof(buf)-1, 0);

	if (n <= 0) {
        return false;   // 客户端关闭连接
    }

	read_buffer.append(buf, n);
	refreshTimer();

	while(1){

		std::string method, url, version;
		// 没有一个完整的请求，等下次 recv
		if (!tryParseRequest(method, url, version)) {
            break;   
        }

		LOG("请求 fd=" + std::to_string(fd) + " " + url);
        std::cout << "处理请求: " << method << " " << url << std::endl;

        processRequest(method, url, version);
	}

	return true;
}

bool HttpConnection::tryParseRequest(std::string& method, std::string& url, std::string& version){

	size_t header_end = read_buffer.find("\r\n\r\n");
	// 头部不完整
	if(header_end == std::string::npos){
		return false;
	}

	std::string header = read_buffer.substr(0, header_end+2);
	if (!parseRequestLine(header, method, url, version)) {
        sendError(fd, 400, "Bad Request");
        read_buffer.clear();
        return false;
    }

	// 从缓冲区移除已经处理的请求
	read_buffer.erase(0, header_end+4);
	return true;
}

void HttpConnection::processRequest(const std::string& method, const std::string& url, const std::string& version){

	if (method != "GET") {
        sendError(fd, 405, "Method Not Allowed");
        LOG("请求 fd=" + std::to_string(fd) + " " + url + " -> 405");
        return;
    }

    std::string file_path;
    if (!getFilePath(url, file_path)) {
        sendError(fd, 403, "Forbidden");
        LOG("请求 fd=" + std::to_string(fd) + " " + url + " -> 403");
        return;
    }

    struct stat file_stat;
    if (stat(file_path.c_str(), &file_stat) < 0 || !S_ISREG(file_stat.st_mode)) {
        sendError(fd, 404, "Not Found");
        LOG("请求 fd=" + std::to_string(fd) + " " + url + " -> 404");
        return;
    }

    if (!sendFile(fd, file_path, file_stat.st_size)) {
        sendError(fd, 500, "Internal Server Error");
        LOG("请求 fd=" + std::to_string(fd) + " " + url + " -> 500");
        return;
    }

    LOG("请求 fd=" + std::to_string(fd) + " " + url + " -> 200 " +
        std::to_string(file_stat.st_size) + "字节");
}