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
#include "async_response.h"
#include "threadpool.h"
#include <dirent.h>
#include <algorithm>

// 全局线程池指针，由 main.cpp 初始化
extern ThreadPool* g_pool;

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
	sendAll(fd, static_cast<const char*>(file_addr), file_size);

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

		sendAll(fd, head.c_str(), head.size());
}

// 在线程池工作线程中执行：读取文件内容、构造完整响应、放入发送队列
void generateGetResponse(int fd, const std::string& url, const std::string& client_ip,
						 const std::string& range, bool send_body){

	std::string file_path;
	// 检查文件路径
    if (!getFilePath(url, file_path)) {
        sendError(fd, 403, "Forbidden");
		LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 403 -");        return;
    }

    struct stat file_stat;
	// 检查文件是否存在
    if (stat(file_path.c_str(), &file_stat) < 0 || !S_ISREG(file_stat.st_mode)) {
        sendError(fd, 404, "Not Found");
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 404 -");
        return;
    }

	// 处理range请求
	off_t file_size = file_stat.st_size;
	off_t start = 0, end = file_size - 1;
	bool is_range = false;

	// range以bytes=开头
	if(!range.empty() && range.find("bytes=") == 0){

		std::string range_val = range.substr(6); 		// 去掉 "bytes="
		size_t dash_pos = range_val.find("-");			// -标志，用于划分

		if(dash_pos != std::string::npos){

			
			std::string start_str = range_val.substr(0, dash_pos);		// - 前面
			std::string end_str = range_val.substr(dash_pos+1);			// - 后面

			// 类型转换
			if (!start_str.empty()) 	start = std::stoll(start_str);
            if (!end_str.empty())		end = std::stoll(end_str);

			// 在文件范围内
			if(start < file_size && end >= start){

				// 确保end在文件末尾
				if(end >= file_size)	end = file_size - 1;

				is_range = true;

			}
			else{

				// 范围无效
				std::string resp = "HTTP/1.1 416 Range Not Satisfiable\t\n"
									"Content-Range: bytes */" + std::to_string(file_size) + "\r\n"
                                	"Connection: keep-alive\r\n\r\n";

				enqueueResponse(fd, resp);

				LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 416 -");
				return;
			}
		}

	}

	off_t content_length = is_range ? (end - start + 1) : file_size;
	std::string content_type = getMimeType(file_path);

    // 构造响应头
    std::string response_head;
    if (is_range) {

        response_head = "HTTP/1.1 206 Partial Content\r\n"
                        "Content-Type: " + content_type + "\r\n"
                        "Content-Range: bytes " + std::to_string(start) + "-" + std::to_string(end) + "/" + std::to_string(file_size) + "\r\n"
                        "Content-Length: " + std::to_string(content_length) + "\r\n"
                        "Connection: keep-alive\r\n\r\n";

    } 
	else {

        response_head = "HTTP/1.1 200 OK\r\n"
                        "Content-Type: " + content_type + "\r\n"
                        "Content-Length: " + std::to_string(content_length) + "\r\n"
                        "Connection: keep-alive\r\n\r\n";

    }

	// 不需要发送正文时
	if(!send_body){
		enqueueResponse(fd, response_head);
        LOG(client_ip + " " + std::to_string(fd) + " \"HEAD " + url + "\" 200 " + std::to_string(content_length));
        return;
	}

	// 发送文件范围
    int src_fd = open(file_path.c_str(), O_RDONLY);
    if (src_fd < 0) {
        sendError(fd, 500, "Internal Server Error");
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 500 -");
        return;
    }

	// 如果 Range 请求，用 mmap 映射整个文件，然后只取 start 开始的 content_length 字节
    void* file_addr = mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, src_fd, 0);
    close(src_fd);
    if (file_addr == MAP_FAILED) {
        sendError(fd, 500, "Internal Server Error");
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 500 -");
        return;
    }

	// 完整报文,拼接
	std::string response;
    response.reserve(response_head.size() + content_length);
    response += response_head;

	// 从 start 位置开始，取 content_length 字节, 跳过前面的内容从而续传
    response.append(static_cast<const char*>(file_addr) + start, content_length);
    munmap(file_addr, file_size);

    enqueueResponse(fd, response);

	if (is_range) {

        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 206 " + std::to_string(content_length) + " (bytes=" + std::to_string(start) + "-" + std::to_string(end) + ")");
    
	} 
	else {

        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 200 " + std::to_string(content_length));
    
	}
	
}			

