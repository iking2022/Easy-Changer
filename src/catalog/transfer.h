#pragma once

#include <Windows.h>
#include <winhttp.h>
#include <stdexcept>

namespace SkinCatalog::Transfer {

struct Interrupted : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline bool RetryWinHttp(DWORD code) {
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT:
        case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        case ERROR_WINHTTP_CANNOT_CONNECT:
        case ERROR_WINHTTP_CONNECTION_ERROR:
        case ERROR_WINHTTP_RESEND_REQUEST:
        case ERROR_WINHTTP_INVALID_SERVER_RESPONSE:
            return true;
        default:
            return false;
    }
}

inline bool RetryStatus(DWORD status) {
    return status == 408 || status == 500 || status == 502 || status == 503 || status == 504;
}

// Retry only a transient failure of the archive GET, never a validation or disk error.
template<class Request, class Wait>
void Download(Request request, Wait wait) {
    for (int attempt = 1; ; ++attempt) {
        try {
            request();
            return;
        } catch (const Interrupted& error) {
            if (attempt == 3) throw;
            wait(attempt, error);
        }
    }
}

} // namespace SkinCatalog::Transfer
