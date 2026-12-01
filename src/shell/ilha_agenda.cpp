// Google Calendar read-only backend for the Dynamic Island.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <shellapi.h>

#include "ilha_agenda.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "shell32.lib")

namespace ilha_agenda {
namespace {

constexpr char kCalendarListScope[] = "https://www.googleapis.com/auth/calendar.calendarlist.readonly";
constexpr char kEventsScope[] = "https://www.googleapis.com/auth/calendar.events.readonly";
constexpr std::size_t kMaxJsonBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxClientJsonBytes = 1024 * 1024;
constexpr std::size_t kMaxOAuthRequestBytes = 16 * 1024;
constexpr std::size_t kMaxCalendarCount = 5000;
constexpr DWORD kHttpTimeoutMs = 20000;

class BackendError final : public std::exception {
public:
    explicit BackendError(std::wstring message, std::string oauth_code = {}, DWORD http_status = 0)
        : message_(std::move(message)), oauth_code_(std::move(oauth_code)), http_status_(http_status) {}

    const char* what() const noexcept override { return "Google Calendar backend error"; }
    const std::wstring& message() const noexcept { return message_; }
    const std::string& oauth_code() const noexcept { return oauth_code_; }
    DWORD http_status() const noexcept { return http_status_; }

private:
    std::wstring message_;
    std::string oauth_code_;
    DWORD http_status_;
};

void wipe(std::string& value) noexcept {
    if (!value.empty()) SecureZeroMemory(value.data(), value.size());
    value.clear();
}

std::wstring win32_error(const wchar_t* operation, DWORD code = GetLastError()) {
    wchar_t buffer[256]{};
    swprintf_s(buffer, L"%ls failed (Windows error %lu).", operation, code);
    return buffer;
}

std::wstring utf8_to_wide(std::string_view value) {
    if (value.empty()) return {};
    if (value.size() > static_cast<std::size_t>(INT_MAX)) {
        throw BackendError(L"The Google response contains an oversized text value.");
    }
    const int input_size = static_cast<int>(value.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), input_size, nullptr, 0);
    if (count <= 0) throw BackendError(L"The Google response contains invalid UTF-8.");
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), input_size, result.data(), count) != count) {
        throw BackendError(L"The Google response contains invalid UTF-8.");
    }
    return result;
}

std::string wide_to_utf8(std::wstring_view value) {
    if (value.empty()) return {};
    if (value.size() > static_cast<std::size_t>(INT_MAX)) {
        throw BackendError(L"The value is too large to encode as UTF-8.");
    }
    const int input_size = static_cast<int>(value.size());
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), input_size, nullptr, 0, nullptr, nullptr);
    if (count <= 0) throw BackendError(L"The selected path or calendar ID contains invalid UTF-16.");
    std::string result(static_cast<std::size_t>(count), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), input_size, result.data(), count, nullptr, nullptr) != count) {
        throw BackendError(L"The selected path or calendar ID contains invalid UTF-16.");
    }
    return result;
}

struct Json {
    enum class Kind { null_value, boolean, number, string, array, object } kind = Kind::null_value;
    bool boolean = false;
    std::string scalar;
    std::vector<Json> array;
    std::map<std::string, Json> object;
};

class JsonParser final {
public:
    explicit JsonParser(std::string_view input) : input_(input) {}

    Json parse() {
        skip_space();
        Json value = parse_value(0);
        skip_space();
        if (position_ != input_.size()) fail();
        return value;
    }

private:
    [[noreturn]] void fail() const { throw BackendError(L"The JSON response is malformed or incomplete."); }

    void skip_space() {
        while (position_ < input_.size()) {
            const char c = input_[position_];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
            ++position_;
        }
    }

    bool consume(char c) {
        if (position_ < input_.size() && input_[position_] == c) {
            ++position_;
            return true;
        }
        return false;
    }

    static int hex_value(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    std::uint32_t parse_hex_quad() {
        if (position_ + 4 > input_.size()) fail();
        std::uint32_t result = 0;
        for (int i = 0; i < 4; ++i) {
            const int digit = hex_value(input_[position_++]);
            if (digit < 0) fail();
            result = (result << 4) | static_cast<std::uint32_t>(digit);
        }
        return result;
    }

    static void append_utf8(std::string& result, std::uint32_t codepoint) {
        if (codepoint <= 0x7f) {
            result.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7ff) {
            result.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        } else if (codepoint <= 0xffff) {
            result.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        } else {
            result.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        }
    }

    std::string parse_string() {
        if (!consume('"')) fail();
        std::string result;
        while (position_ < input_.size()) {
            const unsigned char c = static_cast<unsigned char>(input_[position_++]);
            if (c == '"') return result;
            if (c < 0x20) fail();
            if (c != '\\') {
                result.push_back(static_cast<char>(c));
                continue;
            }
            if (position_ >= input_.size()) fail();
            switch (input_[position_++]) {
            case '"': result.push_back('"'); break;
            case '\\': result.push_back('\\'); break;
            case '/': result.push_back('/'); break;
            case 'b': result.push_back('\b'); break;
            case 'f': result.push_back('\f'); break;
            case 'n': result.push_back('\n'); break;
            case 'r': result.push_back('\r'); break;
            case 't': result.push_back('\t'); break;
            case 'u': {
                std::uint32_t cp = parse_hex_quad();
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (position_ + 2 > input_.size() || input_[position_] != '\\' || input_[position_ + 1] != 'u') fail();
                    position_ += 2;
                    const std::uint32_t low = parse_hex_quad();
                    if (low < 0xdc00 || low > 0xdfff) fail();
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                    fail();
                }
                append_utf8(result, cp);
                break;
            }
            default: fail();
            }
        }
        fail();
    }