// 生成目录列表的 HTML 页面, dir文件的路径，url浏览器请求路径
std::string generateDirectoryListing(const std::string& dir_path, const std::string& url){

	std::vector<std::string> entries;

	// 打开目录
    DIR* dir = opendir(dir_path.c_str());
    if (dir == nullptr) {
        return "";
    }

	// 读取目录的所有项
	struct dirent* entry;

	// 读取目录，如果为空说明读完了
	while((entry = readdir(dir)) != nullptr){

		// 文件名
		std::string name = entry->d_name;

		// 跳过 . 和 ..
        if (name == "." || name == "..") 	continue;
        // 如果是目录，在名字后面加 /
        if (entry->d_type == DT_DIR) {
            name += "/";
        }

		entries.push_back(name);
	}

	closedir(dir);

	// 按字母序
	std::sort(entries.begin(), entries.end());

	// 确保 url 以 / 结尾
    std::string base_url = url;
    if (base_url.back() != '/') base_url += '/';

    // 构造 HTML 页面
    std::string html = "<!DOCTYPE html>\n"
                       "<html>\n"
                       "<head>\n"
                       "<meta charset=\"UTF-8\">\n"
                       "<title>Index of " + base_url + "</title>\n"
                       "<style>\n"
                       "body { font-family: sans-serif; }\n"
                       "h1 { border-bottom: 1px solid #ccc; }\n"
                       "a { text-decoration: none; }\n"
                       "a:hover { text-decoration: underline; }\n"
                       "table { width: 100%; }\n"
                       "td { padding: 4px 8px; }\n"
                       "</style>\n"
                       "</head>\n"
                       "<body>\n"
                       "<h1>Index of " + base_url + "</h1>\n"
                       "<table>\n";

	for (const auto& name : entries) {
        std::string link = base_url + name;
        html += "<tr><td><a href=\"" + link + "\">" + name + "</a></td></tr>\n";
    }

    html += "</table>\n"
            "</body>\n"
            "</html>";

	return html;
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

	// 如果上一次响应发送失败，直接关闭连接
    if (close_after_write) {
        return false;
    }

	// 将数据读到buf
	char buf[4096];
	ssize_t n = recv(fd, buf, sizeof(buf)-1, 0);

	if (n <= 0) {
        return false;   // 客户端关闭连接
    }

	// 	追加到读缓冲区
	read_buffer.append(buf, n);


	// 防止发送超大头部耗尽内存
    if (read_buffer.size() > MAX_HEADER_SIZE) {
        std::cerr << "请求头过大，断开连接 fd=" << fd << std::endl;
        return false;
    }

	refreshTimer();

	while(1){

		std::string method, url, version;
		int content_length = 0;

		// 没有一个完整的请求，等下次 recv
		if (!tryParseRequest(method, url, version, content_length)) {
            break;   
        }

        //std::cout << "处理请求: " << method << " " << url << std::endl;

        processRequest(method, url, version, content_length);
	}

	return true;
}

bool HttpConnection::tryParseRequest(std::string& method, std::string& url, std::string& version, int& content_length){

	size_t header_end = read_buffer.find("\r\n\r\n");
	// 头部不完整
	if(header_end == std::string::npos){
		return false;
	}

	// 取出头部，并解析
	std::string header = read_buffer.substr(0, header_end+4);
	if (!parseRequestLine(header, method, url, version)) {
        sendError(fd, 400, "Bad Request");
        read_buffer.erase(0, header_end + 4);   // 只删除这个请求
		LOG(client_ip + " " + std::to_string(fd) + " \"" + method + " " + url + "\" 400 -");
        return false;
    }

	// 把头部的长度从字符串里面提取出来
	size_t pos = header.find("Content-Length:");

	if(pos != std::string::npos){

		size_t end = header.find("\r\n", pos);
		// 15表示从空格开始
		std::string len_str = header.substr(pos+15, end-pos-15);

		// 去除头尾空白
		size_t first = len_str.find_first_not_of(" \t");
		size_t last = len_str.find_last_not_of(" \t");

        if (first != std::string::npos) {
            len_str = len_str.substr(first, last - first + 1);
        }

        content_length = std::stoi(len_str);
	}

	// 从报文头提取range头部
	size_t range_pos = header.find("Range:");

	if(range_pos != std::string::npos){

		size_t range_end = header.find("\r\n", range_pos);
		// 跳过range这个6个字符
		range_header = header.substr(range_pos+6, range_end - range_pos - 6);

		// 去除空白
		size_t first = range_header.find_first_not_of(" \t");
		size_t last = range_header.find_last_not_of(" \t");

		if(first != std::string::npos){

			range_header = range_header.substr(first, last - first + 1);

		}
		else{

			range_header.clear();

		}
	}
	else{

		range_header.clear();
	}

	// 从缓冲区移除已经处理的请求
	read_buffer.erase(0, header_end+4);
	return true;
}

