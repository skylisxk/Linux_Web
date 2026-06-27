/**
 * @file    websocket.h
 * @brief   RFC 6455 WebSocket 子系统声明
 *
 * 本文件声明了 WebSocket 协议相关的所有数据结构、工具函数和管理器类。
 * WebSocket 子系统提供以下功能：
 *   - HTTP Upgrade 握手：检测 WebSocket 升级请求，计算 Accept Key 完成握手
 *   - 帧解析：从字节流中解析 WebSocket 帧（支持分片、掩码处理）
 *   - 帧构建：构建发送帧（服务端到客户端不需要掩码）
 *   - 连接管理：通过单例 WebSocketManager 跟踪已升级的文件描述符
 *   - 消息回显：默认将收到的 TEXT/BINARY 消息回显给客户端
 *
 * 符合 RFC 6455 规范：
 *   - 客户端到服务端的帧必须掩码（MASK bit=1）
 *   - 服务端到客户端的帧不得掩码（MASK bit=0）
 *   - 支持控制帧（PING/PONG/CLOSE）的处理
 */

#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <unordered_set>

// ==================== WebSocket 操作码 ====================

/**
 * @enum WsOpcode
 * @brief WebSocket 帧操作码（RFC 6455 Section 5.2）
 *
 * 操作码占用帧的第一个字节的低 4 位（bits 0-3），共 4 位，
 * 取值范围为 0x0 ~ 0xF。其中：
 *   - 0x0 ~ 0x2：数据帧（Continuation / Text / Binary）
 *   - 0x3 ~ 0x7：保留，未来可能用于其他非控制帧
 *   - 0x8 ~ 0xF：控制帧（Close / Ping / Pong / 保留）
 */
enum class WsOpcode : uint8_t {
    CONTINUATION = 0x0, ///< 分片帧的后续部分，表示延续之前的消息
    TEXT         = 0x1, ///< UTF-8 文本消息
    BINARY       = 0x2, ///< 二进制消息
    CLOSE        = 0x8, ///< 关闭连接帧，收到后应回复 CLOSE 并断开
    PING         = 0x9, ///< 心跳请求帧，收到后应回复 PONG
    PONG         = 0xA  ///< 心跳响应帧，作为对 PING 的回复
};

// ==================== WebSocket 帧结构 ====================

/**
 * @struct WsFrame
 * @brief 解析后的 WebSocket 帧表示
 *
 * 帧结构（RFC 6455 Section 5.2 及图 1-6）包含：
 *   - 1 字节 FIN+RSV+Opcode
 *   - 1 字节 MASK+PayloadLen（及可能的扩展长度）
 *   - 可选的 4 字节掩码密钥
 *   - 实际载荷数据
 *
 * 本结构仅保存解析后的关键字段，原始头部参数在 parseWsFrame 过程中处理。
 */
struct WsFrame {
    WsOpcode opcode;                    ///< 帧操作码
    bool fin = true;                    ///< 是否为该消息的最后一帧（FIN bit）
    bool masked = false;                ///< 客户端帧必须为 true，服务端帧为 false
    std::vector<uint8_t> payload;       ///< 未掩码的原始载荷数据
};

// ==================== WebSocket 握手工具 ====================

/**
 * @brief 计算 WebSocket 握手 Accept Key
 *
 * 根据 RFC 6455 Section 4.2.2 第 5 步：
 *   1. 将客户端发送的 Sec-WebSocket-Key 值与魔数 GUID 拼接
 *   2. 对拼接后的字符串计算 SHA-1 哈希（20 字节）
 *   3. 将 SHA-1 结果进行 Base64 编码
 *
 * 魔数 GUID： "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
 *
 * @param key 客户端 HTTP 头中的 Sec-WebSocket-Key 值
 * @return Base64 编码的 Accept Key，用于 101 响应头中的 Sec-WebSocket-Accept
 */
std::string computeWebSocketAccept(const std::string& key);

// ==================== 帧解析与构建 ====================

