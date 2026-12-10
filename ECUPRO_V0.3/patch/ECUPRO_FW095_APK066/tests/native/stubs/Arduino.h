#pragma once
#include <cstdint>
#include <string>
class String:public std::string {public:using std::string::string;String(const std::string& s):std::string(s){} String(uint32_t n):std::string(std::to_string(n)){} };
inline uint32_t millis(){return 0;} inline void delay(unsigned){}
