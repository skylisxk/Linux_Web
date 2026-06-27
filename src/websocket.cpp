/**
 * @file    websocket.cpp
 * @brief   RFC 6455 WebSocket 子系统实现
 *
 * 本文件实现了 websocket.h 中声明的所有函数和类，包括：
 *   - 自包含的 SHA-1 哈希算法（无外部依赖）
 *   - Base64 编码
 *   - WebSocket 升级握手（computeWebSocketAccept）
 *   - 帧解析（parseWsFrame）与帧构建（buildWsFrame）
 *   - WebSocketManager 单例连接管理器
 *   - 默认消息回显处理器（handleWsMessage）
 *
 * 本实现完全遵循 RFC 6455 规范，不依赖 OpenSSL 等第三方加密库。
 */

#include "websocket.h"
#include "utils.h"          // sendAll
#include <array>
#include <cstring>
#include <algorithm>        // std::min

// ==================== SHA-1 实现（公共领域） ====================

/**
 * @brief 32 位循环左移（辅助 SHA-1 计算）
 * @param x 要移位的值
 * @param n 左移位数（0~31）
 * @return 循环左移 n 位后的结果
 */
static uint32_t leftRotate(uint32_t x, size_t n) {
    return (x << n) | (x >> (32 - n));
}

/**
 * @brief 计算输入数据的 SHA-1 哈希值
 *
 * SHA-1（Secure Hash Algorithm 1）生成 160 位（20 字节）的哈希值。
 * 算法步骤（FIPS 180-4）：
 *   1. 填充：在消息末尾添加 0x80，然后填充 0x00 直到长度 ≡ 448 (mod 512)，
 *      最后追加 64 位大端序原始消息长度（单位：比特）
 *   2. 初始化 5 个 32 位哈希状态变量（H0~H4）
 *   3. 每 64 字节（512 比特）为一个消息块：
 *      a. 将 16 个 32 位字扩展为 80 个 32 位字（消息调度）
 *      b. 执行 80 轮压缩函数，每轮使用不同的逻辑函数 F 和常量 K
 *   4. 将最终 5 个 32 位哈希值以大端序打包输出
 *
 * @param input 输入字符串
 * @return 20 字节的 SHA-1 哈希值
 */
