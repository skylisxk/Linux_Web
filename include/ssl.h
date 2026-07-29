#pragma once
#include <string>
#include <memory>
#include <mutex>
#include <unordered_map>

using SSL_CTX = struct ssl_ctx_st;      // 全局配置
using SSL = struct ssl_st;

enum class SSLHandshakeResult{
    COMPLETE,    /**< 握手成功完成，后续可进行加密 I/O */
    WANT_READ,   /**< 需要从客户端读取更多握手数据（等待 EPOLLIN） */
    WANT_WRITE,  /**< 需要向客户端发送握手数据（需要 EPOLLOUT） */
    ERROR        /**< 握手失败（证书错误、协议不匹配等） */
};

// 全局配置，保存的是所有连接共享的信息
class SSLContext{

public:

    SSLContext();

    ~SSLContext();

    // 禁止拷贝，不能共享
    SSLContext(const SSLContext&) = delete;
    SSLContext& operator=(const SSLContext&) = delete;

    // 加载CA和私钥
    bool loadCertificate(const std::string&, const std::string&);
    
    // 为每个新 HTTPS 连接调用 createConnection() 创建 SSL* 对象
    SSL* createConnection(int) const;

    SSL_CTX* get() const {return ctx;}

    bool isReady() const {return ctx != nullptr;}

private:
    // ctx 全局唯一，保存的是服务器支持的版本，套件，CA，私钥
    SSL_CTX* ctx = nullptr;
};

// 每个客户端一个SSL连接
class SSLConnection{

public:

    explicit SSLConnection(SSL*);

    ~SSLConnection();

    SSLConnection(const SSLConnection&) = delete;
    SSLConnection& operator=(const SSLConnection&) = delete;

    // TLS握手
    SSLHandshakeResult doHandshake();

    // 读取解密后的数据, recv()
    ssize_t read(char*, size_t);

    // 写入加密的数据， send()
    int write(const char*, size_t);

    bool isHandshakeComplete() const {return handshake_complete;}

    SSL* get() const {return ssl;}

private:

    SSL* ssl = nullptr;
    bool handshake_complete = false;
};

// SSL 和 fd 映射表
extern std::unordered_map<int, SSL*> g_ssl_map;

extern std::mutex g_ssl_map_mutex;

// 注册fd到SSL映射
void register_SSL_fd(int, SSL*);

void unregister_SSL_fd(int);

// 查询fd是否注册为SSL链接
SSL* get_SSL_fd(int);