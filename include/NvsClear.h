#pragma once

#include <nvs.h>

namespace NvsClear {

// Erases all keys in a namespace without creating it when absent, so clearing
// an unused namespace cannot fail with ESP_ERR_NVS_NOT_ENOUGH_SPACE on a full NVS.
inline bool clearNamespace(const char* name) {
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(name, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true;
    }
    if (err != ESP_OK) {
        return false;
    }
    nvs_close(handle);

    err = nvs_open(name, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return false;
    }
    const esp_err_t eraseErr = nvs_erase_all(handle);
    const esp_err_t commitErr = (eraseErr == ESP_OK) ? nvs_commit(handle) : eraseErr;
    nvs_close(handle);
    return eraseErr == ESP_OK && commitErr == ESP_OK;
}

} // namespace NvsClear
