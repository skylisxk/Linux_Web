/**
 * @file    http.cpp
 * @brief   HTTP 协议处理与 WebSocket 支持实现
 *
 * 本文件是 HTTP 服务器的核心实现，包含：
 *
 * 一、HTTP 协议工具函数：
 *   - parseRequestLine()：解析 HTTP 请求行（方法、URL、版本）
 *   - getFilePath()：URL 到文件系统的安全映射（含路径遍历防护）
 *   - getMimeType()：根据扩展名获取 Content-Type
 *   - sendResponseHead()：构造并发送 HTTP 响应头
 *   - sendFile()：使用 mmap 零拷贝发送文件
 *   - generateGetResponse()：完整 GET/HEAD 响应生成（工作线程中执行）
 *   - generateDirectoryListing()：生成目录浏览 HTML 页面
 *
 * 二、HttpConnection 类：管理单个客户端连接
 *   - HTTP 处理：handleRead/tryParseRequest/tryParseBody/processRequest
 *   - HTTP 方法路由：handleGET/handlePOST/handleHEAD/handleFavicon
 *   - WebSocket 支持：isWebSocketUpgrade/handleWebSocketUpgrade/handleWsFrame
 *
 * 三、WebSocket 辅助函数：
 *   - isWebSocketUpgrade()：检测 HTTP 升级请求
 *
 * 架构设计要点：
 *   1. GET/HEAD 请求的耗时部分（文件 I/O）通过线程池异步执行
 *   2. POST 请求在主线程直接处理（简单 JSON 响应，无耗时 I/O）
 *   3. 响应通过 enqueueResponse 入队，由主线程统一发送
 *   4. 支持 Range 断点续传（HTTP 206 Partial Content）
 *   5. 支持目录浏览（URL 指向目录且无 index.html 时）
 *   6. Keep-Alive 长连接支持
 *   7. WebSocket 升级：检测升级头 -> 完成握手 -> 切换帧处理模式
 */

#include "http.h"
#include "utils.h"
#include "ssl.h"         // SSL 支持：SSLConnection, register_SSL_fd / unregister_SSL_fd
#include <sys/stat.h>    // stat()
#include <sys/mman.h>    // mmap(), munmap()
#include <fcntl.h>       // open()
#include <unistd.h>      // close()
#include "logger.h"
#include <sstream>       // std::istringstream
#include <iostream>
#include <sys/socket.h>
#include <sys/epoll.h>   // EPOLLIN, EPOLLOUT（SSL 握手期间动态调整 epoll 事件）
#include <cerrno>        // errno, EAGAIN
#include "timer.h"
#include "async_response.h"
#include "threadpool.h"
#include <dirent.h>
#include <algorithm>
#include "websocket.h"   // WebSocket 握手（computeWebSocketAccept）和帧处理（parseWsFrame 等）
#include <cstring>       // memcpy, memmove（WebSocket 帧缓冲区操作）

/**
 * @brief 全局线程池指针，由 main.cpp 初始化
 *
 * 在 handleGET/handleHEAD 中检查非空后通过 g_pool->submit() 提交异步任务。
 * 为空时回退到主线程同步处理（阻塞 epoll，仅作最后手段）。
 */
extern ThreadPool* g_pool;

// ==================== MIME 类型映射表 ====================

/**
 * @brief MIME 类型映射表
 *
 * 键：文件扩展名（含点号，如 ".html"），值：HTTP Content-Type 字符串。
 * 查找失败时默认返回 "application/octet-stream"（通用二进制流类型）。
 * 如需支持更多文件类型，在此表中追加即可。
 */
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

// ==================== HTTP 协议辅助函数 ====================

/**
 * @brief 从原始 HTTP 请求头中解析请求行
 * @param request 原始 HTTP 请求字符串（包含完整头部）
 * @param method  [输出] HTTP 方法（GET/POST/HEAD 等）
 * @param url     [输出] 请求的 URL 路径
 * @param version [输出] HTTP 版本（如 HTTP/1.1）
 * @return true 表示解析成功（三个输出参数均非空），false 表示格式错误
 *
 * 解析流程：
 *   1. 在请求字符串中查找第一个 \r\n（HTTP 行结束符）
 *   2. 截取请求行（method url version）
 *   3. 使用 std::istringstream 按空白分隔解析三个字段
 *   4. 验证三者均非空
 *
 * 示例：输入 "GET /index.html HTTP/1.1\r\nHost: ..."
 *       输出 method="GET", url="/index.html", version="HTTP/1.1"
 */
bool parseRequestLine(const std::string& request,std::string& method,
					std::string& url,std::string& version)
{
	// 找到第一行结束的位置（\r\n），HTTP 协议规定每行以此结束
	size_t pos = request.find("\r\n");
	// 如果查找失败（没有找到），说明请求格式错误
	if(pos == std::string::npos){
		return false;
	}

	// 截取第一行（请求行），如 "GET /index.html HTTP/1.1"
	std::string request_line = request.substr(0, pos);
	std::istringstream iss(request_line);

	// 使用流提取运算符按空格分隔三个字段
	iss >> method >> url >> version;

	// 三个字段必须全部非空才算成功
	return !method.empty() && !url.empty() && !version.empty();

}

/**
 * @brief 根据 URL 获取文件路径，并进行安全检查
 * @param url       请求的 URL 路径
 * @param file_path [输出] 映射后的服务器文件绝对路径
 * @return true 路径合法，false 检测到目录遍历攻击（如包含 ".."）
 *
 * 安全措施：
 *   1. 根路径 "/" 映射为默认首页 "/index.html"
 *   2. 检测 ".." 字符串，拒绝目录遍历攻击（如 /../../../etc/passwd）
 *   3. 拼接到 WEB_ROOT 前缀得到绝对文件路径
 */
bool getFilePath(const std::string& url, std::string& file_path){

	// 首页映射：空路径 -> 默认文档
	std::string safe_url = (url == "/") ? "/index.html" : url;

	/**
	 * 安全检查：禁止 URL 中包含 ".."
	 * ".." 是目录遍历攻击的核心手段，这里通过简单子串查找拒绝。
	 * 注意：URL 编码变种（如 %2e%2e）未检测，生产环境建议完整规范化。
	 */
    if (safe_url.find("..") != std::string::npos) return false;

	// 拼接 WEB_ROOT 前缀得到服务器绝对路径
	file_path = WEB_ROOT + safe_url;

	return true;
}

