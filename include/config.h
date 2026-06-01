#pragma once
#include <string>
#include <unordered_map>

class Config{

public:

    // 从文件中加载配置
    bool loadFile(const std::string& filePath);

    // 获取字符串的配置
    std::string getString(const std::string& key, const std::string& default_value = "") const;

    // 获取整数配置项
    int getInt(const std::string& key, int default_value = 0) const;

private:

    std::unordered_map<std::string, std::string> val_map;
    // 去除字符串前后的空白
    static std::string trimSpace(const std::string& s);

};