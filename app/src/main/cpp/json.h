// Minimal JSON reader for the engine state sent by the page (objects, arrays, numbers, strings, booleans, null).
#pragma once
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace hex {

struct J {
    enum Type { NUL, NUM, STR, BOOL, ARR, OBJ } type = NUL;
    double num = 0; std::string str; bool b = false;
    std::vector<J> arr; std::map<std::string, J> obj;

    const J* get(const std::string& k) const { if (type != OBJ) return nullptr; auto it = obj.find(k); return it == obj.end() ? nullptr : &it->second; }
    const J& operator[](const std::string& k) const { static J none; const J* p = get(k); return p ? *p : none; }
    const J& operator[](size_t i) const { static J none; return type == ARR && i < arr.size() ? arr[i] : none; }
    // numbers, numeric strings and booleans all read as numbers; anything else gives the default
    double n(double d = 0) const {
        if (type == NUM) return num;
        if (type == BOOL) return b ? 1 : 0;
        if (type == STR && !str.empty()) { char* e = nullptr; double v = std::strtod(str.c_str(), &e); if (e && *e == 0) return v; }
        return d;
    }
    std::string s(const std::string& d = "") const { if (type == STR) return str; if (type == NUM) { char b2[32]; snprintf(b2, sizeof b2, "%g", num); return b2; } return d; }
    bool isNull() const { return type == NUL; }
};

class JP {
public:
    explicit JP(const std::string& t) : s(t) {}
    J parse() { J v = val(); return v; }
private:
    const std::string& s; size_t i = 0;
    void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) i++; }
    J val() {
        ws(); J v; if (i >= s.size()) return v;
        char c = s[i];
        if (c == '{') { i++; v.type = J::OBJ; ws(); if (i < s.size() && s[i] == '}') { i++; return v; }
            while (i < s.size()) { ws(); std::string k = strv(); ws(); if (i < s.size() && s[i] == ':') i++; v.obj[k] = val(); ws(); if (i < s.size() && s[i] == ',') { i++; continue; } if (i < s.size() && s[i] == '}') i++; break; }
            return v; }
        if (c == '[') { i++; v.type = J::ARR; ws(); if (i < s.size() && s[i] == ']') { i++; return v; }
            while (i < s.size()) { v.arr.push_back(val()); ws(); if (i < s.size() && s[i] == ',') { i++; continue; } if (i < s.size() && s[i] == ']') i++; break; }
            return v; }
        if (c == '"') { v.type = J::STR; v.str = strv(); return v; }
        if (s.compare(i, 4, "true") == 0) { i += 4; v.type = J::BOOL; v.b = true; return v; }
        if (s.compare(i, 5, "false") == 0) { i += 5; v.type = J::BOOL; v.b = false; return v; }
        if (s.compare(i, 4, "null") == 0) { i += 4; return v; }
        char* e = nullptr; v.num = std::strtod(s.c_str() + i, &e); v.type = J::NUM; i = e - s.c_str(); if (i == 0) i++;
        return v;
    }
    std::string strv() {
        std::string o; if (i >= s.size() || s[i] != '"') return o; i++;
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c == '\\' && i < s.size()) {
                char e = s[i++];
                if (e == 'n') o += '\n'; else if (e == 't') o += '\t'; else if (e == 'u' && i + 4 <= s.size()) {
                    unsigned cp = std::strtoul(s.substr(i, 4).c_str(), nullptr, 16); i += 4;
                    if (cp < 0x80) o += (char)cp; else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 63)); }
                    else { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
                } else o += e;
            } else o += c;
        }
        i++; return o;
    }
};

}  // namespace hex