/**
 * @brief 根据文件扩展名获取 MIME 类型
 * @param file_path 文件路径或文件名
 * @return Content-Type 字符串，未匹配时返回 "application/octet-stream"
 *
 * 从路径末尾提取 '.' 之后的扩展名，在全局 mime_types 表中查找。
 */
std::string getMimeType(const std::string& file_path){

	// 从右向左查找最后一个 '.' 的位置
	size_t dot = file_path.rfind('.');
	if(dot == std::string::npos){
		// 无扩展名，返回通用二进制流类型
		return "application/octet-stream";
	}

	// 截取扩展名（含点号），在 MIME 表中查找
	std::string suffix = file_path.substr(dot);
	auto it = mime_types.find(suffix);

	return (it != mime_types.end()) ? it->second : "application/octet-stream";
}

/**
 * @brief 使用 mmap 零拷贝将文件内容发送给客户端
 * @param fd        客户端文件描述符
 * @param file_path 文件绝对路径
 * @param file_size 文件大小（off_t = long int）
 * @return true 发送成功，false 文件打开或 mmap 失败
 *
 * mmap 生命周期：
 *   1. open()  打开文件
 *   2. mmap()  将文件映射到进程地址空间（减少内核-用户态数据拷贝）
 *   3. close() 关闭文件 fd（mmap 增加引用计数，映射不受影响）
 *   4. sendResponseHead() + sendAll() 发送数据
 *   5. munmap() 解除映射，释放虚拟地址
 */
bool sendFile(int fd, const std::string& file_path, off_t file_size){

	// 以只读方式打开文件
	int src_fd = open(file_path.c_str(), O_RDONLY);
	if(src_fd < 0){
		return false;
	}

	/**
	 * mmap 参数说明：
	 *   nullptr：    让内核选择映射起始地址
	 *   file_size：  映射整个文件
	 *   PROT_READ：  只读
	 *   MAP_PRIVATE：写时复制（只读场景下与 MAP_SHARED 无差异）
	 *   src_fd：     文件描述符
	 *   0：          从文件头开始映射
	 */
	void * file_addr = mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, src_fd, 0);

	//映射完成，关闭fd（mmap 持有文件引用，safe to close）
	close(src_fd);

	if(file_addr == MAP_FAILED){
		return false;
	}

	// 先发送 200 OK 响应头，再发送文件内容（通过映射地址零拷贝发送）
	sendResponseHead(fd, 200, getMimeType(file_path), file_size);
	sendAll(fd, static_cast<const char*>(file_addr), file_size);

	// 解除内存映射
	munmap(file_addr, file_size);

	return true;
}

/**
 * @brief 构造并发送 HTTP 响应头
 * @param fd             客户端文件描述符
 * @param code           HTTP 状态码
 * @param content_type   Content-Type 头部值
 * @param content_length Content-Length 头部值
 *
 * 构造标准 HTTP/1.1 响应头（状态行 + Content-Type + Content-Length
 * + Connection: keep-alive + 空行），调用 sendAll 发送。
 */
void sendResponseHead(int fd, int code, const std::string& content_type, off_t content_length){

	// 状态码到消息文本的映射表（static 避免每次调用重新构造）
	static std::unordered_map<int, std::string> status_msg = {
		{200, "OK"},
        {400, "Bad Request"},
        {403, "Forbidden"},
        {404, "Not Found"},
        {405, "Method Not Allowed"},
        {500, "Internal Server Error"}
	};

	// 获取状态消息，未知码用 "Unknown"
	std::string msg = status_msg.count(code) ? status_msg[code] : "Unkown";

	// 构造 HTTP 响应头字符串
	std::string head =
        "HTTP/1.1 " + std::to_string(code) + " " + msg + "\r\n"
        "Content-Type: " + content_type + "\r\n"
        "Content-Length: " + std::to_string(content_length) + "\r\n"
        "Connection: keep-alive\r\n"
        "\r\n";   // 空行标记头部结束

		sendAll(fd, head.c_str(), head.size());
}

/**
 * @brief 在线程池工作线程中执行：读取文件、构造响应、放入发送队列
 * @param fd        客户端文件描述符
 * @param url       请求的 URL
 * @param client_ip 客户端 IP（用于日志）
 * @param range     Range 头部值（如 "bytes=0-1023"，空=无断点续传）
 * @param send_body true=GET（发正文），false=HEAD（仅发头）
 *
 * 处理流程：
 *   1. 安全检查 URL -> 文件路径
 *   2. stat 检查文件存在且为普通文件
 *   3. 解析 Range 头部（支持 bytes=start-end 格式）
 *      - 有效：构造 206 Partial Content 响应
 *      - 无效：返回 416 Range Not Satisfiable
 *   4. 构造响应头（200 或 206）
 *   5. send_body=true 时：open + mmap 文件，拼接完整响应入队
 *   6. send_body=false 时：仅将响应头入队
 *   7. 记录访问日志
 *
 * 注意：此函数在工作线程中执行，不能操作 epoll 或连接状态。
 */
