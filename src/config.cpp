#include "config.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <cctype>

std::string Config::trimSpace(const std::string& s){

    size_t start = 0;
    size_t end = s.size();
    
    // 找到第一个不为空白的开始位置
    while(start < end && std::isspace(s[start])){
        ++start;
    }

    // 找到不为空白的结束位置
    while(end > start && std::isspace(s[end-1])){
        --end;
    }

    return s.substr(start, end-start);

}

bool Config::loadFile(const std::string& filePath){

    std::ifstream file(filePath);
    if (!file.is_open()) {
        std::cerr << "无法打开配置文件: " << filePath << std::endl;
        return false;
    }

    std::string line_str;
    int line_no = 0;

    while(std::getline(file, line_str)){

        line_no++;
        line_str = trimSpace(line_str);

        // 跳过空行和注释行（# 或 ; 开头）
        if (line_str.empty() || line_str[0] == '#' || line_str[0] == ';') continue;
        
        // 查找 =
        size_t pos = line_str.find('=');
        if (pos == std::string::npos) {
            std::cerr << "配置文件第 " << line_no << " 行格式错误: " << line_str << std::endl;
            continue;
        }

        //获取等号前后的字符,并映射
        std::string key = trimSpace(line_str.substr(0, pos));
        std::string value = trimSpace(line_str.substr(pos+1));
        if(!key.empty()){
            val_map[key] = value;
        }

        file.close();
        std::cout << "配置文件加载成功: " << filePath << std::endl;
        return true;

    }
    return false;
}

std::string Config::getString(const std::string& key, const std::string& default_value) const{

    auto it = val_map.find(key);

    // 返回key对应的值,如果没有就返回默认值
    if(it != val_map.end()){

        return it->second;
    }

    return default_value;
}

int Config::getInt(const std::string& key, int defalut_value) const {
    
    // 获取值，并转换为int
    std::string str = getString(key, "");

    if(str.empty())     return defalut_value;
    return std::stoi(str);
}