static std::array<uint8_t, 20> sha1(const std::string& input) {
    // 将输入字符串转换为字节数组
    std::vector<uint8_t> msg(input.begin(), input.end());

    // 原始消息的比特长度（用于填充）
    uint64_t bit_len = msg.size() * 8;

    // --- 填充（Padding）---
    // 步骤 1：在消息末尾追加一个 0x80 字节（二进制 10000000）
    msg.push_back(0x80);

    // 步骤 2：填充 0x00 直到 (消息长度 + 8) % 64 == 0
    // 最后 8 字节留给 64 位原始消息长度
    while ((msg.size() + 8) % 64 != 0) {
        msg.push_back(0x00);
    }

    // 步骤 3：以大端序追加 64 位原始消息比特长度
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<uint8_t>(bit_len >> (i * 8)));
    }

    // --- 初始化哈希状态 ---
    // 这 5 个常量来自 FIPS 180-4 第 6.1 节
    uint32_t h0 = 0x67452301;   // A
    uint32_t h1 = 0xEFCDAB89;   // B
    uint32_t h2 = 0x98BADCFE;   // C
    uint32_t h3 = 0x10325476;   // D
    uint32_t h4 = 0xC3D2E1F0;   // E

    // --- 按 64 字节块处理 ---
    for (size_t i = 0; i < msg.size(); i += 64) {
        // 消息调度：将 16 个 32 位大端序字扩展为 80 个 32 位字
        uint32_t w[80];

        // 前 16 个字直接从消息块中读取（大端序）
        for (int j = 0; j < 16; ++j) {
            w[j] = (static_cast<uint32_t>(msg[i + j * 4])     << 24) |
                   (static_cast<uint32_t>(msg[i + j * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[i + j * 4 + 2]) << 8)  |
                   (static_cast<uint32_t>(msg[i + j * 4 + 3]));
        }

        // 后 64 个字通过 XOR + 循环左移生成
        for (int j = 16; j < 80; ++j) {
            w[j] = leftRotate(w[j - 3] ^ w[j - 8] ^ w[j - 14] ^ w[j - 16], 1);
        }

        // 初始化本轮的工作变量
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;

        // 80 轮压缩函数
        for (int j = 0; j < 80; ++j) {
            uint32_t f, k;

            // 根据轮次选择逻辑函数 F 和常量 K
            if (j < 20) {
                // 第 0-19 轮：Ch 函数
                f = (b & c) | ((~b) & d);
                k = 0x5A827999;
            } else if (j < 40) {
                // 第 20-39 轮：Parity 函数
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            } else if (j < 60) {
                // 第 40-59 轮：Maj 函数
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDC;
            } else {
                // 第 60-79 轮：Parity 函数
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }

            // 核心压缩运算：temp = ROTL^5(a) + F(b,c,d) + e + K + W
            uint32_t temp = leftRotate(a, 5) + f + e + k + w[j];
            e = d;
            d = c;
            c = leftRotate(b, 30);
            b = a;
            a = temp;
        }

        // 将本轮结果累加到哈希状态
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    // --- 打包输出（大端序） ---
    std::array<uint8_t, 20> hash;
    auto pack = [&hash](int idx, uint32_t val) {
        hash[idx]     = static_cast<uint8_t>(val >> 24);
        hash[idx + 1] = static_cast<uint8_t>((val >> 16) & 0xFF);
        hash[idx + 2] = static_cast<uint8_t>((val >> 8) & 0xFF);
        hash[idx + 3] = static_cast<uint8_t>(val & 0xFF);
    };
    pack(0,  h0);
    pack(4,  h1);
    pack(8,  h2);
    pack(12, h3);
    pack(16, h4);

    return hash;
}

// ==================== Base64 编码 ====================

/// Base64 字母表：RFC 4648 标准编码表
static const char BASE64_CHARS[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/**
 * @brief 将二进制数据编码为 Base64 字符串
 *
 * 编码规则：
 *   - 每 3 个输入字节（24 比特）编码为 4 个 Base64 字符（每个 6 比特）
 *   - 剩余 1 字节时：补充 2 个 '=' 填充符
 *   - 剩余 2 字节时：补充 1 个 '=' 填充符
 *
 * @param data 指向原始字节数据的指针
 * @param len  数据长度（字节数）
 * @return Base64 编码后的字符串
 */
static std::string base64Encode(const uint8_t* data, size_t len) {
    std::string result;
    // 预分配空间：每 3 字节编码为 4 个 Base64 字符
    result.reserve(((len + 2) / 3) * 4);

    for (size_t i = 0; i < len; i += 3) {
        // 将最多 3 个字节打包为一个 32 位值（作为 24 位大端序使用）
        uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) n |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) n |= static_cast<uint32_t>(data[i + 2]);

        // 输出 4 个 Base64 字符
        result += BASE64_CHARS[(n >> 18) & 0x3F];
        result += BASE64_CHARS[(n >> 12) & 0x3F];
        // 可能的填充（=）
        result += (i + 1 < len) ? BASE64_CHARS[(n >> 6) & 0x3F] : '=';
        result += (i + 2 < len) ? BASE64_CHARS[n & 0x3F] : '=';
    }

    return result;
}

// ==================== WebSocket 握手 ====================