void generateGetResponse(int fd, const std::string& url, const std::string& client_ip,
						 const std::string& range, bool send_body){

	std::string file_path;
	// 安全检查：URL -> 文件路径（含 ".." 检测）
    if (!getFilePath(url, file_path)) {
        sendError(fd, 403, "Forbidden");
		LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 403 -");        return;
    }

    struct stat file_stat;
	// stat 检查：文件存在 且 为普通文件（非目录/设备文件等）
    if (stat(file_path.c_str(), &file_stat) < 0 || !S_ISREG(file_stat.st_mode)) {
        sendError(fd, 404, "Not Found");
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 404 -");
        return;
    }

	// ==================== Range 断点续传解析 ====================
	off_t file_size = file_stat.st_size;
	off_t start = 0, end = file_size - 1;   // 默认发送整个文件
	bool is_range = false;

	/**
	 * Range 头部格式：bytes=start-end
	 * 示例："bytes=0-499"（前500字节）/"bytes=500-"（从500到末尾）/"bytes=-500"（最后500字节）
	 */
	if(!range.empty() && range.find("bytes=") == 0){

		std::string range_val = range.substr(6); 		// 去掉 "bytes=" 前缀（6字符）
		size_t dash_pos = range_val.find("-");			// 查找分隔符 "-"

		if(dash_pos != std::string::npos){

			// 提取 start 和 end 的字符串形式
			std::string start_str = range_val.substr(0, dash_pos);		// "-" 前面
			std::string end_str = range_val.substr(dash_pos+1);			// "-" 后面

			// 将字符串转换为 off_t（long long）数值
			if (!start_str.empty()) 	start = std::stoll(start_str);
            if (!end_str.empty())		end = std::stoll(end_str);

			// 验证范围有效性：start 在文件范围内 且 end >= start
			if(start < file_size && end >= start){

				// 确保 end 不超过文件最后一个字节
				if(end >= file_size)	end = file_size - 1;

				is_range = true;

			}
			else{

				// 范围无效，返回 416 Range Not Satisfiable（RFC 7233）
				// 响应必须包含 Content-Range 头部指明文件总大小
				std::string resp = "HTTP/1.1 416 Range Not Satisfiable\t\n"
									"Content-Range: bytes */" + std::to_string(file_size) + "\r\n"
                                	"Connection: keep-alive\r\n\r\n";

				enqueueResponse(fd, resp);

				LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 416 -");
				return;
			}
		}

	}

	// 计算实际发送的内容长度
	off_t content_length = is_range ? (end - start + 1) : file_size;
	std::string content_type = getMimeType(file_path);

    // ==================== 构造 HTTP 响应头 ====================
    std::string response_head;
    if (is_range) {
        // 206 Partial Content：必须包含 Content-Range 头部
        response_head = "HTTP/1.1 206 Partial Content\r\n"
                        "Content-Type: " + content_type + "\r\n"
                        "Content-Range: bytes " + std::to_string(start) + "-" + std::to_string(end) + "/" + std::to_string(file_size) + "\r\n"
                        "Content-Length: " + std::to_string(content_length) + "\r\n"
                        "Connection: keep-alive\r\n\r\n";

    }
	else {
        // 200 OK：标准响应头
        response_head = "HTTP/1.1 200 OK\r\n"
                        "Content-Type: " + content_type + "\r\n"
                        "Content-Length: " + std::to_string(content_length) + "\r\n"
                        "Connection: keep-alive\r\n\r\n";

    }

	// HEAD 请求：仅发头，不发正文（用于缓存验证和下载前检查）
	if(!send_body){
		enqueueResponse(fd, response_head);
        LOG(client_ip + " " + std::to_string(fd) + " \"HEAD " + url + "\" 200 " + std::to_string(content_length));
        return;
	}

	// ==================== 读取文件并构造完整响应 ====================
    int src_fd = open(file_path.c_str(), O_RDONLY);
    if (src_fd < 0) {
        sendError(fd, 500, "Internal Server Error");
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 500 -");
        return;
    }

	// mmap 映射整个文件（Range 请求也只取需要的字节范围）
    void* file_addr = mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, src_fd, 0);
    close(src_fd);   // mmap 后文件描述符可安全关闭
    if (file_addr == MAP_FAILED) {
        sendError(fd, 500, "Internal Server Error");
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 500 -");
        return;
    }

	// 拼接完整 HTTP 响应（头 + 正文），预分配内存避免多次扩容
	std::string response;
    response.reserve(response_head.size() + content_length);
    response += response_head;

	// 从 start 位置开始取 content_length 字节（Range 请求实现断点续传）
    response.append(static_cast<const char*>(file_addr) + start, content_length);
    munmap(file_addr, file_size);   // 解除内存映射

    // 将完整响应放入全局队列，由主线程发送
    enqueueResponse(fd, response);

	// 记录访问日志
	if (is_range) {
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 206 " + std::to_string(content_length) + " (bytes=" + std::to_string(start) + "-" + std::to_string(end) + ")");
	}
	else {
        LOG(client_ip + " " + std::to_string(fd) + " \"GET " + url + "\" 200 " + std::to_string(content_length));
	}

}

/**
 * @brief 生成目录列表的 HTML 页面
 * @param dir_path 服务器上的目录绝对路径
 * @param url      浏览器请求的 URL 路径（用于构造超链接）
 * @return HTML 字符串，目录无法打开时返回空字符串
 *
 * 遍历目录条目（跳过 . 和 ..），按字母序排序，生成 HTML 表格。
 * 目录类型条目添加 "/" 后缀。
 */
std::string generateDirectoryListing(const std::string& dir_path, const std::string& url){

	std::vector<std::string> entries;   // 目录条目列表

	// 打开目录流
    DIR* dir = opendir(dir_path.c_str());
    if (dir == nullptr) {
        return "";
    }

	// 读取目录的所有项
	struct dirent* entry;

	// readdir 循环：返回 nullptr 表示已读完所有条目
	while((entry = readdir(dir)) != nullptr){

		// 文件名（d_name 字段）
		std::string name = entry->d_name;

		// 跳过 "." 和 ".."
        if (name == "." || name == "..") 	continue;
        // 目录类型项添加 "/" 后缀
        if (entry->d_type == DT_DIR) {
            name += "/";
        }

		entries.push_back(name);
	}

	closedir(dir);   // 关闭目录流

	// 按字母序排序，方便用户浏览
	std::sort(entries.begin(), entries.end());

	// 确保 URL 以 "/" 结尾
    std::string base_url = url;
    if (base_url.back() != '/') base_url += '/';

    // 构造 HTML 页面（简洁样式，表格展示）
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

	// 遍历所有条目，生成表格行（超链接）
	for (const auto& name : entries) {
        std::string link = base_url + name;
        html += "<tr><td><a href=\"" + link + "\">" + name + "</a></td></tr>\n";
    }

    html += "</table>\n"
            "</body>\n"
            "</html>";

	return html;
}



/* ====================== HTTP 连接类实现 ====================== */

/**
 * @brief 构造 HTTP 连接处理器
 * @param fd     客户端文件描述符（由 TcpServer accept 后传入，已设为非阻塞）
 * @param is_ssl 是否为 HTTPS 连接（默认 false，由 TcpServer::start() 在 accept 时确定）
 *
 * 构造函数仅记录 fd 和连接类型。对于 HTTPS 连接，
 * SSL 状态机由 TcpServer 在构造后通过 initSsl() 注入。
 * 客户端 IP 后续由 setClientIP() 设置。
 */
