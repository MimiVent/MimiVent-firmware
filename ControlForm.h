#pragma once

#include <Arduino.h>
#include <cstring>

// BLE 表单与 MQTT 表单、查询均按首个同名字段取值，保留原始编码。
inline String formValue(const String& body, const char* key, size_t start = 0) {
  const size_t n = strlen(key);
  while (start < body.length()) {
    const int next = body.indexOf('&', start);
    const size_t end = next < 0 ? body.length() : size_t(next);
    const char* item = body.c_str() + start;
    if (end - start > n && item[n] == '=' && !memcmp(item, key, n)) {
      return body.substring(start + n + 1, end);
    }
    start = end + 1;
  }
  return String();
}
