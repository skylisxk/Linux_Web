/**
 * @file    config.h
 * @brief   INI 风格配置文件解析模块
 *
 * 本文件定义了 Config 类，用于读取类似 INI 格式的键值对配置文件。
 * 支持以下特性：
 *   - 以 '#' 或 ';' 开头的注释行
 *   - 空行自动跳过
 *   - key=value 格式的配置项
 *   - 字符串和整数类型的配置读取接口
 *   - 前后空白自动去除
 *
 * 架构位置：服务器启动时由 main.cpp 最先调用，加载配置后
 * 将值分发给各模块（端口号、线程数、web根目录、超时时间等）。
 */

#pragma once
#include <string>
#include <unordered_map>

/**
 * @class Config
 * @brief 配置文件解析器
 *
 * 读取 INI 风格的 key=value 配置文件，存储到内部 unordered_map 中，
 * 并提供 getString / getInt 两个只读查询接口。
 * 设计为无状态（除内部缓存外），加载一次后可多次查询。
 * 生命周期：在 main() 中作为栈对象创建，loadFile 后查询各配置值。
 */
class Config{

public:

    /**
     * @brief 从文件中加载配置
     * @param filePath 配置文件路径（相对或绝对）
     * @return true 表示加载成功，false 表示文件无法打开
     *
     * 逐行读取文件，跳过空行和注释行（# 或 ; 开头），
     * 解析 key=value 行，去除前后空白后存入 val_map。
     * 格式错误的行（缺少 =）会输出警告但不会中断加载。
     */
    bool loadFile(const std::string& filePath);

    /**
     * @brief 获取字符串类型的配置值
     * @param key          配置键名
     * @param default_value 键不存在时返回的默认值
     * @return 对应键的值，或默认值（如果键不存在）
     */
    std::string getString(const std::string& key, const std::string& default_value = "") const;

    /**
     * @brief 获取整数类型的配置值
     * @param key          配置键名
     * @param default_value 键不存在或值非数字时返回的默认值
     * @return 对应键的整数值，解析失败则返回默认值
     *
     * 内部调用 getString 获取原始字符串，再通过 std::stoi 转换。
     * 若字符串为空，则直接返回 default_value。
     */
    int getInt(const std::string& key, int default_value = 0) const;

private:

    /** @brief 存储所有解析后的键值对 */
    std::unordered_map<std::string, std::string> val_map;

    /**
     * @brief 去除字符串前后的空白字符（空格、制表符等）
     * @param s 原始字符串
     * @return 去除前后空白后的新字符串
     *
     * 使用 std::isspace 判断空白字符。
     * 工具函数，仅在 loadFile 内部使用，故声明为 private static。
     */
    static std::string trimSpace(const std::string& s);

};