HttpConnection::HttpConnection(int fd, bool is_ssl) {
	this->fd = fd;
	this->is_ssl_conn = is_ssl;
}

/**
 * @brief 析构函数：自动关闭客户端连接并清理 SSL 状态
 *
 * 清理顺序：
 *   1. unregister_SSL_fd(fd) — 从全局 SSL fd 映射中移除
 *      （对非 SSL 连接，erase 不存在键时无副作用）
 *   2. ssl 的 unique_ptr 析构 -> SSLConnection 析构
 *      -> SSL_shutdown() + SSL_free()（TLS 安全关闭）
 *   3. close(fd) — 关闭 socket fd，自动从 epoll 中移除
 */
HttpConnection::~HttpConnection(){

	if(fd >= 0){
		// 从全局 SSL 映射中移除（对非 SSL 连接无副作用）
		unregister_SSL_fd(fd);
		close(fd);
	}
}

/**
 * @brief 刷新该连接的定时器
 *
 * 调用全局 addTimer(fd)，将超时时间重置为当前时间 + CONNECTION_TIMEOUT 秒。
 */
void HttpConnection::refreshTimer(){
    addTimer(fd);
}

// ==================== SSL/TLS 支持方法 ====================

/**
 * @brief 初始化 SSL 连接状态（由 TcpServer 在 accept HTTPS 连接后调用）
 * @param ssl 由 SSLContext::createConnection() 创建的 SSL* 对象
 *
 * 创建 SSLConnection 对象并接管 SSL* 的所有权。
 * SSL 握手是懒启动的：第一次 handleRead() 或 handleWrite()
 * 会调用 handleSslHandshake()，此时 SSL_accept() 才开始执行。
 */
void HttpConnection::initSsl(SSL* ssl) {
    this->ssl = std::make_unique<SSLConnection>(ssl);
}

/**
 * @brief 设置 epoll 事件修改回调
 * @param cb 回调函数，参数为 (fd, events)
 *
 * 由 TcpServer::start() 在 accept 新连接后注入。
 * 用于 SSL 握手期间动态调整 epoll 事件掩码。
 */
void HttpConnection::setModifyEpollCallback(EpollModifyCb cb) {
    modify_epoll_cb_ = std::move(cb);
}

/**
 * @brief 执行 SSL 握手（由 handleRead/handleWrite 调用）
 * @return true 连接存活，false 握手失败需关闭
 *
 * 握手结果处理：
 *   - COMPLETE：移除 EPOLLOUT，刷新定时器，返回 true
 *   - WANT_READ：保持 EPOLLIN 等待客户端数据
 *   - WANT_WRITE：添加 EPOLLOUT 等待 socket 可写
 *   - ERROR：返回 false 关闭连接
 */
bool HttpConnection::handleSslHandshake() {
    if (!ssl) return true;

    SSLHandshakeResult result = ssl->doHandshake();

    switch (result) {
        case SSLHandshakeResult::COMPLETE:
            if (modify_epoll_cb_) {
                modify_epoll_cb_(fd, EPOLLIN);  // 移除 EPOLLOUT
            }
            refreshTimer();
            return true;

        case SSLHandshakeResult::WANT_READ:
            return true;  // 等待下次 EPOLLIN

        case SSLHandshakeResult::WANT_WRITE:
            if (modify_epoll_cb_) {
                modify_epoll_cb_(fd, EPOLLIN | EPOLLOUT);  // 添加 EPOLLOUT
            }
            return true;

        case SSLHandshakeResult::ERROR:
            return false;
    }

    return false;
}

/**
 * @brief 处理客户端可写事件（EPOLLOUT）
 * @return true 连接存活，false 需要关闭
 *
 * SSL 握手未完成时：利用 EPOLLOUT 就绪继续发送握手数据。
 * 握手已完成或非 SSL 连接：返回 true（无需特殊处理）。
 */
bool HttpConnection::handleWrite() {
    if (ssl && !ssl->isHandshakeComplete()) {
        return handleSslHandshake();
    }
    return true;
}

/**
 * @brief 处理客户端可读事件（TcpServer 事件循环的主入口）
 * @return true 连接存活，false 需要关闭
 *
 * 分发逻辑（按优先级）：
 *   1. close_after_write 检查
 *   2. SSL 握手未完成 -> handleSslHandshake()
 *   3. SSL 加密读取 -> ssl->read() 或 recv() 明文读取
 *   4. 读取结果判定（EAGAIN 处理 / 连接关闭）
 *   5. WebSocket vs HTTP 数据分发
 *   6. HTTP 解析循环
 */
bool HttpConnection::handleRead(){

	// 如果上一次响应发送失败，直接关闭连接
    if (close_after_write) {
        return false;
    }	

	// ==================== SSL 握手路径 ====================
	/**
	 * 如果连接使用了 SSL 但握手尚未完成，本次 EPOLLIN 事件意味着
	 * 客户端发送了握手数据（如 ClientHello、ClientKeyExchange 等）。
	 * 调用 handleSslHandshake() 推进握手流程。
	 */
	if (ssl && !ssl->isHandshakeComplete()) {
	    return handleSslHandshake();
	}

	// ==================== 读取数据（SSL 解密或明文 recv） ====================
	char buf[4096];
	ssize_t n;

	if (ssl) {
	    /**
	     * HTTPS：SSL_read 解密数据
	     * 内部流程：读取 TLS 记录 -> 解密 -> 验证 HMAC -> 写入 buf
	     * 返回值与 recv() 语义一致
	     */
	    n = ssl->read(buf, sizeof(buf) - 1);
	} else {
	    // HTTP：recv 读取明文
	    n = recv(fd, buf, sizeof(buf) - 1, 0);
	}

	if (n <= 0) {
	    /**
	     * n == 0：对端正常关闭（TCP FIN 或 TLS close_notify）
	     * n < 0 && EAGAIN：SSL_read 在非阻塞 socket 上数据暂不可用
	     *   -> 返回 true，等待下次 EPOLLIN 事件
	     * n < 0 && 其他：真正的读取错误 -> 返回 false 关闭连接
	     */
	    if (ssl && n < 0 && errno == EAGAIN) {
	        return true;
	    }
	    return false;
    }

	/**
	 * WebSocket 模式检测
	 *
	 * 如果此连接已完成 WebSocket 升级握手（is_websocket=true），
	 * 后续收到的数据按 WebSocket 帧格式处理，不再经过 HTTP 解析。
	 * 调用 handleWsFrame 解析帧并分发消息。
	 */
	if (is_websocket) {
		return handleWsFrame(reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(n));
	}

	// HTTP 模式：追加到读缓冲区
	read_buffer.append(buf, n);


	// 防止超大请求头耗尽内存（MAX_HEADER_SIZE = 8KB）
    if (read_buffer.size() > MAX_HEADER_SIZE) {
        std::cerr << "请求头过大，断开连接 fd=" << fd << std::endl;
        return false;
    }

	refreshTimer();   // 收到数据，重置超时计时器

	/**
	 * 循环解析多个请求（支持 HTTP/1.1 Pipelining）
	 *
	 * TCP 缓冲区可能包含多个完整 HTTP 请求，
	 * 此循环逐个解析直到读缓冲区中无完整请求头。
	 * 每次成功解析后 tryParseRequest 会删除已处理的数据。
	 */
	while(1){

		std::string method, url, version;
		int content_length = 0;

		// 尝试解析一个完整的请求头部（数据不足时 break 等下次 recv）
		if (!tryParseRequest(method, url, version, content_length)) {
            break;
        }

        //std::cout << "处理请求: " << method << " " << url << std::endl;

        // 路由到对应方法处理器
        processRequest(method, url, version, content_length);
	}

	return true;
}

