#pragma once

#include "http.h"

#include <stdbool.h>

// Tries to serve the request through the cache, starting a download on a miss.
// Returns false when the caller must relay the request directly.
bool download_try_cache(int client_fd, const http_message_t *message, const http_request_t *request);