void HttpConnection::processRequest(const std::string& method, const std::string& url, const std::string& version, int content_length){

	if (url == "/favicon.ico") {
        handleFavicon();
        return;
    }

	if(method == "GET"){

		handleGET(url);

	}
	else if (method == "POST"){

		std::string body;
		if (!tryParseBody(content_length, body)) {
			sendError(fd, 400, "Bad Request (body不完整)");
			LOG(client_ip + " " + std::to_string(fd) + " \"POST " + url + "\" 400 -");
            return;
        }

        handlePOST(url, body);
		
	}
	else if(method == "HEAD"){

		handleHEAD(url);

	}
	else{

		sendError(fd, 405, "Method Not Allowed");
		LOG(client_ip + " " + std::to_string(fd) + " \"" + method + " " + url + "\" 405 -");

	}
}

bool HttpConnection::tryParseBody(int content_length, std::string& body){

	// 没有请求内容，返回true
	if(content_length <= 0){
		body.clear();
		return true;
	}

	// 如果缓冲区里数据不够，等待下次 recv
    if (read_buffer.size() < static_cast<size_t>(content_length)) {
        return false;
    }

	// 读取body
	body = read_buffer.substr(0, content_length);

	read_buffer.erase(0, content_length);
	return true;
}

void HttpConnection::handleGET(const std::string& url){

	// 获取客户端ip
	std::string ip = client_ip;
	// 获取range_header
	std::string range = range_header;

	if(g_pool){
		
		//std::cout << "-----线程工作-----" << std::endl;
		
		// 将文件读取、mmap、构造响应交给工作线程
		g_pool->submit([fd = this->fd, url, ip, range](){

			std::string file_path;
            if (!getFilePath(url, file_path)) {
                sendError(fd, 403, "Forbidden");
                return;
            }

            struct stat file_stat;
            if (stat(file_path.c_str(), &file_stat) < 0) {
                sendError(fd, 404, "Not Found");
                return;
            }

			// 如果是目录，浏览
			if(S_ISDIR(file_stat.st_mode)){

				// 先检查是否有默认index
				std::string index_path = file_path;
				if (index_path.back() != '/') index_path += '/';
                index_path += "index.html";

				struct stat index_stat;
				
				// S_ISREG 是普通文件
				if(stat(index_path.c_str(), &index_stat) == 0 && S_ISREG(index_stat.st_mode)){

					//有index,在工作线程中执行
					generateGetResponse(fd, url, ip, range, true);

				}
				else{

					// 没有index,生成目录
					std::string listing = generateDirectoryListing(file_path, url);
					if (listing.empty()) {
                        sendError(fd, 500, "Internal Server Error");
                        return;
                    }

					std::string response =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/html; charset=UTF-8\r\n"
                        "Content-Length: " + std::to_string(listing.size()) + "\r\n"
                        "Connection: keep-alive\r\n"
                        "\r\n" + listing;

					enqueueResponse(fd, response);

					LOG(ip + " " + std::to_string(fd) + " \"GET " + url + "\" 200 " + std::to_string(listing.size()) + " (目录列表)");
					
				}

				return;
			}

			if(!S_ISREG(file_stat.st_mode)){
				sendError(fd, 404, "Not Found");
                return;
			}

			//在工作线程中执行
			generateGetResponse(fd, url, ip, range, true);
			
		});

	}
	else{

		// 当线程池不可用时
		std::string file_path;
		if (!getFilePath(url, file_path)) {
            sendError(fd, 403, "Forbidden");
            return;
        }

        struct stat file_stat;
        if (stat(file_path.c_str(), &file_stat) < 0 || !S_ISREG(file_stat.st_mode)) {
            sendError(fd, 404, "Not Found");
            return;
        }
        // 直接同步发送文件（阻塞主线程，仅作回退）
        sendResponseHead(fd, 200, getMimeType(file_path), file_stat.st_size);
        int src_fd = open(file_path.c_str(), O_RDONLY);

		if(src_fd >= 0){

			void* addr = mmap(nullptr, file_stat.st_size, PROT_READ, MAP_PRIVATE, src_fd, 0);
            close(src_fd);

            if (addr != MAP_FAILED) {

                sendAll(fd, static_cast<const char*>(addr), file_stat.st_size);
                munmap(addr, file_stat.st_size);

			}
		}
	}
	
}

