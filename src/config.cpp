/**
 * @file    config.cpp
 * @brief   Config 类的实现：INI 风格配置文件解析
 *
 * 本文件实现了 Config 类的所有方法：
 *   - trimSpace：去除字符串前后空白
 *   - loadFile：逐行解析配置文件
 *   - getString：查询字符串配置项
 *   - getInt：查询整数配置项
 *
 * 配置文件格式示例：
 * @code
 * # 注释行
 * port = 8080
 * threads = 4
 * web_root = ./resources
 * @endcode
 *
 * 架构位置：服务器启动阶段最先调用的模块，为所有后续模块
 * 提供运行时参数。
 */

#include "config.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <cctype>

/**
 * @brief 去除字符串前后的空白字符
 * @param s 原始字符串
 * @return 去除前后空白后的新字符串
 *
 * 使用 std::isspace 判断空白字符（空格、制表符、换行等）。
 * 实现方式：双指针从两端向中间扫描，找到第一个和最后一个非空白字符的位置，
 * 然后使用 substr 截取。
 * 注意：此函数不修改原字符串，返回一个新的 string。
 */
std::string Config::trimSpace(const std::string& s){

    size_t start = 0;
    size_t end = s.size();

    // 找到第一个不为空白的开始位置（从左向右扫描）
    while(start < end && std::isspace(s[start])){
        ++start;
    }

    // 找到不为空白的结束位置（从右向左扫描）
    while(end > start && std::isspace(s[end-1])){
        --end;
    }

    // 截取 [start, end) 范围的子串
    return s.substr(start, end-start);

}

/**
 * @brief 从文件中加载配置
 * @param filePath 配置文件路径（相对或绝对）
 * @return true 加载成功，false 文件无法打开
 *
 * 解析规则：
 *   - 空行：跳过
 *   - 注释行：以 # 或 ; 开头，跳过
 *   - 配置行：key = value 格式
 *     - 等号前后允许空白（会被 trim）
 *     - key 为空则跳过该行
 *     - 行号仅用于错误提示
 *
 * 解析结果存入 val_map（unordered_map<string, string>），
 * 后续通过 getString/getInt 查询。
 */
bool Config::loadFile(const std::string& filePath){

    std::ifstream file(filePath);
    if (!file.is_open()) {
        std::cerr << "无法打开配置文件: " << filePath << std::endl;
        return false;
    }

    std::string line_str;
    int line_no = 0;   // 行号计数器，用于错误提示

    while(std::getline(file, line_str)){

        line_no++;
        line_str = trimSpace(line_str);

        // 跳过空行和注释行（# 或 ; 开头的行视为注释）
        if (line_str.empty() || line_str[0] == '#' || line_str[0] == ';') continue;

        // 查找等号分隔符
        size_t pos = line_str.find('=');
        if (pos == std::string::npos) {
            // 没有等号的行视为格式错误，输出警告但继续解析
            std::cerr << "配置文件第 " << line_no << " 行格式错误: " << line_str << std::endl;
            continue;
        }

        // 提取 key 和 value，并去除各自的前后空白
        std::string key = trimSpace(line_str.substr(0, pos));
        std::string value = trimSpace(line_str.substr(pos+1));

        // 只有 key 非空时才存入（空 key 没有意义）
        if(!key.empty()){
            val_map[key] = value;
        }

    }

    file.close();
    std::cout << "配置文件加载成功: " << filePath << std::endl;
    return true;
}

/**
 * @brief 获取字符串类型的配置值
 * @param key          配置键名
 * @param default_value 键不存在时返回的默认值
 * @return 对应键的值字符串，或默认值（如果键不存在）
 *
 * 在内部 unordered_map 中查找，O(1) 平均时间复杂度。
 * 找不到时返回 default_value，不会抛出异常。
 */
std::string Config::getString(const std::string& key, const std::string& default_value) const{

    auto it = val_map.find(key);

    // 返回key对应的值,如果没有就返回默认值
    if(it != val_map.end()){

        return it->second;
    }

    return default_value;
}

/**
 * @brief 获取整数类型的配置值
 * @param key          配置键名
 * @param defalut_value 键不存在或值无法解析为整数时返回的默认值
 * @return 对应键的整数值，解析失败则返回默认值
 *
 * 内部先调用 getString 获取字符串，如果为空则返回默认值。
 * 使用 std::stoi 进行字符串到整数的转换。如果转换失败（如值包含非数字字符），
 * std::stoi 会抛出 std::invalid_argument 或 std::out_of_range 异常，
 * 调用者应考虑添加 try-catch（当前未捕获，由调用者保证配置值合法）。
 */
int Config::getInt(const std::string& key, int defalut_value) const {

    // 获取值，并转换为int
    std::string str = getString(key, "");

    if(str.empty())     return defalut_value;
    return std::stoi(str);
}