/// RFC 6455 Section 4.2.2 定义的魔数 GUID（Globally Unique Identifier）
static const char WS_GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::string computeWebSocketAccept(const std::string& key) {
    // 第 1 步：将客户端 Key 与魔数 GUID 拼接
    std::string combined = key + WS_GUID;

    // 第 2 步：计算拼接字符串的 SHA-1 哈希（20 字节）
    auto hash = sha1(combined);

    // 第 3 步：将哈希值 Base64 编码后返回
    return base64Encode(hash.data(), hash.size());
}

// ==================== 帧解析 ====================

bool parseWsFrame(const uint8_t* data, size_t len, WsFrame& frame, size_t& consumed) {
    // WebSocket 帧最小长度：2 字节（FIN+Opcode + MASK+Len，不含载荷）
    if (len < 2) {
        return false;
    }

    size_t pos = 0;

    // --- Byte 0：FIN + RSV1-3 + Opcode ---
    uint8_t byte0 = data[pos++];
    bool fin = (byte0 >> 7) & 0x01;           // FIN：最高位（bit 7）
    // RSV1-3：bits 6-4，按 RFC 6455 忽略（可后续扩展用）
    uint8_t opcode_val = byte0 & 0x0F;        // Opcode：低 4 位（bits 3-0）

    // --- Byte 1：MASK + Payload Length ---
    uint8_t byte1 = data[pos++];
    bool masked = (byte1 >> 7) & 0x01;        // MASK：最高位（bit 7）
    uint64_t payload_len = byte1 & 0x7F;      // 载荷长度：低 7 位（bits 6-0）

    // --- 扩展载荷长度 ---
    // 126：后续 2 字节为 uint16_t 大端序实际长度
    if (payload_len == 126) {
        if (len < pos + 2) return false;      // 数据不足
        payload_len = (static_cast<uint64_t>(data[pos])     << 8) |
                      (static_cast<uint64_t>(data[pos + 1]));
        pos += 2;
    }
    // 127：后续 8 字节为 uint64_t 大端序实际长度
    else if (payload_len == 127) {
        if (len < pos + 8) return false;      // 数据不足
        payload_len = 0;
        for (int i = 0; i < 8; ++i) {
            payload_len = (payload_len << 8) | static_cast<uint64_t>(data[pos + i]);
        }
        pos += 8;
    }

    // --- 掩码密钥 ---
    uint8_t mask_key[4] = {0, 0, 0, 0};
    if (masked) {
        if (len < pos + 4) return false;      // 数据不足
        mask_key[0] = data[pos];
        mask_key[1] = data[pos + 1];
        mask_key[2] = data[pos + 2];
        mask_key[3] = data[pos + 3];
        pos += 4;
    }

    // --- 载荷数据 ---
    // 限制最大载荷大小为 64KB，防止恶意大帧耗尽内存
    constexpr size_t MAX_PAYLOAD = 65536;
    if (payload_len > MAX_PAYLOAD) {
        return false;
    }
    if (len < pos + payload_len) {
        return false;                          // 数据不足
    }

    // 读取载荷数据，并去掩码
    std::vector<uint8_t> payload;
    payload.reserve(static_cast<size_t>(payload_len));
    for (uint64_t i = 0; i < payload_len; ++i) {
        uint8_t byte = data[pos + i];
        if (masked) {
            // 与掩码密钥的第 i % 4 个字节 XOR 解密
            byte ^= mask_key[i % 4];
        }
        payload.push_back(byte);
    }
    pos += static_cast<size_t>(payload_len);

    // --- 填充输出帧 ---
    frame.fin = fin;
    frame.masked = masked;
    // 将 opcode_val 映射到 WsOpcode 枚举
    // 仅支持已知的操作码，未知操作码按文本处理
    switch (opcode_val) {
        case 0x0: frame.opcode = WsOpcode::CONTINUATION; break;
        case 0x1: frame.opcode = WsOpcode::TEXT;         break;
        case 0x2: frame.opcode = WsOpcode::BINARY;       break;
        case 0x8: frame.opcode = WsOpcode::CLOSE;        break;
        case 0x9: frame.opcode = WsOpcode::PING;         break;
        case 0xA: frame.opcode = WsOpcode::PONG;         break;
        default:
            // 未知操作码：尝试作为文本消息处理（宽松策略）
            frame.opcode = WsOpcode::TEXT;
            break;
    }
    frame.payload = std::move(payload);

    // 记录该帧总共消耗的字节数
    consumed = pos;
    return true;
}