void HttpConnection::handlePOST(const std::string& url, const std::string& body){

	// POST 处理简单，直接构造响应并发送（无阻塞 I/O）
    std::string response_body = "{\"status\":\"ok\",\"url\":\"" + url +
                                "\",\"received\":\"" + body + "\"}";
    std::string response = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: application/json\r\n"
                           "Content-Length: " + std::to_string(response_body.size()) + "\r\n"
                           "Connection: keep-alive\r\n"
                           "\r\n" + response_body;

    // 主线程直接发送，不经过队列（POST 无耗时操作）
    if (!sendAll(fd, response.c_str(), response.size())) {

        close_after_write = true;   // 发送失败，标记连接待关闭
    }

	LOG(client_ip + " " + std::to_string(fd) + " \"POST " + url + "\" 200 " + std::to_string(response_body.size()));


}

void HttpConnection::handleHEAD(const std::string& url){

	std::string ip = client_ip;
	std::string range = range_header;

	if(g_pool){

		g_pool->submit([fd = this->fd, url, ip, range](){
			generateGetResponse(fd, url, ip, range, false);
		});
	}
	else{

		// 同步回退：直接发送响应头
        std::string file_path;
        if (!getFilePath(url, file_path)) {
            sendError(fd, 403, "Forbidden");
            return;
        }

        struct stat file_stat;
        if (stat(file_path.c_str(), &file_stat) < 0 || !S_ISREG(file_stat.st_mode)) {
            sendError(fd, 404, "Not Found");
            return;
        }

        std::string head = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: " + getMimeType(file_path) + "\r\n"
                           "Content-Length: " + std::to_string(file_stat.st_size) + "\r\n"
                           "Connection: keep-alive\r\n"
                           "\r\n";

        enqueueResponse(fd, head);
    }
	

}

// 存在 resources/favicon.ico 则返回文件内容,不存在则返回 204 No Content，告诉浏览器没有图标
void HttpConnection::handleFavicon(){

	std::string file_path = WEB_ROOT + "/favicon.ico";
	std::string ip = client_ip;
	std::string range = range_header;

	struct stat file_stat;
	stat(file_path.c_str(), &file_stat);
	// 检查 favicon.ico 是否存在且为普通文件
	bool has_icon = stat(file_path.c_str(), &file_stat) == 0 && S_ISREG(file_stat.st_mode);
    
	if (has_icon) {
        
		// 文件存在，异步读取并返回
		if(g_pool){

			g_pool->submit([fd = this->fd, url = std::string("/favicon.ico"), ip, range](){

				generateGetResponse(fd, url, ip, range, true);

			});
		}
		else{

			sendResponseHead(fd, 200, "image/x-icon", file_stat.st_size);
			
			int src_fd = open(file_path.c_str(), O_RDONLY);
            if (src_fd >= 0) {

                void* addr = mmap(nullptr, file_stat.st_size, PROT_READ, MAP_PRIVATE, src_fd, 0);
                
				close(src_fd);
                if (addr != MAP_FAILED) {
                    
					if(!sendAll(fd, static_cast<const char*>(addr), file_stat.st_size)){

						close_after_write = true;
					}
                    
					munmap(addr, file_stat.st_size);
                }
            }
		}
	}
	else {
        // 文件不存在，返回 204
        std::string response = "HTTP/1.1 204 No Content\r\n"
                               "Connection: keep-alive\r\n"
                               "\r\n";

        if (!sendAll(fd, response.c_str(), response.size())) {

        	close_after_write = true;
    	}
    }

	LOG(client_ip + " " + std::to_string(fd) + " \"GET /favicon.ico\" " + std::to_string(has_icon ? 200 : 204) + " -");

}