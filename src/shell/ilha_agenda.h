#pragma once

// Non-UI Google Calendar client used by the Dynamic Island.
//
// Calls are synchronous and may wait on the network or, for connect(), on the
// user completing OAuth in their browser. Run connect(), refresh(), and
// disconnect() on a worker thread. Calls on one Client are serialized; state()
// is thread-safe and does not wait for an in-flight network operation.
//
// The implementation uses WinHTTP, Winsock, BCrypt, DPAPI, and ShellExecute.
// Link winhttp.lib, ws2_32.lib, bcrypt.lib, crypt32.lib, and shell32.lib when
// the implementation is compiled as ilha_agenda.cpp.

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace ilha_agenda {

enum class ConnectionState {
    disconnected,
    connecting,
    connected,
    disconnecting
};

struct State {
    ConnectionState connection = ConnectionState::disconnected;
    // Empty unless the most recent operation failed or remote revocation
    // could not be confirmed. A failed refresh does not erase a valid session.
    std::wstring last_error;
};

struct Calendar {
    std::wstring id;
    std::wstring summary;
    std::wstring time_zone;
    bool primary = false;
};

struct Event {
    std::wstring id;
    std::wstring summary;
    std::wstring start;  // RFC 3339 dateTime, or YYYY-MM-DD for all-day events.
    std::wstring end;    // RFC 3339 dateTime, or YYYY-MM-DD for all-day events.
    std::wstring location;
    std::wstring description;  // API-provided content; render as text unless the UI sanitizes HTML.
    // Empty unless Google returned a syntactically valid HTTPS URL. These are
    // data only; the caller decides whether and when to open them.
    std::wstring html_url;
    std::wstring conference_url;
    bool all_day = false;
};

struct RefreshResult {
    State state;
    // Calendar list is refreshed on each call. An empty calendar_id selects
    // "primary"; otherwise it selects the exact calendar ID supplied.
    std::wstring selected_calendar_id;
    std::vector<Calendar> calendars;
    std::vector<Event> events;
};

class Client final {
public:
    Client();
    ~Client();

    Client(Client&&) noexcept;
    Client& operator=(Client&&) noexcept;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // Starts Google Desktop OAuth using the user-selected installed-app JSON
    // file. The file is read locally and never copied into the repository.
    // The returned state is connected only after consent succeeds and the
    // refresh token has been protected with DPAPI and saved for this user.
    State connect(const std::wstring& desktop_client_json_path);

    // Lists accessible calendars and upcoming, expanded events for the chosen
    // calendar. Access-token expiry is handled automatically with the stored
    // refresh token. max_results is capped by the Calendar API limit.
    RefreshResult refresh(
        const std::wstring& calendar_id = L"",
        std::size_t max_results = 20);

    // Revokes the saved Google token and removes local token state. Even if
    // the network revocation fails, local credentials are erased and the
    // returned state is disconnected with the failure in last_error.
    State disconnect();

    // Returns the latest connection state. Safe to call from the UI thread
    // while a worker is inside connect(), refresh(), or disconnect().
    State state() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ilha_agenda