/**
 * @brief 尝试从读缓冲区解析一个完整的 HTTP 请求头部
 * @param method         [输出] HTTP 方法
 * @param url            [输出] 请求 URL
 * @param version        [输出] HTTP 版本
 * @param content_length [输出] Content-Length 值（无则为 0）
 * @return true 成功解析，false 数据不足或格式错误
 *
 * 解析步骤：
 *   1. 查找 \r\n\r\n（HTTP 头部结束标记）-> 找不到则数据不足
 *   2. 调用 parseRequestLine 解析请求行
 *   3. 提取 Content-Length 头部（用于 POST body 大小判断）
 *   4. 提取 Range 头部（用于断点续传），存入 range_header
 *   5. 检查是否为 WebSocket 升级请求（在删除缓冲区之前）
 *      -> 如果是，调用 handleWebSocketUpgrade 完成握手
 *   6. 从 read_buffer 擦除已处理的头部数据
 */
bool HttpConnection::tryParseRequest(std::string& method, std::string& url, std::string& version, int& content_length){

	// 查找 HTTP 头部结束标记 \r\n\r\n（连续两个 CRLF = 空行）
	size_t header_end = read_buffer.find("\r\n\r\n");
	// 头部不完整，等待更多数据
	if(header_end == std::string::npos){
		return false;
	}

	// 提取完整头部字符串（含结尾的 \r\n\r\n，共 header_end+4 字节）
	std::string header = read_buffer.substr(0, header_end+4);

	// 解析请求行（GET /path HTTP/1.1）
	if (!parseRequestLine(header, method, url, version)) {
        sendError(fd, 400, "Bad Request");   // 请求行格式错误
        read_buffer.erase(0, header_end + 4);   // 删除这个无效请求
		LOG(client_ip + " " + std::to_string(fd) + " \"" + method + " " + url + "\" 400 -");
        return false;
    }

	// ==================== 提取 Content-Length 头部 ====================
	// Content-Length 指示 body 的字节数（POST 请求通常包含此头部）
	// "Content-Length:" 共 15 个字符，pos+15 指向值起始位置
	size_t pos = header.find("Content-Length:");

	if(pos != std::string::npos){

		size_t end = header.find("\r\n", pos);   // 该行结束位置
		std::string len_str = header.substr(pos+15, end-pos-15);

		// 去除头尾空白
		size_t first = len_str.find_first_not_of(" \t");
		size_t last = len_str.find_last_not_of(" \t");

        if (first != std::string::npos) {
            len_str = len_str.substr(first, last - first + 1);
        }

        content_length = std::stoi(len_str);   // 字符串 -> 整数
	}

	// ==================== 提取 Range 头部 ====================
	// Range: bytes=start-end -> 用于 HTTP 断点续传
	size_t range_pos = header.find("Range:");

	if(range_pos != std::string::npos){

		size_t range_end = header.find("\r\n", range_pos);
		// "Range:" 共 6 个字符，跳过它提取后面的值部分
		range_header = header.substr(range_pos+6, range_end - range_pos - 6);

		// 去除前后空白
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

	/**
	 * ==================== WebSocket 升级检测 ====================
	 *
	 * 在删除缓冲区数据之前检查是否为 WebSocket 升级请求。
	 * 检测条件（RFC 6455）：
	 *   1. Upgrade: websocket 头部
	 *   2. Connection: Upgrade 头部
	 *   3. Sec-WebSocket-Key 头部
	 *
	 * 如果是升级请求：
	 *   - 调用 handleWebSocketUpgrade 完成 101 握手响应
	 *   - 设置 is_websocket = true
	 *   - 注册到 WebSocketManager
	 *   - 从缓冲区删除升级请求
	 *   - 返回 false（不再按 HTTP 请求处理此次数据）
	 *
	 * g_ws_enabled 由配置文件 ws_enabled 项控制，可禁用 WebSocket。
	 */
	if (g_ws_enabled) {
		std::string ws_key;
		if (isWebSocketUpgrade(header, ws_key)) {
			// 完成 WebSocket 握手，设置升级标志，注册到管理器
			handleWebSocketUpgrade(ws_key);
			// 从缓冲区移除已处理的升级请求
			read_buffer.erase(0, header_end + 4);
			return false;   // 不再按 HTTP 请求处理
		}
	}

	// 从缓冲区移除已经处理的请求头部（body 数据保留等待 tryParseBody）
	read_buffer.erase(0, header_end+4);
	return true;
}

/**
 * @brief 处理一个完整的 HTTP 请求（方法路由分发）
 * @param method         HTTP 方法
 * @param url            请求 URL
 * @param version        HTTP 版本
 * @param content_length Content-Length 值（0 表示无 body）
 *
 * 路由规则：
 *   - /favicon.ico -> handleFavicon()（浏览器图标请求，特殊处理）
 *   - GET  -> handleGET(url)
 *   - POST -> tryParseBody() + handlePOST(url, body)
 *   - HEAD -> handleHEAD(url)
 *   - 其他 -> 405 Method Not Allowed
 */
void HttpConnection::processRequest(const std::string& method, const std::string& url, const std::string& version, int content_length){

	// /favicon.ico 在路由开始处拦截（浏览器自动请求）
	if (url == "/favicon.ico") {
        handleFavicon();
        return;
    }

	if(method == "GET"){

		handleGET(url);

	}
	else if (method == "POST"){

		// POST 需要先解析 body
		std::string body;
		if (!tryParseBody(content_length, body)) {
			// body 数据尚未完整收到，返回 400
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

		// 不支持的方法
		sendError(fd, 405, "Method Not Allowed");
		LOG(client_ip + " " + std::to_string(fd) + " \"" + method + " " + url + "\" 405 -");

	}
}

/**
 * @brief 尝试从读缓冲区中解析出完整的请求 body
 * @param content_length Content-Length 值（期望的 body 字节数）
 * @param body           [输出] 解析出的 body 字符串
 * @return true 成功获取完整 body，false 数据不足需等待
 *
 * 情况：
 *   - content_length <= 0：无请求体，返回 true，body 为空
 *   - read_buffer.size() >= content_length：数据足够，提取 body
 *   - read_buffer.size() < content_length：数据不足，返回 false 等下次 recv
 */
bool HttpConnection::tryParseBody(int content_length, std::string& body){

	// 没有请求内容（GET/HEAD 等），直接返回 true
	if(content_length <= 0){
		body.clear();
		return true;
	}

	// 缓冲区数据不够，等待下次 recv（TCP 流式传输，body 可能分多次到达）
    if (read_buffer.size() < static_cast<size_t>(content_length)) {
        return false;
    }

	// 提取 body（前 content_length 字节）并从缓冲区删除
	body = read_buffer.substr(0, content_length);

	read_buffer.erase(0, content_length);
	return true;
}

/**
 * @brief 处理 GET 请求
 * @param url 请求的 URL 路径
 *
 * 两条处理路径：
 *   线程池可用 -> 提交 lambda 异步处理（文件检查、mmap、响应构造）
 *   线程池不可用 -> 主线程同步处理（阻塞 epoll，仅作回退）
 *
 * 异步处理中包括目录浏览逻辑：
 *   如果 URL 指向目录，先检查 index.html，不存在则生成目录列表。
 */
void HttpConnection::handleGET(const std::string& url){

	// 捕获当前请求的客户端 IP 和 Range 头部
	std::string ip = client_ip;
	std::string range = range_header;

	if(g_pool){

		//std::cout << "-----线程工作-----" << std::endl;

		/**
		 * 异步处理：将文件 I/O 提交给线程池
		 * lambda 按值捕获 fd/url/ip/range，保证在工作线程执行时数据有效。
		 * 注意：lambda 中不能访问 this（HttpConnection 可能已销毁）。
		 */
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

			// ==================== 目录浏览处理 ====================
			if(S_ISDIR(file_stat.st_mode)){

				// URL 指向目录：先检查 index.html，不存在则生成目录列表
				std::string index_path = file_path;
				if (index_path.back() != '/') index_path += '/';
                index_path += "index.html";

				struct stat index_stat;

				// 检查 index.html 是否存在且为普通文件
				if(stat(index_path.c_str(), &index_stat) == 0 && S_ISREG(index_stat.st_mode)){

					// 有 index.html，按文件处理
					generateGetResponse(fd, url, ip, range, true);

				}
				else{

					// 没有 index.html，生成目录列表 HTML 页面
					std::string listing = generateDirectoryListing(file_path, url);
					if (listing.empty()) {
                        sendError(fd, 500, "Internal Server Error");
                        return;
                    }

					// 构造 HTTP 响应（头 + 目录列表 HTML 正文）
					std::string response =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/html; charset=UTF-8\r\n"
                        "Content-Length: " + std::to_string(listing.size()) + "\r\n"
                        "Connection: keep-alive\r\n"
                        "\r\n" + listing;

					// 入队由主线程发送
					enqueueResponse(fd, response);

					LOG(ip + " " + std::to_string(fd) + " \"GET " + url + "\" 200 " + std::to_string(listing.size()) + " (目录列表)");

				}

				return;
			}

			// URL 指向的不是普通文件 -> 404
			if(!S_ISREG(file_stat.st_mode)){
				sendError(fd, 404, "Not Found");
                return;
			}

			// 普通文件的 GET 请求：工作线程中执行 open + mmap + 响应构造
			generateGetResponse(fd, url, ip, range, true);

		});

	}
	else{

		/**
		 * 同步回退路径：线程池不可用时，主线程直接处理
		 * 此路径会阻塞 epoll 事件循环，仅作极端情况的最后手段。
		 */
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
        // 同步发送：sendResponseHead + mmap + sendAll
        sendResponseHead(fd, 200, getMimeType(file_path), file_stat.st_size);
        int src_fd = open(file_path.c_str(), O_RDONLY);

		if(src_fd >= 0){

			void* addr = mmap(nullptr, file_stat.st_size, PROT_READ, MAP_PRIVATE, src_fd, 0);
            close(src_fd);   // mmap 后关闭文件 fd

            if (addr != MAP_FAILED) {

                sendAll(fd, static_cast<const char*>(addr), file_stat.st_size);
                munmap(addr, file_stat.st_size);   // 解除映射

			}
		}
	}

}