    Json parse_number() {
        const std::size_t start = position_;
        consume('-');
        if (consume('0')) {
            if (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') fail();
        } else {
            if (position_ >= input_.size() || input_[position_] < '1' || input_[position_] > '9') fail();
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') ++position_;
        }
        if (consume('.')) {
            if (position_ >= input_.size() || input_[position_] < '0' || input_[position_] > '9') fail();
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') ++position_;
        }
        if (position_ < input_.size() && (input_[position_] == 'e' || input_[position_] == 'E')) {
            ++position_;
            if (position_ < input_.size() && (input_[position_] == '+' || input_[position_] == '-')) ++position_;
            if (position_ >= input_.size() || input_[position_] < '0' || input_[position_] > '9') fail();
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') ++position_;
        }
        Json result;
        result.kind = Json::Kind::number;
        result.scalar.assign(input_.substr(start, position_ - start));
        return result;
    }

    Json parse_value(unsigned depth) {
        if (depth > 64 || position_ >= input_.size()) fail();
        skip_space();
        if (position_ >= input_.size()) fail();
        const char c = input_[position_];
        if (c == '"') {
            Json result;
            result.kind = Json::Kind::string;
            result.scalar = parse_string();
            return result;
        }
        if (c == '{') {
            ++position_;
            Json result;
            result.kind = Json::Kind::object;
            skip_space();
            if (consume('}')) return result;
            for (;;) {
                skip_space();
                if (position_ >= input_.size() || input_[position_] != '"') fail();
                std::string key = parse_string();
                skip_space();
                if (!consume(':')) fail();
                skip_space();
                Json value = parse_value(depth + 1);
                if (!result.object.emplace(std::move(key), std::move(value)).second) fail();
                skip_space();
                if (consume('}')) break;
                if (!consume(',')) fail();
            }
            return result;
        }
        if (c == '[') {
            ++position_;
            Json result;
            result.kind = Json::Kind::array;
            skip_space();
            if (consume(']')) return result;
            for (;;) {
                result.array.push_back(parse_value(depth + 1));
                skip_space();
                if (consume(']')) break;
                if (!consume(',')) fail();
            }
            return result;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        if (input_.substr(position_, 4) == "true") {
            position_ += 4;
            Json result;
            result.kind = Json::Kind::boolean;
            result.boolean = true;
            return result;
        }
        if (input_.substr(position_, 5) == "false") {
            position_ += 5;
            Json result;
            result.kind = Json::Kind::boolean;
            return result;
        }
        if (input_.substr(position_, 4) == "null") {
            position_ += 4;
            return {};
        }
        fail();
    }

    std::string_view input_;
    std::size_t position_ = 0;
};

const Json* member(const Json& object, std::string_view key) {
    if (object.kind != Json::Kind::object) return nullptr;
    const auto found = object.object.find(std::string(key));
    return found == object.object.end() ? nullptr : &found->second;
}

std::string member_string(const Json& object, std::string_view key, std::size_t max_bytes = 65536) {
    const Json* value = member(object, key);
    if (!value || value->kind == Json::Kind::null_value) return {};
    if (value->kind != Json::Kind::string) throw BackendError(L"Google returned an unexpected JSON field type.");
    if (value->scalar.size() > max_bytes) throw BackendError(L"Google returned a field that is too large.");
    return value->scalar;
}

std::wstring member_wide(const Json& object, std::string_view key, std::size_t max_bytes = 65536) {
    return utf8_to_wide(member_string(object, key, max_bytes));
}

bool member_bool(const Json& object, std::string_view key) {
    const Json* value = member(object, key);
    return value && value->kind == Json::Kind::boolean && value->boolean;
}

std::string read_file(const std::wstring& path, std::size_t limit) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw BackendError(win32_error(L"Opening the selected OAuth client file"));
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || static_cast<unsigned long long>(size.QuadPart) > limit) {
        CloseHandle(file);
        throw BackendError(L"The selected OAuth client JSON file is too large or could not be read.");
    }
    std::string data(static_cast<std::size_t>(size.QuadPart), '\0');
    std::size_t offset = 0;
    while (offset < data.size()) {
        const DWORD chunk_size = static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1024 * 1024));
        DWORD read = 0;
        if (!ReadFile(file, data.data() + offset, chunk_size, &read, nullptr) || read == 0) {
            CloseHandle(file);
            throw BackendError(win32_error(L"Reading the selected OAuth client file"));
        }
        offset += read;
    }
    CloseHandle(file);
    if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xef &&
        static_cast<unsigned char>(data[1]) == 0xbb && static_cast<unsigned char>(data[2]) == 0xbf) {
        data.erase(0, 3);
    }
    return data;
}

std::string read_text_response(HINTERNET request) {
    std::string body;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) throw BackendError(win32_error(L"Reading the Google response"));
        if (available == 0) break;
        if (body.size() + available > kMaxJsonBytes) throw BackendError(L"Google returned a response that is too large.");
        const std::size_t old_size = body.size();
        body.resize(old_size + available);
        DWORD read = 0;
        if (!WinHttpReadData(request, body.data() + old_size, available, &read) || read == 0) {
            throw BackendError(win32_error(L"Reading the Google response"));
        }
        body.resize(old_size + read);
    }
    return body;
}

struct HttpResponse {
    DWORD status = 0;
    std::string body;
};

class InternetHandle final {
public:
    explicit InternetHandle(HINTERNET value = nullptr) : value_(value) {}
    ~InternetHandle() { if (value_) WinHttpCloseHandle(value_); }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
    HINTERNET get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }
private:
    HINTERNET value_;
};

HttpResponse http_request(const wchar_t* host, const wchar_t* method, const std::wstring& path,
                          const std::wstring& headers = {}, std::string_view body = {}) {
    InternetHandle session(WinHttpOpen(L"WacOS-DynamicIsland/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) throw BackendError(win32_error(L"Opening the HTTPS session"));
    WinHttpSetTimeouts(session.get(), kHttpTimeoutMs, kHttpTimeoutMs, kHttpTimeoutMs, kHttpTimeoutMs);

    InternetHandle connection(WinHttpConnect(session.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) throw BackendError(win32_error(L"Connecting to Google over HTTPS"));
    InternetHandle request(WinHttpOpenRequest(connection.get(), method, path.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
    if (!request) throw BackendError(win32_error(L"Opening the HTTPS request"));

    // OAuth and Calendar API requests use fixed Google hosts. Do not follow a
    // server redirect to a different host or downgrade an HTTPS request.
    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy))) {
        throw BackendError(win32_error(L"Disabling HTTPS redirects"));
    }

    if (body.size() > std::numeric_limits<DWORD>::max()) throw BackendError(L"The HTTPS request body is too large.");
    const wchar_t* header_pointer = headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str();
    const DWORD header_length = headers.empty() ? 0 : static_cast<DWORD>(-1L);
    const LPVOID body_pointer = body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data());
    const DWORD body_length = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(request.get(), header_pointer, header_length, body_pointer, body_length, body_length, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        throw BackendError(win32_error(L"Sending the HTTPS request"));
    }

    HttpResponse response;
    DWORD status_size = sizeof(response.status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &response.status, &status_size, WINHTTP_NO_HEADER_INDEX)) {
        throw BackendError(win32_error(L"Reading the Google HTTP status"));
    }
    response.body = read_text_response(request.get());
    return response;
}

