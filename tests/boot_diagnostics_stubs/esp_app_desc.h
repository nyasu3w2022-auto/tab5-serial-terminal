// SPDX-License-Identifier: MIT
#pragma once

struct esp_app_desc_t {
    char version[32];
    char project_name[32];
    char idf_ver[32];
};

const esp_app_desc_t *esp_app_get_description();