/**
 * @brief 处理 POST 请求
 * @param url  请求的 URL
 * @param body 请求体内容
 *
 * 构造 JSON 确认响应（包含 status/url/received 字段），
 * 在主线程直接发送（JSON 构造是纯计算，无阻塞 I/O）。
 * 发送失败时设置 close_after_write = true。
 */
void HttpConnection::handlePOST(const std::string& url, const std::string& body){

	// 构造 JSON 响应体
    std::string response_body = "{\"status\":\"ok\",\"url\":\"" + url +
                                "\",\"received\":\"" + body + "\"}";
    std::string response = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: application/json\r\n"
                           "Content-Length: " + std::to_string(response_body.size()) + "\r\n"
                           "Connection: keep-alive\r\n"
                           "\r\n" + response_body;

    /**
     * 主线程直接发送（POST 无耗时操作，不经过线程池和响应队列）
     * sendAll 在正常网络条件下发送短 JSON 响应很快，风险可控。
     */
    if (!sendAll(fd, response.c_str(), response.size())) {

        close_after_write = true;   // 发送失败，标记连接待关闭
    }

	LOG(client_ip + " " + std::to_string(fd) + " \"POST " + url + "\" 200 " + std::to_string(response_body.size()));


}

/**
 * @brief 处理 HEAD 请求（仅返回响应头，不返回正文）
 * @param url 请求的 URL
 *
 * 与 GET 逻辑相同，但 send_body=false 指示 generateGetResponse 仅发送头部。
 * HEAD 用于获取资源元信息（大小、类型等），常用于缓存验证。
 */
