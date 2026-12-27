#pragma once

#include "esp_err.h"

esp_err_t control_protocol_handle_line(const char *line, char *reply, int reply_len);
