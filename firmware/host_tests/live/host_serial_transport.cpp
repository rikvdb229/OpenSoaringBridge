#include "host_serial_transport.hpp"

#include <stdexcept>
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace {

std::string win_path(const std::string& port) {
    if (port.rfind("\\\\.\\", 0) == 0) return port;
    return "\\\\.\\" + port;
}

}  // namespace

HostSerialTransport::HostSerialTransport(const std::string& port, int baud, int default_timeout_ms)
    : default_timeout_ms_(default_timeout_ms), port_name_(port) {
    const std::string path = win_path(port);
    HANDLE h = CreateFileA(path.c_str(),
                           GENERIC_READ | GENERIC_WRITE,
                           0,
                           nullptr,
                           OPEN_EXISTING,
                           0,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("CreateFileA failed for " + path +
                                 " (error " + std::to_string(static_cast<unsigned long>(GetLastError())) + ")");
    }
    handle_ = h;

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) {
        CloseHandle(h);
        throw std::runtime_error("GetCommState failed");
    }
    dcb.BaudRate = static_cast<DWORD>(baud);
    dcb.ByteSize = 8;
    dcb.Parity   = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary  = TRUE;
    dcb.fOutxCtsFlow    = FALSE;
    dcb.fOutxDsrFlow    = FALSE;
    dcb.fDtrControl     = DTR_CONTROL_ENABLE;
    dcb.fRtsControl     = RTS_CONTROL_ENABLE;
    dcb.fOutX           = FALSE;
    dcb.fInX            = FALSE;
    dcb.fNull           = FALSE;
    dcb.fAbortOnError   = FALSE;
    if (!SetCommState(h, &dcb)) {
        CloseHandle(h);
        throw std::runtime_error("SetCommState failed");
    }

    apply_read_timeout(default_timeout_ms_);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
}

HostSerialTransport::~HostSerialTransport() {
    if (handle_) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

void HostSerialTransport::apply_read_timeout(int timeout_ms) {
    if (timeout_ms == last_timeout_ms_) return;
    COMMTIMEOUTS to{};
    if (timeout_ms <= 0) {
        // Non-blocking: return immediately with whatever is buffered.
        to.ReadIntervalTimeout         = MAXDWORD;
        to.ReadTotalTimeoutMultiplier  = 0;
        to.ReadTotalTimeoutConstant    = 0;
    } else {
        to.ReadIntervalTimeout         = 0;
        to.ReadTotalTimeoutMultiplier  = 0;
        to.ReadTotalTimeoutConstant    = static_cast<DWORD>(timeout_ms);
    }
    to.WriteTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant   = 5000;
    if (!SetCommTimeouts(static_cast<HANDLE>(handle_), &to)) {
        throw std::runtime_error("SetCommTimeouts failed");
    }
    last_timeout_ms_ = timeout_ms;
}

std::optional<std::uint8_t> HostSerialTransport::read_byte(int timeout_ms) {
    apply_read_timeout(timeout_ms);
    std::uint8_t b = 0;
    DWORD nread = 0;
    if (!ReadFile(static_cast<HANDLE>(handle_), &b, 1, &nread, nullptr)) {
        throw std::runtime_error("ReadFile failed (error " +
                                 std::to_string(static_cast<unsigned long>(GetLastError())) + ")");
    }
    if (nread == 0) return std::nullopt;
    return b;
}

void HostSerialTransport::write(std::span<const std::uint8_t> data) {
    DWORD written = 0;
    const auto to_write = static_cast<DWORD>(data.size());
    if (!WriteFile(static_cast<HANDLE>(handle_), data.data(), to_write, &written, nullptr)) {
        throw std::runtime_error("WriteFile failed (error " +
                                 std::to_string(static_cast<unsigned long>(GetLastError())) + ")");
    }
    if (written != to_write) {
        throw std::runtime_error("Short WriteFile: " + std::to_string(written) + "/" +
                                 std::to_string(to_write));
    }
}

void HostSerialTransport::flush_input() {
    PurgeComm(static_cast<HANDLE>(handle_), PURGE_RXCLEAR);
}