std::string percent_encode(std::string_view value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(value.size() * 3);
    for (const unsigned char c : value) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) result.push_back(static_cast<char>(c));
        else {
            result.push_back('%');
            result.push_back(hex[c >> 4]);
            result.push_back(hex[c & 0x0f]);
        }
    }
    return result;
}

std::wstring ascii_wide(std::string_view value) {
    std::wstring result;
    result.reserve(value.size());
    for (const unsigned char c : value) {
        if (c > 0x7f) throw BackendError(L"An internal URL contained a non-ASCII character.");
        result.push_back(static_cast<wchar_t>(c));
    }
    return result;
}

std::string ascii_narrow(std::wstring_view value) {
    std::string result;
    result.reserve(value.size());
    for (const wchar_t c : value) {
        if (c > 0x7f) throw BackendError(L"An internal protocol value contained a non-ASCII character.");
        result.push_back(static_cast<char>(c));
    }
    return result;
}

std::string json_error_code(const Json& json) {
    const Json* value = member(json, "error");
    return value && value->kind == Json::Kind::string ? value->scalar : std::string{};
}

std::wstring http_error_message(const HttpResponse& response, std::string& oauth_code) {
    try {
        const Json payload = JsonParser(response.body).parse();
        const Json* error = member(payload, "error");
        oauth_code = json_error_code(payload);
        const Json* description = member(payload, "error_description");
        if (description && description->kind == Json::Kind::string && !description->scalar.empty()) {
            return utf8_to_wide(description->scalar);
        }
        if (error && error->kind == Json::Kind::object) {
            const Json* message = member(*error, "message");
            if (message && message->kind == Json::Kind::string && !message->scalar.empty()) {
                return utf8_to_wide(message->scalar);
            }
        }
        if (error && error->kind == Json::Kind::string && !error->scalar.empty()) return utf8_to_wide(error->scalar);
    } catch (...) {
        // The status code below is useful even for a non-JSON proxy response.
    }
    wchar_t message[128]{};
    swprintf_s(message, L"Google returned HTTP status %lu.", response.status);
    return message;
}

void require_success(const HttpResponse& response) {
    if (response.status >= 200 && response.status < 300) return;
    std::string oauth_code;
    throw BackendError(http_error_message(response, oauth_code), std::move(oauth_code), response.status);
}

std::string random_base64url(std::size_t byte_count) {
    std::vector<UCHAR> bytes(byte_count);
    if (byte_count > std::numeric_limits<ULONG>::max() ||
        BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        throw BackendError(L"Windows could not create secure random OAuth data.");
    }
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string result;
    result.reserve((byte_count * 4 + 2) / 3);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t a = bytes[i];
        const std::uint32_t b = i + 1 < bytes.size() ? bytes[i + 1] : 0;
        const std::uint32_t c = i + 2 < bytes.size() ? bytes[i + 2] : 0;
        result.push_back(alphabet[(a >> 2) & 0x3f]);
        result.push_back(alphabet[((a << 4) | (b >> 4)) & 0x3f]);
        if (i + 1 < bytes.size()) result.push_back(alphabet[((b << 2) | (c >> 6)) & 0x3f]);
        if (i + 2 < bytes.size()) result.push_back(alphabet[c & 0x3f]);
    }
    if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size());
    return result;
}

std::string sha256_base64url(std::string_view input) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        throw BackendError(L"Windows could not initialize SHA-256 for OAuth PKCE.");
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::array<UCHAR, 32> digest{};
    NTSTATUS status = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
    if (status >= 0) status = BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())),
                                             static_cast<ULONG>(input.size()), 0);
    if (status >= 0) status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) throw BackendError(L"Windows could not calculate the OAuth PKCE challenge.");

    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string result;
    result.reserve(43);
    for (std::size_t i = 0; i < digest.size(); i += 3) {
        const std::uint32_t a = digest[i];
        const std::uint32_t b = i + 1 < digest.size() ? digest[i + 1] : 0;
        const std::uint32_t c = i + 2 < digest.size() ? digest[i + 2] : 0;
        result.push_back(alphabet[(a >> 2) & 0x3f]);
        result.push_back(alphabet[((a << 4) | (b >> 4)) & 0x3f]);
        if (i + 1 < digest.size()) result.push_back(alphabet[((b << 2) | (c >> 6)) & 0x3f]);
        if (i + 2 < digest.size()) result.push_back(alphabet[c & 0x3f]);
    }
    SecureZeroMemory(digest.data(), digest.size());
    return result;
}

class WsaSession final {
public:
    WsaSession() {
        WSADATA data{};
        const int result = WSAStartup(MAKEWORD(2, 2), &data);
        if (result != 0) throw BackendError(win32_error(L"Initializing the local OAuth listener", static_cast<DWORD>(result)));
    }
    ~WsaSession() { WSACleanup(); }
    WsaSession(const WsaSession&) = delete;
    WsaSession& operator=(const WsaSession&) = delete;
};

class SocketHandle final {
public:
    explicit SocketHandle(SOCKET value = INVALID_SOCKET) : value_(value) {}
    ~SocketHandle() { if (value_ != INVALID_SOCKET) closesocket(value_); }
    SocketHandle(const SocketHandle&) = delete;
    SocketHandle& operator=(const SocketHandle&) = delete;
    SocketHandle(SocketHandle&& other) noexcept : value_(std::exchange(other.value_, INVALID_SOCKET)) {}
    SocketHandle& operator=(SocketHandle&& other) noexcept {
        if (this != &other) {
            if (value_ != INVALID_SOCKET) closesocket(value_);
            value_ = std::exchange(other.value_, INVALID_SOCKET);
        }
        return *this;
    }
    SOCKET get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != INVALID_SOCKET; }
private:
    SOCKET value_;
};

