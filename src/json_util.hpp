#pragma once

#include <cstddef>
#include <string>

size_t skip_ws(const std::string &s, size_t i);
bool parse_json_string(const std::string &s, size_t &i, std::string &out);
size_t skip_json_value(const std::string &s, size_t i);
bool find_key_in_object(const std::string &s, size_t obj_start, size_t obj_end, const char *target, size_t &val_pos);
bool get_string(const std::string &s, size_t a, size_t b, const char *key, std::string &out);
bool get_bool(const std::string &s, size_t a, size_t b, const char *key, bool &out);
bool get_int(const std::string &s, size_t a, size_t b, const char *key, int &out);
