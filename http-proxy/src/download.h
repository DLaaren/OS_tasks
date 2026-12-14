#pragma once

#include "http.h"

#include <stdbool.h>

bool download_try_cache(int client_fd, const http_message_t *message, const http_request_t *request);