std::string percent_decode(std::string_view input) {
    auto hex_value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string result;
    result.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '+') {
            result.push_back(' ');
        } else if (input[i] == '%') {
            if (i + 2 >= input.size()) throw BackendError(L"Google returned an invalid OAuth callback URL.");
            const int high = hex_value(input[i + 1]);
            const int low = hex_value(input[i + 2]);
            if (high < 0 || low < 0) throw BackendError(L"Google returned an invalid OAuth callback URL.");
            result.push_back(static_cast<char>((high << 4) | low));
            i += 2;
        } else {
            result.push_back(input[i]);
        }
    }
    return result;
}

std::map<std::string, std::string> parse_query(std::string_view query) {
    std::map<std::string, std::string> result;
    while (!query.empty()) {
        const std::size_t amp = query.find('&');
        const std::string_view part = query.substr(0, amp);
        const std::size_t equals = part.find('=');
        const std::string key = percent_decode(part.substr(0, equals));
        const std::string value = equals == std::string_view::npos ? std::string{} : percent_decode(part.substr(equals + 1));
        if (!result.emplace(key, value).second) throw BackendError(L"Google returned duplicate OAuth callback parameters.");
        if (amp == std::string_view::npos) break;
        query.remove_prefix(amp + 1);
    }
    return result;
}

void send_callback_response(SOCKET socket, bool success) noexcept {
    static constexpr char ok_body[] =
        "<!doctype html><meta charset=utf-8><title>WacOS Calendar</title>"
        "<p>You can close this tab and return to WacOS.</p>";
    static constexpr char bad_body[] = "Invalid OAuth callback. Retry.";
    const char* body = success ? ok_body : bad_body;
    const std::size_t body_size = success ? sizeof(ok_body) - 1 : sizeof(bad_body) - 1;
    char header[256]{};
    const int header_size = sprintf_s(header, sizeof(header),
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Length: %zu\r\n\r\n",
        success ? "200 OK" : "400 Bad Request",
        success ? "text/html; charset=utf-8" : "text/plain; charset=utf-8", body_size);
    if (header_size <= 0) return;
    const auto send_all = [socket](const char* data, std::size_t size) {
        std::size_t sent = 0;
        while (sent < size) {
            const int chunk = static_cast<int>(std::min<std::size_t>(size - sent, INT_MAX));
            const int count = send(socket, data + sent, chunk, 0);
            if (count <= 0) return;
            sent += static_cast<std::size_t>(count);
        }
    };
    send_all(header, static_cast<std::size_t>(header_size));
    send_all(body, body_size);
}

struct OAuthCallback {
    std::string code;
    std::string error;
};

OAuthCallback await_oauth_callback(SOCKET listener, const std::string& expected_state) {
    const ULONGLONG deadline = GetTickCount64() + 5ull * 60ull * 1000ull;
    unsigned bad_attempts = 0;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) throw BackendError(L"Timed out waiting for Google authorization in the browser.");
        const DWORD remaining = static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 5ull * 60ull * 1000ull));
        fd_set read_set{};
        FD_ZERO(&read_set);
        FD_SET(listener, &read_set);
        timeval timeout{ static_cast<long>(remaining / 1000), static_cast<long>((remaining % 1000) * 1000) };
        const int ready = select(0, &read_set, nullptr, nullptr, &timeout);
        if (ready == 0) throw BackendError(L"Timed out waiting for Google authorization in the browser.");
        if (ready == SOCKET_ERROR) throw BackendError(win32_error(L"Waiting for the local OAuth callback", static_cast<DWORD>(WSAGetLastError())));

        SocketHandle client(accept(listener, nullptr, nullptr));
        if (!client) throw BackendError(win32_error(L"Accepting the local OAuth callback", static_cast<DWORD>(WSAGetLastError())));
        std::string request;
        std::array<char, 2048> buffer{};
        const ULONGLONG request_deadline = GetTickCount64() + 10000;
        while (request.size() < kMaxOAuthRequestBytes && request.find("\r\n") == std::string::npos) {
            const ULONGLONG request_now = GetTickCount64();
            if (request_now >= request_deadline) break;
            const DWORD request_remaining = static_cast<DWORD>(request_deadline - request_now);
            fd_set client_read_set{};
            FD_ZERO(&client_read_set);
            FD_SET(client.get(), &client_read_set);
            timeval request_timeout{ static_cast<long>(request_remaining / 1000),
                                     static_cast<long>((request_remaining % 1000) * 1000) };
            if (select(0, &client_read_set, nullptr, nullptr, &request_timeout) <= 0) break;
            const int got = recv(client.get(), buffer.data(), static_cast<int>(buffer.size()), 0);
            if (got <= 0) break;
            request.append(buffer.data(), static_cast<std::size_t>(got));
        }
        const std::size_t line_end = request.find("\r\n");
        if (line_end == std::string::npos) {
            send_callback_response(client.get(), false);
            if (++bad_attempts >= 10) throw BackendError(L"The local OAuth listener received too many invalid requests.");
            continue;
        }

        const std::string_view first_line(request.data(), line_end);
        const std::size_t first_space = first_line.find(' ');
        const std::size_t second_space = first_space == std::string_view::npos ? first_space : first_line.find(' ', first_space + 1);
        if (first_space == std::string_view::npos || second_space == std::string_view::npos ||
            first_line.substr(0, first_space) != "GET") {
            send_callback_response(client.get(), false);
            if (++bad_attempts >= 10) throw BackendError(L"The local OAuth listener received too many invalid requests.");
            continue;
        }

        try {
            const std::string_view target = first_line.substr(first_space + 1, second_space - first_space - 1);
            const std::size_t question = target.find('?');
            const std::string_view callback_path = question == std::string_view::npos ? target : target.substr(0, question);
            if (callback_path != "/") {
                send_callback_response(client.get(), false);
                if (++bad_attempts >= 10) throw BackendError(L"The local OAuth listener received too many invalid requests.");
                continue;
            }
            const auto parameters = parse_query(question == std::string_view::npos ? std::string_view{} : target.substr(question + 1));
            const auto state = parameters.find("state");
            if (state == parameters.end() || state->second != expected_state) {
                send_callback_response(client.get(), false);
                if (++bad_attempts >= 10) throw BackendError(L"The OAuth state check failed too many times.");
                continue;
            }
            const auto error = parameters.find("error");
            if (error != parameters.end()) {
                send_callback_response(client.get(), true);
                throw BackendError(error->second == "access_denied"
                    ? L"Google authorization was denied."
                    : L"Google returned an OAuth authorization error.");
            }
            const auto code = parameters.find("code");
            if (code == parameters.end() || code->second.empty() || code->second.size() > 8192) {
                send_callback_response(client.get(), false);
                if (++bad_attempts >= 10) throw BackendError(L"The local OAuth listener received too many invalid requests.");
                continue;
            }
            send_callback_response(client.get(), true);
            return { code->second, {} };
        } catch (const BackendError& error) {
            if (error.message() == L"Google authorization was denied." || error.message() == L"Google returned an OAuth authorization error.") throw;
            if (++bad_attempts >= 10) throw;
        }
    }
}

