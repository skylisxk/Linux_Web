/**
 * @file    http.h
 * @brief   HTTP 协议处理模块
 *
 * 本文件是 HTTP 服务器的核心，定义了：
 *   - HTTP 请求解析函数（请求行、Content-Length、Range 头部）
 *   - URL 到文件路径的映射和安全检查
 *   - MIME 类型映射表
 *   - 响应头构造和文件发送（基于 mmap 的高性能文件传输）
 *   - 目录列表 HTML 生成
 *   - HttpConnection 类：管理单个客户端 HTTP 连接的完整生命周期
 *
 * HTTP 方法支持：
 *   - GET：返回文件内容或目录列表，支持 Range 断点续传
 *   - HEAD：仅返回响应头（用于缓存验证）
 *   - POST：接收 JSON 数据并返回确认响应
 *   - Favicon：特殊处理 /favicon.ico 请求
 *
 * 架构位置：
 *   TcpServer 接受连接后创建 HttpConnection，将 fd 的读事件
 *   分发给 HttpConnection::handleRead()。HTTP 解析在此完成，
 *   文件 I/O 提交给 ThreadPool（异步），响应通过 ResponseQueue 发送。
 */

#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <unordered_map>
#include <memory>
#include <functional>
#include <sys/types.h>

/** @brief 前置声明：线程池类，用于异步处理文件 I/O */
class ThreadPool;

/** @brief 前置声明：SSL 连接状态机（避免在 HTTP 头中暴露 OpenSSL 类型） */
class SSLConnection;

/** @brief 前置声明 OpenSSL 类型（仅用于 initSsl 参数类型） */
using SSL = struct ssl_st;

/** @brief 请求头最大大小限制（8KB），防止恶意超大请求头耗尽内存 */
static constexpr size_t MAX_HEADER_SIZE = 8192;

/**
 * @brief MIME 类型映射表
 *
 * 键为文件扩展名（含点号，如 ".html"），值为对应的 Content-Type。
 * 在 http.cpp 中初始化，查找失败时默认返回 "application/octet-stream"。
 */
extern std::unordered_map<std::string, std::string> mime_types;

/**
 * @brief 从原始 HTTP 请求头中解析请求行
 * @param request 原始 HTTP 请求字符串（包含完整头部）
 * @param method  [输出] HTTP 方法（GET / POST / HEAD）
 * @param url     [输出] 请求的 URL 路径
 * @param version [输出] HTTP 版本（HTTP/1.1 等）
 * @return true 表示解析成功，三个输出参数非空；false 表示格式错误
 *
 * 解析流程：
 *   1. 查找第一个 \r\n 确定请求行结束位置
 *   2. 使用 istringstream 按空格分割出 method、url、version
 *   3. 验证三者均非空
 */
bool parseRequestLine(const std::string& request,
                      std::string& method,
                      std::string& url,
                      std::string& version);

/**
 * @brief 根据 URL 获取文件路径，并进行安全检查
 * @param url       请求的 URL 路径
 * @param file_path [输出] 映射后的绝对文件路径
 * @return true 表示路径合法，false 表示检测到路径遍历攻击（如 ".."）
 *
 * 安全检查：
 *   - 将 "/" 映射为 "/index.html"（首页默认文档）
 *   - 检测 URL 中是否包含 ".."，防止路径遍历攻击
 *   - 将安全 URL 拼接到 WEB_ROOT 后得到绝对路径
 */
bool getFilePath(const std::string& url, std::string& file_path);

/**
 * @brief 根据文件扩展名获取 MIME 类型
 * @param file_path 文件路径（或文件名）
 * @return 对应的 Content-Type 字符串，未匹配到则返回 "application/octet-stream"
 *
 * 从文件路径中提取最后一个 '.' 之后的扩展名，在 mime_types 中查找。
 */
std::string getMimeType(const std::string& file_path);

/**
 * @brief 发送 HTTP 响应头
 * @param fd             客户端连接的文件描述符
 * @param code           HTTP 状态码
 * @param content_type   Content-Type 值
 * @param content_length Content-Length 值（off_t = long int）
 *
 * 构造包含状态行、Content-Type、Content-Length、Connection: keep-alive
 * 的标准 HTTP 响应头，然后调用 sendAll 发送。
 */