/**
 * @brief 从字节缓冲区中解析一个 WebSocket 帧
 *
 * 解析规则（RFC 6455 Section 5.2，第 32-47 页）：
 *   - Byte 0: FIN(bit 7) + RSV1-3(bit 6-4, 忽略) + Opcode(bit 3-0)
 *   - Byte 1: MASK(bit 7) + PayloadLen(bit 6-0)
 *   - 若 PayloadLen == 126：后 2 字节为扩展长度（uint16_t 大端序）
 *   - 若 PayloadLen == 127：后 8 字节为扩展长度（uint64_t 大端序）
 *   - 若 MASK == 1：接着 4 字节为掩码密钥
 *   - 最后 PayloadLen 字节为载荷数据，需与掩码密钥按字节循环 XOR 解密
 *
 * 本函数仅在缓冲区包含完整帧数据时返回 true。
 * 若数据不完整，函数返回 false 且不修改 frame 和 consumed 的值。
 *
 * @param data     指向接收缓冲区的指针
 * @param len      缓冲区中可用的字节数
 * @param frame    [出参] 解析成功后的帧数据
 * @param consumed [出参] 该帧总共消耗的字节数（包括帧头）
 * @return true 表示成功解析一个完整帧，false 表示数据不足或格式错误
 */
bool parseWsFrame(const uint8_t* data, size_t len, WsFrame& frame, size_t& consumed);

/**
 * @brief 构建一个用于发送的 WebSocket 帧
 *
 * 构建规则：
 *   - Byte 0: FIN=1 + Opcode（每帧都是独立消息，不分片）
 *   - Byte 1: MASK=0（服务端到客户端不掩码）+ PayloadLen（或扩展标记）
 *   - 必要时添加扩展长度字段（2 或 8 字节）
 *   - 直接附加原始载荷数据（不 XOR 掩码）
 *
 * @param opcode  帧操作码
 * @param payload 要发送的载荷数据
 * @return 完整的 WebSocket 帧字节序列（可直接通过 send/sendAll 发送）
 */
std::vector<uint8_t> buildWsFrame(WsOpcode opcode, const std::vector<uint8_t>& payload);

// ==================== WebSocket 连接管理器 ====================

/**
 * @class WebSocketManager
 * @brief WebSocket 连接管理器（单例）
 *
 * 管理所有已成功完成 HTTP Upgrade 握手的文件描述符。
 * 主要功能：
 *   - 添加/移除 WebSocket 连接
 *   - 查询某个 fd 是否已升级为 WebSocket 模式
 *
 * 设计为单例模式，全局仅一个实例。
 * 线程安全：仅在主 epoll 线程中访问，无需加锁。
 */
class WebSocketManager {
public:
    /**
     * @brief 获取 WebSocketManager 全局唯一实例
     * @return 单例引用（Meyer's Singleton，C++11 起线程安全）
     */
    static WebSocketManager& getInstance();

    /**
     * @brief 将 fd 注册为 WebSocket 连接
     * @param fd 已成功完成升级握手的连接文件描述符
     */
    void addConnection(int fd);

    /**
     * @brief 从 WebSocket 连接列表中移除 fd
     * @param fd 要移除的连接文件描述符
     */
    void removeConnection(int fd);

    /**
     * @brief 查询某个 fd 是否处于 WebSocket 模式
     * @param fd 要查询的文件描述符
     * @return true 表示该连接已升级为 WebSocket
     */
    bool isWebSocket(int fd) const;

private:
    WebSocketManager() = default;
    WebSocketManager(const WebSocketManager&) = delete;
    WebSocketManager& operator=(const WebSocketManager&) = delete;

    /// 存储所有已升级为 WebSocket 模式的 fd
    std::unordered_set<int> ws_fds;
};

// ==================== 消息处理 ====================

/**
 * @brief 默认 WebSocket 消息处理器（回显模式）
 *
 * 根据帧操作码执行对应操作：
 *   - TEXT/BINARY：将载荷原样回显给客户端（相同操作码）
 *   - PING：回复 PONG 帧（携带相同载荷）
 *   - CLOSE：回复 CLOSE 帧，并从管理器中移除该连接
 *
 * 此函数通过 sendAll 直接发送响应帧（非阻塞模式下可能不完整，
 * 对于 WebSocket 控制帧来说是可以接受的）。
 *
 * @param fd    客户端连接的文件描述符
 * @param frame 收到的 WebSocket 帧
 */
void handleWsMessage(int fd, const WsFrame& frame);

// ==================== 全局开关 ====================

/**
 * @brief 全局 WebSocket 功能开关
 *
 * 由 main.cpp 从配置文件的 "ws_enabled" 键读取。
 * 默认为 true（开启），设为 0 可禁用 WebSocket 升级功能。
 */
extern bool g_ws_enabled;