struct ClientCredentials {
    std::string client_id;
    std::string client_secret;
};

ClientCredentials read_desktop_client_json(const std::wstring& path) {
    const std::string bytes = read_file(path, kMaxClientJsonBytes);
    const Json root = JsonParser(bytes).parse();
    const Json* installed = member(root, "installed");
    if (!installed || installed->kind != Json::Kind::object) {
        throw BackendError(L"Choose a Google OAuth client JSON file whose root contains an installed object.");
    }
    ClientCredentials result;
    result.client_id = member_string(*installed, "client_id", 4096);
    result.client_secret = member_string(*installed, "client_secret", 4096);
    if (result.client_id.empty()) throw BackendError(L"The selected OAuth client JSON file has no client_id.");
    return result;
}

struct TokenResponse {
    std::string access_token;
    std::string refresh_token;
    std::chrono::seconds expires_in{ 0 };
};

TokenResponse parse_token_response(const HttpResponse& response) {
    require_success(response);
    const Json json = JsonParser(response.body).parse();
    TokenResponse result;
    result.access_token = member_string(json, "access_token", 8192);
    result.refresh_token = member_string(json, "refresh_token", 8192);
    const Json* expires = member(json, "expires_in");
    if (expires && expires->kind == Json::Kind::number) {
        try {
            const long long seconds = std::stoll(expires->scalar);
            result.expires_in = std::chrono::seconds(std::clamp<long long>(seconds, 1, 24 * 60 * 60));
        } catch (...) {
            result.expires_in = std::chrono::seconds(3600);
        }
    } else {
        result.expires_in = std::chrono::seconds(3600);
    }
    if (result.access_token.empty()) throw BackendError(L"Google did not return an access token.");
    return result;
}

std::wstring token_file_path(bool create_directories) {
    std::array<wchar_t, 32768> local_app_data{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data.data(), static_cast<DWORD>(local_app_data.size()));
    if (length == 0 || length >= local_app_data.size()) throw BackendError(L"Windows could not locate the local application data folder.");
    std::wstring directory(local_app_data.data(), length);
    directory += L"\\WacOS\\DynamicIsland\\GoogleCalendar";
    if (create_directories) {
        const std::wstring base = std::wstring(local_app_data.data(), length) + L"\\WacOS";
        const std::wstring island = base + L"\\DynamicIsland";
        for (const auto& path : { base, island, directory }) {
            if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                throw BackendError(win32_error(L"Creating the local token folder"));
            }
        }
    }
    return directory + L"\\refresh-token.bin";
}

std::vector<BYTE> read_binary_file(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) return {};
        throw BackendError(win32_error(L"Opening the saved Google Calendar token"));
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        throw BackendError(L"The saved Google Calendar token file is invalid.");
    }
    std::vector<BYTE> bytes(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD chunk_size = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1024 * 1024));
        DWORD read = 0;
        if (!ReadFile(file, bytes.data() + offset, chunk_size, &read, nullptr) || read == 0) {
            CloseHandle(file);
            throw BackendError(win32_error(L"Reading the saved Google Calendar token"));
        }
        offset += read;
    }
    CloseHandle(file);
    return bytes;
}

const BYTE kDpapiEntropy[] = "WacOS.DynamicIsland.GoogleCalendar.refresh.v1";

std::string decrypt_token_record(const std::vector<BYTE>& ciphertext) {
    if (ciphertext.empty()) return {};
    DATA_BLOB input{ static_cast<DWORD>(ciphertext.size()), const_cast<BYTE*>(ciphertext.data()) };
    DATA_BLOB entropy{ sizeof(kDpapiEntropy) - 1, const_cast<BYTE*>(kDpapiEntropy) };
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        throw BackendError(L"Windows could not decrypt the saved Google Calendar token. Reconnect Google Calendar.");
    }
    std::string result(reinterpret_cast<const char*>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}

std::vector<BYTE> encrypt_token_record(std::string_view plaintext) {
    if (plaintext.empty() || plaintext.size() > std::numeric_limits<DWORD>::max()) {
        throw BackendError(L"The Google Calendar token record is invalid.");
    }
    DATA_BLOB input{ static_cast<DWORD>(plaintext.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data())) };
    DATA_BLOB entropy{ sizeof(kDpapiEntropy) - 1, const_cast<BYTE*>(kDpapiEntropy) };
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"WacOS Google Calendar refresh token", &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        throw BackendError(L"Windows could not protect the Google Calendar refresh token with DPAPI.");
    }
    std::vector<BYTE> result(output.pbData, output.pbData + output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}

void write_binary_file_atomic(const std::wstring& path, const std::vector<BYTE>& bytes) {
    std::wstring temporary = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw BackendError(win32_error(L"Creating the protected token file"));
    std::size_t offset = 0;
    bool ok = true;
    while (offset < bytes.size()) {
        const DWORD count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + offset, count, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        offset += written;
    }
    if (ok) ok = FlushFileBuffers(file) != FALSE;
    const DWORD write_error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD error = ok ? GetLastError() : write_error;
        DeleteFileW(temporary.c_str());
        throw BackendError(win32_error(L"Saving the protected Google Calendar token", error));
    }
}

void save_token_record(const std::string& client_id, const std::string& client_secret, const std::string& refresh_token) {
    std::string record;
    record.reserve(client_id.size() + client_secret.size() + refresh_token.size() + 2);
    record += client_id;
    record.push_back('\n');
    record += client_secret;
    record.push_back('\n');
    record += refresh_token;
    const std::vector<BYTE> protected_record = encrypt_token_record(record);
    wipe(record);
    write_binary_file_atomic(token_file_path(true), protected_record);
}