void sendResponseHead(int fd, int code, const std::string& content_type, off_t content_length);

/**
 * @brief 将文件内容通过 fd 发送给客户端（使用 mmap 提高性能）
 * @param fd        客户端连接的文件描述符
 * @param file_path 要发送的文件绝对路径
 * @param file_size 文件大小（字节）
 * @return true 表示发送成功，false 表示文件打开或 mmap 失败
 *
 * 发送流程：
 *   1. open() 打开文件
 *   2. mmap() 将文件映射到进程地址空间（零拷贝，减少内核态-用户态数据复制）
 *   3. close() 关闭文件描述符（mmap 映射后文件可关闭）
 *   4. sendResponseHead() 发送 200 OK 响应头
 *   5. sendAll() 发送映射区域的文件内容
 *   6. munmap() 解除内存映射
 */
bool sendFile(int fd, const std::string& file_path, off_t file_size);

/**
 * @brief 在线程池工作线程中执行：读取文件内容、构造完整响应、放入发送队列
 * @param fd        客户端连接的文件描述符
 * @param url       请求的 URL
 * @param client_ip 客户端 IP 地址（用于日志）
 * @param range     Range 头部值（空字符串表示无断点续传请求）
 * @param send_body true 表示发送响应体（GET），false 表示仅发送头（HEAD）
 *
 * 这是 GET/HEAD 请求处理的核心函数：
 *   1. 安全检查 URL -> 文件路径
 *   2. stat 检查文件存在性
 *   3. 解析 Range 头部（如 "bytes=0-1023"）
 *   4. 构造响应头（200 OK 或 206 Partial Content）
 *   5. 如需发送正文：open + mmap 映射文件，拼接到响应头后
 *   6. 通过 enqueueResponse() 将完整响应入队，由主线程发送
 *
 * 注意：此函数在工作线程中执行，不能直接操作 epoll 或连接状态。
 * 所有 I/O 结果（包括错误响应）都通过 sendError 或 enqueueResponse
 * 送回主线程。
 */
void generateGetResponse(int fd, const std::string& url, const std::string& client_ip,
    const std::string& range, bool send_body);

/**
 * @brief 生成目录列表的 HTML 页面
 * @param dir_path 服务器上的目录绝对路径
 * @param url      浏览器请求的 URL 路径（用于构造链接）
 * @return 格式化的 HTML 字符串，如果目录无法打开则返回空字符串
 *
 * 遍历目录中的所有条目（跳过 . 和 ..），按字母序排序，
 * 生成包含超链接的 HTML 表格。目录项以 "/" 结尾。
 */
std::string generateDirectoryListing(const std::string& dir_path, const std::string& url);

/**
 * @brief 检测 GET 请求是否包含 WebSocket 升级头
 *
 * 需要同时满足以下三个条件才返回 true（RFC 6455 Section 4.2.1）：
 *   1. 头中包含 "Upgrade: websocket"（不区分大小写）
 *   2. 头中包含 "Connection:" 且其值包含 "Upgrade"（不区分大小写）
 *   3. 头中包含 "Sec-WebSocket-Key:" 且能提取出 base64 编码的 key 值
 *
 * @param header HTTP 请求头完整文本
 * @param ws_key [输出] 若为升级请求，存放提取出的 Sec-WebSocket-Key 值
 * @return true 表示这是一个有效的 WebSocket 升级请求
 */
bool isWebSocketUpgrade(const std::string& header, std::string& ws_key);

/**
 * @class HttpConnection
 * @brief 管理单个客户端 HTTP 连接
 *
 * 每个客户端连接对应一个 HttpConnection 实例，存储在 TcpServer 的
 * connections 哈希表中。负责：
 *   - 接收 HTTP 请求数据
 *   - 解析 HTTP 协议（请求行、头部、body）
 *   - 路由到对应的 HTTP 方法处理器
 *   - 通过线程池异步处理 GET/HEAD 请求
 *   - 管理 Keep-Alive 连接状态
 *
 * 生命周期：
 *   - TcpServer::start() 中 accept 新连接时创建
 *   - handleRead() 返回 false 或连接超时时由 TcpServer 销毁
 *   - 析构函数自动 close(fd)
 */
class HttpConnection{

public:

    /**
     * @brief 构造一个 HTTP 连接处理器
     * @param fd     客户端连接的文件描述符（已设置为非阻塞）
     * @param is_ssl 是否为 HTTPS 连接（默认 false = 纯 HTTP）
     *
     * 对于 HTTPS 连接，构造后还需调用 initSsl() 创建 SSL 状态机。
     */
    explicit HttpConnection(int fd, bool is_ssl = false);

    /**
     * @brief 析构函数自动关闭 fd 并清理 SSL 状态
     *
     * 清理顺序：unregister_SSL_fd(fd) -> SSL_shutdown + SSL_free -> close(fd)
     */
    ~HttpConnection();

    /**
     * @brief 处理客户端可读事件（EPOLLIN）
     * @return true 表示连接仍然存活（继续保持），false 表示需要关闭
     *
     * 此函数由 TcpServer 的事件循环在检测到 fd 可读时调用。
     * 内部流程因连接类型而异：
     *
     * SSL 连接且握手未完成：
     *   -> handleSslHandshake() 推进 TLS 握手
     *
     * SSL 连接且握手已完成：
     *   -> ssl_->read() 读取解密数据，处理 EAGAIN
     *
     * 普通 HTTP 连接：
     *   1. 检查 close_after_write 标志（上次发送失败则直接关闭）
     *   2. recv() 读取数据追加到 read_buffer
     *   3. 检查缓冲区大小是否超过 MAX_HEADER_SIZE
     *   4. 刷新定时器
     *   5. 循环尝试解析和分发请求，直到无完整请求可解析
     */
    bool handleRead();

    /**
     * @brief 处理客户端可写事件（EPOLLOUT）
     * @return true 表示连接仍然存活，false 表示需要关闭
     *
     * 主要用途：
     *   1. SSL 握手期间：继续执行 doHandshake()（服务器需要向客户端
     *      发送 ServerHello、Certificate 等握手数据，但因 socket 发送
     *      缓冲区满而暂停，现在缓冲区已就绪）
     *   2. 后续可扩展：处理大型响应的分批发关
     */
    bool handleWrite();

    /**
     * @brief 初始化 SSL 连接状态（由 TcpServer 在 accept HTTPS 连接后调用）
     * @param ssl 由 SSLContext::createConnection() 创建的 SSL* 对象
     *
     * 创建 SSLConnection 对象并接管 SSL* 的所有权。
     * 必须在第一次 handleRead() 之前调用。
     */
    void initSsl(SSL* ssl);

    /**
     * @brief 设置 epoll 事件修改回调（由 TcpServer 注入）
     * @param cb 回调函数，参数为 (fd, events)
     *
     * HttpConnection 在 SSL 握手需要发送数据时，
     * 通过此回调通知 TcpServer 修改 epoll 事件掩码。
     *
     * 使用场景：
     *   - doHandshake 返回 WANT_WRITE -> 回调 (fd, EPOLLIN | EPOLLOUT)
     *   - doHandshake 返回 COMPLETE -> 回调 (fd, EPOLLIN)，移除 EPOLLOUT
     */
    using EpollModifyCb = std::function<void(int, uint32_t)>;
    void setModifyEpollCallback(EpollModifyCb cb);

    /** @return 此连接是否使用 SSL 加密 */
    bool isSsl() const { return ssl != nullptr; }

    /** @return 连接的文件描述符 */
    int getFd() const {return fd;};

    /**
     * @brief 刷新该连接的定时器
     *
     * 每次收到新数据时调用，将超时时间重置为当前时间 + CONNECTION_TIMEOUT 秒。
     */
    void refreshTimer();

    /**
     * @brief 设置客户端 IP 地址
     * @param ip 客户端 IP 地址字符串
     *
     * 由 TcpServer 在 accept 连接后调用，用于访问日志记录。
     */
    void setClientIP(const std::string& ip) { client_ip = ip; }

    /**
     * @brief 检查此连接是否已升级为 WebSocket 连接
     * @return true 表示该连接已完成 WebSocket 握手，后续数据应按帧格式解析
     */
    bool getIsWebSocket() const { return is_websocket; }

private:

    /** @brief 客户端连接的文件描述符 */
    int fd;
    /** @brief 是否为 HTTPS 连接（在构造函数中设置） */
    bool is_ssl_conn = false;
    /** @brief 读缓冲区：累积从客户端接收的原始 HTTP 数据 */
    std::string read_buffer;
    /**
     * @brief Keep-Alive 状态标记
     *
     * 当响应发送失败时置为 true，下次 handleRead 直接返回 false 关闭连接。
     * 这避免了在已经出现写错误的连接上继续处理数据。
     */
    bool close_after_write = false;
    /** @brief 客户端 IP 地址（用于访问日志） */
    std::string client_ip;

    /**
     * @brief 尝试从 read_buffer 中解析出一个完整的 HTTP 请求
     * @param method         [输出] HTTP 方法
     * @param url            [输出] 请求 URL
     * @param version        [输出] HTTP 版本
     * @param content_length [输出] Content-Length 头部值（无则为 0）
     * @return true 表示成功解析出一个完整的请求头部
     *
     * 解析流程：
     *   1. 查找 \r\n\r\n（头部结束标记）
     *   2. 调用 parseRequestLine 解析请求行
     *   3. 提取 Content-Length 头部（用于 POST body）
     *   4. 提取 Range 头部（用于断点续传），存入 range_header
     *   5. 从 read_buffer 中擦除已解析的头部数据
     *
     * 注意：此函数只解析头部，不解析 body。
     */
    bool tryParseRequest(std::string& method,
                         std::string& url,
                         std::string& version,
                        int& content_length);

    /**
     * @brief 处理一个完整的 HTTP 请求（路由分发）
     * @param method         HTTP 方法
     * @param url            请求 URL
     * @param version        HTTP 版本
     * @param content_length body 长度（POST 请求使用）
     *
     * 根据 URL 和方法进行路由：
     *   - /favicon.ico -> handleFavicon()
     *   - GET  -> handleGET(url)
     *   - POST -> 先 tryParseBody，再 handlePOST(url, body)
     *   - HEAD -> handleHEAD(url)
     *   - 其他 -> 405 Method Not Allowed
     */
    void processRequest(const std::string& method,
                        const std::string& url,
                        const std::string& version,
                        int content_length);

    /**
     * @brief 处理 GET 请求
     * @param url 请求的 URL 路径
     *
     * 核心逻辑：
     *   如果线程池可用(g_pool != nullptr)：
     *     提交 lambda 到线程池异步处理（文件检查、mmap、响应构造）
     *   否则（线程池不可用时的回退方案）：
     *     主线程同步处理（阻塞 epoll，仅作最后手段）
     *
     * 异步处理中包括目录浏览逻辑：
     *   如果 URL 指向目录，先检查 index.html，不存在则生成目录列表。
     */
    void handleGET(const std::string& url);

    /**
     * @brief 尝试从读缓冲区中解析出完整的请求 body
     * @param content_length 期望的 body 字节数（来自 Content-Length 头部）
     * @param body           [输出] 解析出的 body 字符串
     * @return true 表示成功读取完整 body，false 表示数据不足需等待下次 recv
     *
     * 如果 content_length <= 0，则 body 为空，直接返回 true。
     * 如果 read_buffer 中的数据量 >= content_length，则取出对应字节作为 body。
     * 否则返回 false，等待后续 recv 填充更多数据后重试。
     */
    bool tryParseBody(int content_length, std::string& body);

    /**
     * @brief 处理 POST 请求
     * @param url  请求的 URL 路径
     * @param body 请求体内容
     *
     * 构造一个简单的 JSON 响应，包含收到的 url 和 body。
     * POST 在主线程直接处理（无耗时操作），不经过线程池。
     * 发送失败时设置 close_after_write = true。
     */
    void handlePOST(const std::string& url, const std::string& body);

    /**
     * @brief 处理 HEAD 请求（仅返回响应头，不返回正文）
     * @param url 请求的 URL 路径
     *
     * 与 GET 处理逻辑相同，但通过 send_body=false 参数
     * 告知 generateGetResponse 只发送响应头。
     */
    void handleHEAD(const std::string& url);

    /**
     * @brief 处理 /favicon.ico 请求
     *
     * 浏览器会自动请求 /favicon.ico 作为标签页图标。
     * 如果 WEB_ROOT/favicon.ico 文件存在：
     *   - 异步（或同步回退）返回文件内容（200 OK）
     * 如果文件不存在：
     *   - 返回 204 No Content，告诉浏览器没有图标
     */
    void handleFavicon();