void HttpConnection::handleHEAD(const std::string& url){

	std::string ip = client_ip;
	std::string range = range_header;

	if(g_pool){

		// 异步路径：提交到线程池，send_body=false
		g_pool->submit([fd = this->fd, url, ip, range](){
			generateGetResponse(fd, url, ip, range, false);
		});
	}
	else{

		// 同步回退：直接构造并发送仅包含头部的响应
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

        // 构造仅含头部的响应（无响应体）
        std::string head = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: " + getMimeType(file_path) + "\r\n"
                           "Content-Length: " + std::to_string(file_stat.st_size) + "\r\n"
                           "Connection: keep-alive\r\n"
                           "\r\n";

        enqueueResponse(fd, head);
    }


}

/**
 * @brief 处理 /favicon.ico 请求（浏览器标签页图标）
 *
 * 浏览器自动请求此路径。处理策略：
 *   文件存在 -> 返回文件内容（200 OK）
 *   文件不存在 -> 返回 204 No Content（浏览器保留原有图标）
 */
void HttpConnection::handleFavicon(){

	std::string file_path = WEB_ROOT + "/favicon.ico";   // favicon 文件路径
	std::string ip = client_ip;
	std::string range = range_header;

	struct stat file_stat;
	stat(file_path.c_str(), &file_stat);
	// 检查 favicon.ico 是否存在且为普通文件
	bool has_icon = stat(file_path.c_str(), &file_stat) == 0 && S_ISREG(file_stat.st_mode);

	if (has_icon) {

		// 文件存在：异步（或同步回退）返回文件内容
		if(g_pool){

			// 异步路径：提交到线程池
			g_pool->submit([fd = this->fd, url = std::string("/favicon.ico"), ip, range](){

				generateGetResponse(fd, url, ip, range, true);

			});
		}
		else{

			// 同步回退：sendResponseHead + mmap + sendAll
			sendResponseHead(fd, 200, "image/x-icon", file_stat.st_size);

			int src_fd = open(file_path.c_str(), O_RDONLY);
            if (src_fd >= 0) {

                void* addr = mmap(nullptr, file_stat.st_size, PROT_READ, MAP_PRIVATE, src_fd, 0);

				close(src_fd);
                if (addr != MAP_FAILED) {

					// 发送失败时标记连接待关闭
					if(!sendAll(fd, static_cast<const char*>(addr), file_stat.st_size)){

						close_after_write = true;
					}

					munmap(addr, file_stat.st_size);
                }
            }
		}
	}
	else {
        /**
         * 文件不存在，返回 204 No Content
         *
         * 204 响应表示请求成功但无内容（不同于 404）。
         * 浏览器收到 204 后保持原有图标不变。
         * 204 响应必须仅含头部和空行，不能有响应体。
         */
        std::string response = "HTTP/1.1 204 No Content\r\n"
                               "Connection: keep-alive\r\n"
                               "\r\n";

        if (!sendAll(fd, response.c_str(), response.size())) {

        	close_after_write = true;
    	}
    }

	// 记录 favicon 访问日志
	LOG(client_ip + " " + std::to_string(fd) + " \"GET /favicon.ico\" " + std::to_string(has_icon ? 200 : 204) + " -");

}

// ==================== WebSocket 相关实现 ====================

/**
 * @brief 检测 GET 请求是否为有效的 WebSocket 升级请求
 *
 * 根据 RFC 6455 Section 4.2.1 解析 HTTP 请求头，
 * 检查 WebSocket 升级所需的三个必要条件：
 *   1. Upgrade 头部值为 "websocket"（不区分大小写）
 *   2. Connection 头部值包含 "upgrade"（不区分大小写）
 *   3. Sec-WebSocket-Key 头部存在且能提取出 base64 编码的 key 值
 *
 * 解析策略：逐行扫描 HTTP 头部字段（以 \r\n 分隔），
 * 对字段名和值做不区分大小写的比较。
 *
 * @param header HTTP 请求头完整文本（含 \r\n 分隔符）
 * @param ws_key [输出] 提取出的 Sec-WebSocket-Key 值（base64 编码字符串）
 * @return true 表示这是一个有效的 WebSocket 升级请求
 */
bool isWebSocketUpgrade(const std::string& header, std::string& ws_key) {
	bool has_upgrade = false;      // 是否有 Upgrade: websocket 头部
	bool has_connection = false;   // 是否有 Connection: ... upgrade ... 头部
	bool has_key = false;          // 是否有 Sec-WebSocket-Key 头部

	// 逐行检查 HTTP 头部字段（以 \r\n 分隔）
	size_t pos = 0;
	while (pos < header.size()) {
		size_t line_end = header.find("\r\n", pos);
		if (line_end == std::string::npos) break;

		std::string line = header.substr(pos, line_end - pos);

		// 将行转为小写以进行不区分大小写的比较
		std::string lower = line;
		for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

		// 检查 Upgrade 头部：值必须为 "websocket"
		if (lower.find("upgrade:") == 0) {
			size_t colon = lower.find(':');
			std::string val = line.substr(colon + 1);
			// 去除首尾空白
			size_t first = val.find_first_not_of(" \t");
			size_t last = val.find_last_not_of(" \t");
			if (first != std::string::npos && last != std::string::npos) {
				val = val.substr(first, last - first + 1);
			}
			// 转为小写后比较
			for (auto& c : val) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (val == "websocket") {
				has_upgrade = true;
			}
		}

		// 检查 Connection 头部：值必须包含 "upgrade"
		if (lower.find("connection:") == 0) {
			size_t colon = lower.find(':');
			std::string val = lower.substr(colon + 1);
			if (val.find("upgrade") != std::string::npos) {
				has_connection = true;
			}
		}

		// 检查 Sec-WebSocket-Key 头部：提取 key 值
		if (lower.find("sec-websocket-key:") == 0) {
			size_t colon = line.find(':');
			std::string val = line.substr(colon + 1);
			// 去除首尾空白
			size_t first = val.find_first_not_of(" \t");
			size_t last = val.find_last_not_of(" \t");
			if (first != std::string::npos && last != std::string::npos) {
				ws_key = val.substr(first, last - first + 1);
				has_key = true;
			}
		}

		pos = line_end + 2;  // 跳过 \r\n（移动 2 字节）
	}

	// 三个条件全部满足才算有效的 WebSocket 升级请求
	return has_upgrade && has_connection && has_key;
}