bool split_token_record(std::string_view record, std::string& client_id, std::string& client_secret, std::string& refresh_token) {
    const std::size_t first = record.find('\n');
    if (first == std::string_view::npos) return false;
    const std::size_t second = record.find('\n', first + 1);
    if (second == std::string_view::npos || record.find('\n', second + 1) != std::string_view::npos) return false;
    client_id.assign(record.substr(0, first));
    client_secret.assign(record.substr(first + 1, second - first - 1));
    refresh_token.assign(record.substr(second + 1));
    return !client_id.empty() && !refresh_token.empty();
}

void remove_saved_token_checked() {
    const std::wstring path = token_file_path(false);
    if (!DeleteFileW(path.c_str())) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            throw BackendError(win32_error(L"Deleting the saved Google Calendar token", error));
        }
    }
}

void remove_saved_token() noexcept {
    try { remove_saved_token_checked(); }
    catch (...) {}
}

std::wstring format_now_utc() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    wchar_t value[40]{};
    swprintf_s(value, L"%04u-%02u-%02uT%02u:%02u:%02uZ",
               now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    return value;
}

bool is_safe_https_url(std::wstring_view value) {
    if (value.size() < 9 || value.size() > 4096) return false;
    for (const wchar_t c : value) {
        if (c <= 0x20 || c == 0x7f || c == L'\\') return false;
    }
    if (_wcsnicmp(value.data(), L"https://", 8) != 0) return false;
    std::wstring url(value);
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUserNameLength = static_cast<DWORD>(-1);
    parts.dwPasswordLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS ||
        parts.dwHostNameLength == 0 || parts.dwUserNameLength != 0 || parts.dwPasswordLength != 0 ||
        parts.nPort != INTERNET_DEFAULT_HTTPS_PORT) return false;
    const std::wstring_view host(parts.lpszHostName, parts.dwHostNameLength);
    if (host.empty() || host.front() == L'.' || host.back() == L'.') return false;
    for (const wchar_t c : host) {
        const bool valid = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                           (c >= L'0' && c <= L'9') || c == L'.' || c == L'-' || c == L':';
        if (!valid) return false;
    }
    const std::wstring lower(host);
    if (_wcsicmp(lower.c_str(), L"localhost") == 0 ||
        (lower.size() > 6 && _wcsnicmp(lower.c_str() + lower.size() - 6, L".local", 6) == 0)) return false;
    return true;
}

std::wstring safe_https_field(const Json& object, std::string_view key) {
    std::wstring candidate = member_wide(object, key, 16384);
    if (!candidate.empty() && !is_safe_https_url(candidate)) candidate.clear();
    return candidate;
}

std::wstring conference_url(const Json& event) {
    const Json* conference = member(event, "conferenceData");
    if (conference && conference->kind == Json::Kind::object) {
        const Json* points = member(*conference, "entryPoints");
        if (points && points->kind == Json::Kind::array) {
            for (const Json& point : points->array) {
                if (point.kind != Json::Kind::object || member_string(point, "entryPointType", 64) != "video") continue;
                std::wstring candidate = member_wide(point, "uri", 16384);
                if (!candidate.empty() && is_safe_https_url(candidate)) return candidate;
            }
        }
    }
    return safe_https_field(event, "hangoutLink");
}

std::string member_string_optional(const Json& object, std::string_view key) {
    const Json* value = member(object, key);
    if (!value || value->kind == Json::Kind::null_value) return {};
    if (value->kind != Json::Kind::string) return {};
    return value->scalar;
}

std::wstring event_start_or_end(const Json& event, std::string_view key, bool& all_day) {
    const Json* time = member(event, key);
    if (!time || time->kind != Json::Kind::object) return {};
    const std::string date_time = member_string_optional(*time, "dateTime");
    if (!date_time.empty()) return utf8_to_wide(date_time);
    const std::string date = member_string_optional(*time, "date");
    if (!date.empty()) {
        all_day = true;
        return utf8_to_wide(date);
    }
    return {};
}

Event parse_event(const Json& json) {
    Event event;
    event.id = member_wide(json, "id", 4096);
    event.summary = member_wide(json, "summary", 16384);
    event.start = event_start_or_end(json, "start", event.all_day);
    bool end_all_day = false;
    event.end = event_start_or_end(json, "end", end_all_day);
    event.all_day = event.all_day || end_all_day;
    event.location = member_wide(json, "location", 16384);
    event.description = member_wide(json, "description", 65536);
    event.html_url = safe_https_field(json, "htmlLink");
    event.conference_url = conference_url(json);
    return event;
}

std::wstring exception_message() {
    try {
        throw;
    } catch (const BackendError& error) {
        return error.message();
    } catch (const std::exception& error) {
        try { return utf8_to_wide(error.what()); }
        catch (...) { return L"An unexpected error occurred in the Google Calendar backend."; }
    } catch (...) {
        return L"An unexpected error occurred in the Google Calendar backend.";
    }
}

}  // namespace

struct Client::Impl {
    Impl() {
        try {
            const std::vector<BYTE> encrypted = read_binary_file(token_file_path(false));
            if (!encrypted.empty()) {
                std::string record = decrypt_token_record(encrypted);
                std::string loaded_client_id;
                std::string loaded_client_secret;
                std::string loaded_refresh_token;
                const bool valid = split_token_record(record, loaded_client_id, loaded_client_secret, loaded_refresh_token);
                wipe(record);
                if (!valid) throw BackendError(L"The saved Google Calendar token record is invalid. Reconnect Google Calendar.");
                client_id = std::move(loaded_client_id);
                client_secret = std::move(loaded_client_secret);
                refresh_token = std::move(loaded_refresh_token);
                set_state(ConnectionState::connected);
            }
        } catch (...) {
            remove_saved_token();
            set_state(ConnectionState::disconnected, exception_message());
        }
    }

    ~Impl() {
        wipe(client_secret);
        wipe(refresh_token);
        wipe(access_token);
    }

    State get_state() const {
        std::lock_guard<std::mutex> lock(state_mutex);
        return current_state;
    }

