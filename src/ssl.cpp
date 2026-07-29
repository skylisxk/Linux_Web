#include "ssl.h"
#include <cstring>
#include <iostream>
#include <openssl/ssl.h>
#include <openssl/err.h>

std::unordered_map<int, SSL*> g_ssl_map;

std::mutex g_ssl_map_mutex;

void register_SSL_fd(int fd, SSL* ssl){
    std::lock_guard<std::mutex> lock(g_ssl_map_mutex);
    g_ssl_map[fd] = ssl;
}

void unregister_SSL_fd(int fd){
    std::lock_guard<std::mutex> lock(g_ssl_map_mutex);
    g_ssl_map.erase(fd);
}

SSL* get_SSL_fd(int fd){
    std::lock_guard<std::mutex> lock(g_ssl_map_mutex);
    auto it = g_ssl_map.find(fd);
    return (it != g_ssl_map.end()) ? it->second : nullptr;
}

SSLContext::SSLContext(){

    // 初始化OpenSSL库
    SSL_library_init();
    SSL_load_error_strings();
    OpenSSL_add_ssl_algorithms();

    // 创建上下文
    ctx = SSL_CTX_new(TLS_server_method());

    if(!ctx){

        std::cerr << "[SSL] SSL_CTX_new 失败" << std::endl;
        ERR_print_errors_fp(stderr);
        return;
    }

    // 最低版本1.2，并禁用TLS压缩
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_COMPRESSION);

    // 启用部分写入功能,避免阻塞
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE);

}

SSLContext::~SSLContext(){

    if(ctx)     SSL_CTX_free(ctx);
}

bool SSLContext::loadCertificate(const std::string& cert_path, const std::string& key_path) {

    if (!ctx) {
        std::cerr << "[SSL] SSL_CTX 未初始化，无法加载证书" << std::endl;
        return false;
    }

    // 加载证书和私钥(PEM格式)
    if(SSL_CTX_use_certificate_file(ctx, cert_path.c_str(), SSL_FILETYPE_PEM) <= 0){

        std::cerr << "[SSL] 加载证书失败: " << cert_path << std::endl;
        ERR_print_errors_fp(stderr);
        return false;
    }

    if(SSL_CTX_use_PrivateKey_file(ctx, key_path.c_str(), SSL_FILETYPE_PEM) <= 0){

        std::cerr << "[SSL] 加载私钥失败: " << key_path << std::endl;
        ERR_print_errors_fp(stderr);
        return false;
    }

    // 验证证书和私钥是否匹配
    if(SSL_CTX_check_private_key(ctx) != 1){

        std::cerr << "[SSL] 证书与私钥不匹配" << std::endl;
        ERR_print_errors_fp(stderr);
        return false;
    }

    std::cout << "[SSL] 证书加载成功: " << cert_path << std::endl;
    return true;
}

SSL* SSLContext::createConnection(int fd) const{

    if (!ctx) {
        std::cerr << "[SSL] SSL_CTX 未初始化" << std::endl;
        return nullptr;
    }

    // 从上下文创建新的SSL连接对象
    SSL* ssl = SSL_new(ctx);

    if (!ssl) {
        std::cerr << "[SSL] SSL_new 失败" << std::endl;
        ERR_print_errors_fp(stderr);
        return nullptr;
    }

    // 绑定fd和ssl
    SSL_set_fd(ssl, fd);

    // 告诉OpenSSL是服务端的，调用的是accept
    SSL_set_accept_state(ssl);

    return ssl;
}

SSLConnection::SSLConnection(SSL* ssl_)
    : ssl(ssl_), handshake_complete(false)
{

}

SSLConnection::~SSLConnection(){

    if(ssl){
        SSL_shutdown(ssl);
        SSL_free(ssl);
    }
}

SSLHandshakeResult SSLConnection::doHandshake(){

    if (handshake_complete) {
        return SSLHandshakeResult::COMPLETE;
    }

    // SSL_accept() 执行服务端 TLS 握手
    int ret = SSL_accept(ssl);

    if (ret == 1) {
        // 握手成功完成
        handshake_complete = true;
        std::cout << "[SSL] 握手完成 fd=" << SSL_get_fd(ssl) << std::endl;
        return SSLHandshakeResult::COMPLETE;
    }

    if (ret == 0) {
        // TLS 协议层关闭（握手阶段收到 close_notify 是异常的）
        std::cerr << "[SSL] 握手期间 SSL 层关闭" << std::endl;
        ERR_print_errors_fp(stderr);
        return SSLHandshakeResult::ERROR;
    }

    // ret < 0 时检查错误
    int err = SSL_get_error(ssl, ret);

    switch (err) {
        case SSL_ERROR_WANT_READ:
            // 需要从客户端读取更多握手数据
            return SSLHandshakeResult::WANT_READ;

        case SSL_ERROR_WANT_WRITE:
            //需要向客户端发送握手数据
            return SSLHandshakeResult::WANT_WRITE;

        case SSL_ERROR_SYSCALL:
            // 底层 socket 系统调用错误
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // socket 暂时不可用，等待下次 epoll 事件
                return SSLHandshakeResult::WANT_READ;
            }
            std::cerr << "[SSL] 握手 syscall 错误: " << strerror(errno) << std::endl;
            return SSLHandshakeResult::ERROR;

        case SSL_ERROR_SSL:            
            //TLS 协议层错误
            std::cerr << "[SSL] 握手协议错误" << std::endl;
            ERR_print_errors_fp(stderr);
            return SSLHandshakeResult::ERROR;

        default:
            // 未知错误
            std::cerr << "[SSL] 握手未知错误码: " << err << std::endl;
            return SSLHandshakeResult::ERROR;
    }
}

// buf 接收缓冲区，len缓冲区大小
ssize_t SSLConnection::read(char* buf, size_t len){

    if (!handshake_complete) {
        return -1;  // 握手未完成时不应调用 read
    }

    // 相当于recv()
    int n = SSL_read(ssl, buf, static_cast<int>(len));

    if (n > 0) {
        return n;  // 成功读取到明文数据
    }

    if (n == 0) { 
        return 0;
    }

    // n < 0：检查错误类型
    int err = SSL_get_error(ssl, n);

    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        //非阻塞操作：数据暂不可用或需要续 TLS 会话
        errno = EAGAIN;
        return -1;
    }

    // 真正的 SSL 读取错误（协议错误、证书过期等）
    return -1;
}

// data要发送的明文数据，len数据长度
int SSLConnection::write(const char* data, size_t len) {

    if (!handshake_complete) {
        return -1;  // 握手未完成时不应调用 write
    }

    // 相当于write
    int n = SSL_write(ssl, data, static_cast<int>(len));

    if(n <= 0){

        int err = SSL_get_error(ssl, n);

        if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
            
            //非阻塞操作：socket 发送缓冲区满或需要续 TLS 会话
            // 设置 errno=EAGAIN。在 sendAll() 的 while 循环中，
            // 这会通过 usleep(1000) 短暂让出 CPU 后重试。
             
            errno = EAGAIN;
        }
    }

    return n;

}