/**
 * @brief 完成 WebSocket 升级握手
 *
 * 根据 RFC 6455 Section 4.2.2 执行服务器端握手流程：
 *   1. 调用 computeWebSocketAccept() 计算 Sec-WebSocket-Accept 值
 *   2. 构造 HTTP 101 Switching Protocols 响应
 *   3. 发送握手响应给客户端
 *   4. 设置 is_websocket = true（后续数据按帧格式处理）
 *   5. 将 fd 注册到 WebSocketManager（全局连接管理器）
 *
 * 响应格式（RFC 6455）：
 *   HTTP/1.1 101 Switching Protocols
 *   Upgrade: websocket
 *   Connection: Upgrade
 *   Sec-WebSocket-Accept: <base64_encoded_sha1>
 *   （空行）
 *
 * @param ws_key 客户端请求中的 Sec-WebSocket-Key 值
 */
void HttpConnection::handleWebSocketUpgrade(const std::string& ws_key) {
	/**
	 * 计算 Accept Key
	 *
	 * computeWebSocketAccept 在 websocket.cpp 中实现：
	 *   SHA1( client_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11" )
	 *   结果进行 Base64 编码
	 */
	std::string accept_key = computeWebSocketAccept(ws_key);

	// 构造 HTTP 101 握手响应
	std::string response =
		"HTTP/1.1 101 Switching Protocols\r\n"
		"Upgrade: websocket\r\n"
		"Connection: Upgrade\r\n"
		"Sec-WebSocket-Accept: " + accept_key + "\r\n"
		"\r\n";

	// 发送握手响应（sendAll 确保完整发送）
	if (!sendAll(fd, response.c_str(), response.size())) {
		// 发送失败，标记连接待关闭
		close_after_write = true;
		return;
	}

	/**
	 * 设置 WebSocket 模式标志
	 *
	 * 设为 true 后，handleRead() 中后续收到的数据将
	 * 不再经过 HTTP 解析，而是直接交给 handleWsFrame() 按帧格式处理。
	 */
	is_websocket = true;

	// 注册到全局 WebSocket 连接管理器（用于广播、遍历等场景）
	WebSocketManager::getInstance().addConnection(fd);

	LOG(client_ip + " " + std::to_string(fd) + " WebSocket 升级成功");
}

/**
 * @brief 处理 WebSocket 帧数据（升级后替代 HTTP 解析）
 *
 * TCP 是流式传输，单次 recv() 可能：
 *   - 只收到部分帧（需等待下次 recv 补全）
 *   - 收到多个完整帧（需循环解析）
 *   - 帧边界与 recv 边界不对齐
 *
 * 处理方法：
 *   1. 将新数据追加到 ws_frame_buffer
 *   2. 检查缓冲区大小限制（128KB，防止恶意超大帧）
 *   3. 循环尝试从缓冲区解析完整帧（parseWsFrame）
 *   4. 每解析出一帧，调用 handleWsMessage 分发消息
 *   5. CLOSE 帧 -> 返回 false，通知关闭连接
 *
 * @param data 本次 recv 收到的原始字节数据
 * @param len  数据长度（字节）
 * @return true 连接存活，false 需要关闭
 */
bool HttpConnection::handleWsFrame(const uint8_t* data, size_t len) {
	// 将新收到的数据追加到帧接收缓冲区
	ws_frame_buffer.insert(ws_frame_buffer.end(), data, data + len);

	/**
	 * 限制缓冲区大小，防止恶意超大帧耗尽服务器内存
	 *
	 * WebSocket 协议允许最大帧大小由实现定义，
	 * 这里设置 128KB 的上限，超过则断开连接。
	 */
	constexpr size_t MAX_WS_BUFFER = 131072;  // 128KB
	if (ws_frame_buffer.size() > MAX_WS_BUFFER) {
		return false;
	}

	// 循环解析完整帧
	while (true) {
		WsFrame frame;
		size_t consumed = 0;   // parseWsFrame 返回已消费的字节数

		/**
		 * parseWsFrame 尝试从缓冲区解析一个完整帧
		 *
		 * 参数：
		 *   缓冲区数据、缓冲区大小、[输出] frame 结构、[输出] consumed
		 *
		 * 返回值：
		 *   true：成功解析出完整帧
		 *   false：数据不足（需等待更多数据）或格式错误
		 */
		bool ok = parseWsFrame(ws_frame_buffer.data(), ws_frame_buffer.size(), frame, consumed);
		if (!ok) {
			// 解析失败的处理：
			// - consumed==0 且缓冲区 >=2：至少应有最小帧头(2字节)，解析失败 -> 格式错误
			// - 否则：数据不足，等待下次 recv 补全
			if (consumed == 0 && ws_frame_buffer.size() >= 2) {
				// 至少有 2 字节（最小帧头），但解析失败 -> 格式错误，断开
				return false;
			}
			// 数据不足，退出循环等待更多数据
			break;
		}

		// 从缓冲区移除已消费的数据
		ws_frame_buffer.erase(ws_frame_buffer.begin(), ws_frame_buffer.begin() + static_cast<long>(consumed));

		// 分发消息处理（TEXT/BINARY/PING/PONG/CLOSE）
		handleWsMessage(fd, frame);

		// 如果收到 CLOSE 帧，handleWsMessage 已回复 CLOSE 并从管理器移除
		if (frame.opcode == WsOpcode::CLOSE) {
			return false;   // 通知 TcpServer 关闭此连接
		}
	}

	return true;   // 连接仍存活，等待更多帧数据
}