    void set_state(ConnectionState connection, std::wstring error = {}) {
        std::lock_guard<std::mutex> lock(state_mutex);
        current_state.connection = connection;
        current_state.last_error = std::move(error);
    }

    void clear_session() noexcept {
        wipe(client_id);
        wipe(client_secret);
        wipe(refresh_token);
        wipe(access_token);
        access_expires_at = {};
    }

    HttpResponse token_post(const std::string& form) {
        return http_request(L"oauth2.googleapis.com", L"POST", L"/token",
                            L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n", form);
    }

    TokenResponse exchange_code(const ClientCredentials& credentials, std::string_view code,
                                std::string_view verifier, std::string_view redirect_uri) {
        std::string form = "client_id=" + percent_encode(credentials.client_id);
        if (!credentials.client_secret.empty()) form += "&client_secret=" + percent_encode(credentials.client_secret);
        form += "&code=" + percent_encode(code);
        form += "&code_verifier=" + percent_encode(verifier);
        form += "&redirect_uri=" + percent_encode(redirect_uri);
        form += "&grant_type=authorization_code";
        return parse_token_response(token_post(form));
    }

    TokenResponse refresh_access_token() {
        if (refresh_token.empty() || client_id.empty()) throw BackendError(L"Connect Google Calendar before refreshing events.");
        std::string form = "client_id=" + percent_encode(client_id);
        if (!client_secret.empty()) form += "&client_secret=" + percent_encode(client_secret);
        form += "&refresh_token=" + percent_encode(refresh_token);
        form += "&grant_type=refresh_token";
        return parse_token_response(token_post(form));
    }

    void apply_token_response(TokenResponse token, bool persist_rotation) {
        if (token.access_token.empty()) throw BackendError(L"Google did not return an access token.");
        if (!token.refresh_token.empty() && token.refresh_token != refresh_token) {
            if (persist_rotation) save_token_record(client_id, client_secret, token.refresh_token);
            wipe(refresh_token);
            refresh_token = std::move(token.refresh_token);
        }
        wipe(access_token);
        access_token = std::move(token.access_token);
        access_expires_at = std::chrono::steady_clock::now() + token.expires_in;
    }

    void ensure_access_token() {
        if (!access_token.empty() && std::chrono::steady_clock::now() + std::chrono::seconds(30) < access_expires_at) return;
        TokenResponse token = refresh_access_token();
        apply_token_response(std::move(token), true);
    }

    HttpResponse authorized_get(const std::wstring& path) {
        ensure_access_token();
        const auto send = [this, &path]() {
            const std::wstring headers = L"Authorization: Bearer " + ascii_wide(access_token) + L"\r\nAccept: application/json\r\n";
            return http_request(L"www.googleapis.com", L"GET", path, headers);
        };
        HttpResponse response = send();
        if (response.status == 401) {
            wipe(access_token);
            access_expires_at = {};
            ensure_access_token();
            response = send();
        }
        require_success(response);
        return response;
    }

    std::vector<Calendar> list_calendars() {
        std::vector<Calendar> result;
        std::string page_token;
        for (unsigned page = 0; page < 100; ++page) {
            std::string query = "maxResults=250&fields=items(id,summary,timeZone,primary),nextPageToken";
            if (!page_token.empty()) query += "&pageToken=" + percent_encode(page_token);
            const HttpResponse response = authorized_get(ascii_wide("/calendar/v3/users/me/calendarList?" + query));
            const Json json = JsonParser(response.body).parse();
            const Json* items = member(json, "items");
            if (items && items->kind == Json::Kind::array) {
                for (const Json& item : items->array) {
                    if (item.kind != Json::Kind::object) continue;
                    Calendar calendar;
                    calendar.id = member_wide(item, "id", 4096);
                    if (calendar.id.empty()) continue;
                    calendar.summary = member_wide(item, "summary", 16384);
                    calendar.time_zone = member_wide(item, "timeZone", 512);
                    calendar.primary = member_bool(item, "primary");
                    result.push_back(std::move(calendar));
                    if (result.size() >= kMaxCalendarCount) return result;
                }
            }
            page_token = member_string(json, "nextPageToken", 8192);
            if (page_token.empty()) break;
        }
        return result;
    }

    std::vector<Event> list_events(const std::wstring& calendar_id, std::size_t max_results) {
        std::vector<Event> result;
        if (max_results == 0) return result;
        const std::string calendar_id_utf8 = wide_to_utf8(calendar_id);
        const std::size_t target_count = std::min<std::size_t>(max_results, 2500);
        const std::size_t page_size = std::min<std::size_t>(250, target_count);
        const std::string time_min = percent_encode(wide_to_utf8(format_now_utc()));
        const std::string fields = "items(id,summary,start,end,location,description,htmlLink,hangoutLink,conferenceData(entryPoints(entryPointType,uri)),status),nextPageToken";
        std::string page_token;
        for (unsigned page = 0; page < 100 && result.size() < target_count; ++page) {
            std::string query = "maxResults=" + std::to_string(page_size) + "&singleEvents=true&orderBy=startTime";
            query += "&timeMin=" + time_min;
            query += "&fields=" + percent_encode(fields);
            if (!page_token.empty()) query += "&pageToken=" + percent_encode(page_token);
            const std::string path = "/calendar/v3/calendars/" + percent_encode(calendar_id_utf8) + "/events?" + query;
            const HttpResponse response = authorized_get(ascii_wide(path));
            const Json json = JsonParser(response.body).parse();
            const Json* items = member(json, "items");
            if (items && items->kind == Json::Kind::array) {
                for (const Json& item : items->array) {
                    if (item.kind != Json::Kind::object || member_string_optional(item, "status") == "cancelled") continue;
                    result.push_back(parse_event(item));
                    if (result.size() >= target_count) break;
                }
            }
            page_token = member_string(json, "nextPageToken", 8192);
            if (page_token.empty()) break;
        }
        return result;
    }

    mutable std::mutex state_mutex;
    std::mutex operation_mutex;
    State current_state;
    std::string client_id;
    std::string client_secret;
    std::string refresh_token;
    std::string access_token;
    std::chrono::steady_clock::time_point access_expires_at{};
};

Client::Client() : impl_(std::make_unique<Impl>()) {}
Client::~Client() = default;
Client::Client(Client&&) noexcept = default;
Client& Client::operator=(Client&&) noexcept = default;

State Client::connect(const std::wstring& desktop_client_json_path) {
    if (!impl_) return { ConnectionState::disconnected, L"This Google Calendar client has been moved from." };
    std::lock_guard<std::mutex> operation_lock(impl_->operation_mutex);
    const State before = impl_->get_state();
    impl_->set_state(ConnectionState::connecting);
    std::string verifier;
    try {
        const ClientCredentials credentials = read_desktop_client_json(desktop_client_json_path);
        verifier = random_base64url(32);
        const std::string challenge = sha256_base64url(verifier);
        const std::string state = random_base64url(32);

        // Use the already-bound ephemeral port when computing the redirect
        // URI. The listener remains open through browser authorization.
        WsaSession winsock;
        SocketHandle listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        if (!listener) throw BackendError(win32_error(L"Creating the local OAuth listener", static_cast<DWORD>(WSAGetLastError())));
        BOOL exclusive = TRUE;
        if (setsockopt(listener.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == SOCKET_ERROR) {
            throw BackendError(win32_error(L"Securing the local OAuth listener", static_cast<DWORD>(WSAGetLastError())));
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
            listen(listener.get(), 4) == SOCKET_ERROR) {
            throw BackendError(win32_error(L"Starting the local OAuth listener", static_cast<DWORD>(WSAGetLastError())));
        }
        int address_size = sizeof(address);
        if (getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &address_size) == SOCKET_ERROR) {
            throw BackendError(win32_error(L"Reading the local OAuth listener port", static_cast<DWORD>(WSAGetLastError())));
        }
        char redirect_ascii[64]{};
        sprintf_s(redirect_ascii, "http://127.0.0.1:%hu", ntohs(address.sin_port));
        const std::string redirect_uri(redirect_ascii);
        const std::string scope = std::string(kCalendarListScope) + " " + kEventsScope;
        std::string auth_url = "https://accounts.google.com/o/oauth2/v2/auth?";
        auth_url += "client_id=" + percent_encode(credentials.client_id);
        auth_url += "&redirect_uri=" + percent_encode(redirect_uri);
        auth_url += "&response_type=code&scope=" + percent_encode(scope);
        auth_url += "&access_type=offline&prompt=consent";
        auth_url += "&code_challenge=" + percent_encode(challenge) + "&code_challenge_method=S256";
        auth_url += "&state=" + percent_encode(state);
        const std::wstring auth_url_wide = ascii_wide(auth_url);
        const HINSTANCE opened = ShellExecuteW(nullptr, L"open", auth_url_wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(opened) <= 32) throw BackendError(L"Windows could not open the Google authorization page in the browser.");

        const OAuthCallback callback = await_oauth_callback(listener.get(), state);
        TokenResponse token = impl_->exchange_code(credentials, callback.code, verifier, redirect_uri);
        wipe(verifier);
        if (token.refresh_token.empty()) throw BackendError(L"Google did not issue a refresh token. Try connecting again and approve offline access.");
        save_token_record(credentials.client_id, credentials.client_secret, token.refresh_token);

        impl_->clear_session();
        impl_->client_id = credentials.client_id;
        impl_->client_secret = credentials.client_secret;
        impl_->refresh_token = std::move(token.refresh_token);
        impl_->apply_token_response(std::move(token), false);
        impl_->set_state(ConnectionState::connected);
    } catch (...) {
        const std::wstring error = exception_message();
        wipe(verifier);
        impl_->set_state(before.connection == ConnectionState::connected ? ConnectionState::connected : ConnectionState::disconnected,
                         error);
    }
    return impl_->get_state();
}

RefreshResult Client::refresh(const std::wstring& calendar_id, std::size_t max_results) {
    RefreshResult result;
    result.selected_calendar_id = calendar_id.empty() ? L"primary" : calendar_id;
    if (!impl_) {
        result.state = { ConnectionState::disconnected, L"This Google Calendar client has been moved from." };
        return result;
    }
    std::lock_guard<std::mutex> operation_lock(impl_->operation_mutex);
    const State before = impl_->get_state();
    if (impl_->refresh_token.empty() || impl_->client_id.empty()) {
        impl_->set_state(ConnectionState::disconnected, L"Connect Google Calendar before refreshing events.");
        result.state = impl_->get_state();
        return result;
    }
    try {
        impl_->set_state(ConnectionState::connected);
        result.calendars = impl_->list_calendars();
        result.events = impl_->list_events(result.selected_calendar_id, max_results);
        impl_->set_state(ConnectionState::connected);
    } catch (const BackendError& error) {
        if (error.oauth_code() == "invalid_grant") {
            remove_saved_token();
            impl_->clear_session();
            impl_->set_state(ConnectionState::disconnected, error.message());
        } else {
            impl_->set_state(before.connection == ConnectionState::connected ? ConnectionState::connected : ConnectionState::disconnected,
                             error.message());
        }
    } catch (...) {
        impl_->set_state(before.connection == ConnectionState::connected ? ConnectionState::connected : ConnectionState::disconnected,
                         exception_message());
    }
    result.state = impl_->get_state();
    return result;
}

State Client::disconnect() {
    if (!impl_) return { ConnectionState::disconnected, L"This Google Calendar client has been moved from." };
    std::lock_guard<std::mutex> operation_lock(impl_->operation_mutex);
    impl_->set_state(ConnectionState::disconnecting);
    std::wstring error_message;
    try {
        if (!impl_->refresh_token.empty()) {
            const std::string form = "token=" + percent_encode(impl_->refresh_token);
            const HttpResponse response = http_request(L"oauth2.googleapis.com", L"POST", L"/revoke",
                L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n", form);
            require_success(response);
        }
    } catch (...) {
        error_message = exception_message();
    }
    try {
        remove_saved_token_checked();
    } catch (...) {
        const std::wstring delete_error = exception_message();
        if (error_message.empty()) error_message = delete_error;
        else error_message += L" The local token file could not be deleted: " + delete_error;
    }
    impl_->clear_session();
    impl_->set_state(ConnectionState::disconnected, std::move(error_message));
    return impl_->get_state();
}

State Client::state() const {
    if (!impl_) return { ConnectionState::disconnected, L"This Google Calendar client has been moved from." };
    return impl_->get_state();
}

}  // namespace ilha_agenda