    /**
     * @brief Range 头部值（用于 HTTP 断点续传）
     *
     * 在 tryParseRequest 中从请求头提取，例如 "bytes=0-1023"。
     * 仅对当前处理的请求有效，每次解析新请求时会更新或清空。
     */
    std::string range_header;

    // ==================== WebSocket 相关成员 ====================

    /**
     * @brief WebSocket 升级标志
     *
     * 成功完成 HTTP Upgrade 握手后设为 true。
     * 设为 true 后，后续 recv 的数据将不再经过 HTTP 解析，
     * 而是直接通过 handleWsFrame 按 WebSocket 帧格式处理。
     */
    bool is_websocket = false;

    /**
     * @brief WebSocket 帧接收缓冲区
     *
     * 升级为 WebSocket 后收到的原始字节数据累积在此缓冲区中，
     * 由 handleWsFrame 逐帧解析。由于单个 recv() 可能只收到部分帧，
     * 需要缓冲区配合循环解析直到数据不足。
     */
    std::vector<uint8_t> ws_frame_buffer;

    // ==================== SSL/TLS 相关成员 ====================

    /**
     * @brief SSL 连接状态机（仅 HTTPS 连接非空）
     *
     * 使用 unique_ptr 管理 SSLConnection 的生命周期。
     * 对于纯 HTTP 连接（is_ssl_conn == false），此指针为 nullptr。
     *
     * 生命周期：
     *   - initSsl() 中创建（TcpServer accept 后调用）
     *   - 析构函数中自动销毁（unique_ptr 自动调用 SSLConnection 析构）
     */
    std::unique_ptr<SSLConnection> ssl;

    /**
     * @brief epoll 事件修改回调（由 TcpServer 注入）
     *
     * SSL 握手期间，当 doHandshake() 返回 WANT_WRITE 时，
     * HttpConnection 通过此回调通知 TcpServer 将 epoll 事件
     * 从 EPOLLIN 改为 EPOLLIN | EPOLLOUT。
     * 握手完成后，回调改回 EPOLLIN。
     */
    EpollModifyCb modify_epoll_cb_;

    /**
     * @brief 执行 SSL 握手续（由 handleRead/handleWrite 调用）
     * @return true 连接存活（握手进行中或完成），false 握手失败需关闭
     *
     * 在非阻塞 socket 上循环调用 SSL_accept()，根据返回结果：
     *   - COMPLETE：握手完成，通过回调移除 EPOLLOUT，后续 I/O 加密
     *   - WANT_READ：数据不足，等待下次 EPOLLIN（保持当前 epoll 事件不变）
     *   - WANT_WRITE：通过 modify_epoll_cb_ 添加 EPOLLOUT，等待下次 handleWrite
     *   - ERROR：返回 false 通知关闭连接
     *
     * 此方法在 handleRead() 和 handleWrite() 中均有调用，
     * 确保无论哪个方向的数据就绪，握手都能持续推进。
     */
    bool handleSslHandshake();

    /**
     * @brief 处理 WebSocket 升级握手
     *
     * 在 tryParseRequest 检测到 WebSocket 升级请求后立即调用。
     * 执行以下操作：
     *   1. 调用 computeWebSocketAccept 计算 Accept Key
     *   2. 构造 101 Switching Protocols 响应头并发送
     *   3. 设置 is_websocket = true
     *   4. 将 fd 注册到 WebSocketManager
     *
     * @param ws_key 客户端请求中的 Sec-WebSocket-Key 值
     */
    void handleWebSocketUpgrade(const std::string& ws_key);

    /**
     * @brief 处理 WebSocket 帧数据（升级后调用，替代 HTTP 解析）
     *
     * 将原始字节数据追加到 ws_frame_buffer，然后循环尝试解析完整帧。
     * 每解析出一个完整帧，调用 handleWsMessage 进行消息分发。
     * 若收到 CLOSE 帧或解析失败，返回 false 通知调用者关闭连接。
     *
     * @param data 本次 recv 收到的原始字节数据
     * @param len  数据长度（字节）
     * @return true 表示连接仍然存活，false 表示需要关闭连接
     */
    bool handleWsFrame(const uint8_t* data, size_t len);
};