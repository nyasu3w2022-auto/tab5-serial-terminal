#pragma once
void tab5_test_log(const char* tag, const char* format, ...) __attribute__((format(printf, 2, 3)));
#define ESP_LOGE(...) tab5_test_log(__VA_ARGS__)
#define ESP_LOGW(...) tab5_test_log(__VA_ARGS__)
#define ESP_LOGI(...) tab5_test_log(__VA_ARGS__)
#define ESP_LOGD(...) tab5_test_log(__VA_ARGS__)