// ==================== 帧构建 ====================

std::vector<uint8_t> buildWsFrame(WsOpcode opcode, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> frame;

    // --- Byte 0：FIN=1（每帧都是完整消息，不分片） + Opcode ---
    uint8_t byte0 = 0x80 | (static_cast<uint8_t>(opcode) & 0x0F);
    frame.push_back(byte0);

    // --- Byte 1：MASK=0（服务端帧不掩码） + Payload Length ---
    size_t len = payload.size();
    if (len <= 125) {
        // 载荷长度可直接用 7 位表示
        frame.push_back(static_cast<uint8_t>(len));
    } else if (len <= 65535) {
        // 载荷长度用 16 位扩展表示：先写入 126 标记
        frame.push_back(126);
        // 2 字节 uint16_t 大端序
        frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(len & 0xFF));
    } else {
        // 载荷长度用 64 位扩展表示：先写入 127 标记
        frame.push_back(127);
        // 8 字节 uint64_t 大端序
        for (int i = 7; i >= 0; --i) {
            frame.push_back(static_cast<uint8_t>((len >> (i * 8)) & 0xFF));
        }
    }

    // --- 附加载荷数据（不需要掩码） ---
    frame.insert(frame.end(), payload.begin(), payload.end());

    return frame;
}

// ==================== WebSocketManager 单例 ====================

WebSocketManager& WebSocketManager::getInstance() {
    // Meyer's Singleton：C++11 起线程安全的静态局部变量初始化
    static WebSocketManager instance;
    return instance;
}

void WebSocketManager::addConnection(int fd) {
    ws_fds.insert(fd);
}

void WebSocketManager::removeConnection(int fd) {
    ws_fds.erase(fd);
}

bool WebSocketManager::isWebSocket(int fd) const {
    return ws_fds.find(fd) != ws_fds.end();
}

// ==================== 消息处理 ====================

void handleWsMessage(int fd, const WsFrame& frame) {
    switch (frame.opcode) {
        case WsOpcode::TEXT:
        case WsOpcode::BINARY:
            // 回显消息：将收到的载荷原样返回给客户端（相同操作码）
            {
                auto response = buildWsFrame(frame.opcode, frame.payload);
                sendAll(fd, reinterpret_cast<const char*>(response.data()), response.size());
            }
            break;

        case WsOpcode::PING:
            // 收到 PING，回复 PONG（携带相同载荷，按 RFC 6455 Section 5.5.3）
            {
                auto pong = buildWsFrame(WsOpcode::PONG, frame.payload);
                sendAll(fd, reinterpret_cast<const char*>(pong.data()), pong.size());
            }
            break;

        case WsOpcode::CLOSE:
            // 收到 CLOSE：回复 CLOSE 帧，然后断开连接
            {
                auto close_frame = buildWsFrame(WsOpcode::CLOSE, frame.payload);
                sendAll(fd, reinterpret_cast<const char*>(close_frame.data()), close_frame.size());
                // 从管理器中移除，由调用者关闭 fd
                WebSocketManager::getInstance().removeConnection(fd);
            }
            break;

        case WsOpcode::PONG:
            // 收到 PONG（心跳响应），无需处理，仅记录或忽略
            break;

        case WsOpcode::CONTINUATION:
        default:
            // 分片帧和未知操作码：当前实现中忽略
            break;
    }
}

// --- 全局 WebSocket 开关 ---
// 由 main.cpp 从配置文件 ws_enabled 键读取并设置
bool g_ws_enabled = true;
