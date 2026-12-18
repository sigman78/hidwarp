// The COM port with overlapped I/O. Windows serialises synchronous I/O on a file object, so
// a ReadFile waiting in the reader thread would hold up every WriteFile until it timed out
// (88 ms average per ping measured). Overlapped I/O lets one read and one write run at once.
// The port is set up 8N1 with no flow control and DTR/RTS disabled, so opening it does not
// reset the ESP32.
#include "win.h"

#include <setupapi.h>
#include <initguid.h>
#include <ntddser.h>

#include <system_error>

namespace {

std::string last_error() { return std::system_category().message(int(GetLastError())); }

class SerialPort : public Transport {
public:
    explicit SerialPort(const std::string& name) {
        auto path = sys::wide(name.starts_with("\\") ? name : "\\\\.\\" + name);
        h_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_FLAG_OVERLAPPED, nullptr);
        if (h_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error(std::format("opening {}: {}", name, last_error()));
        DCB dcb{sizeof dcb};
        GetCommState(h_, &dcb);
        dcb.BaudRate = 115200;  // ignored by USB CDC, but must be valid
        dcb.ByteSize = 8, dcb.Parity = NOPARITY, dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = 1, dcb.fParity = 0, dcb.fOutxCtsFlow = 0, dcb.fOutxDsrFlow = 0;
        dcb.fDtrControl = DTR_CONTROL_DISABLE, dcb.fRtsControl = RTS_CONTROL_DISABLE;
        dcb.fDsrSensitivity = 0, dcb.fOutX = 0, dcb.fInX = 0, dcb.fErrorChar = 0, dcb.fNull = 0;
        dcb.fAbortOnError = 0;
        // reads return as soon as any byte arrives, or empty after 50 ms
        COMMTIMEOUTS t{MAXDWORD, MAXDWORD, 50, 0, 1000};
        if (!SetCommState(h_, &dcb) || !SetCommTimeouts(h_, &t)) {
            CloseHandle(h_);
            throw std::runtime_error(std::format("setting up {}: {}", name, last_error()));
        }
        rd_ev_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // only once nothing can throw
        wr_ev_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~SerialPort() override {
        CloseHandle(h_);
        CloseHandle(rd_ev_);
        CloseHandle(wr_ev_);
    }

    int read(uint8_t* buf, size_t n) override {
        OVERLAPPED ov{.hEvent = rd_ev_};
        DWORD got = 0;
        if (!ReadFile(h_, buf, DWORD(n), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) return -1;
        return GetOverlappedResult(h_, &ov, &got, TRUE) ? int(got) : -1;
    }

    bool write(std::span<const uint8_t> data) override {
        while (!data.empty()) {
            OVERLAPPED ov{.hEvent = wr_ev_};
            DWORD put = 0;
            if (!WriteFile(h_, data.data(), DWORD(data.size()), nullptr, &ov) &&
                GetLastError() != ERROR_IO_PENDING)
                return false;
            if (!GetOverlappedResult(h_, &ov, &put, TRUE) || !put) return false;
            data = data.subspan(put);
        }
        return true;
    }

private:
    HANDLE h_;
    HANDLE rd_ev_, wr_ev_;
};

// COM ports of Espressif USB Serial/JTAG devices (VID 303A, PID 1001).
std::vector<std::string> esp_ports() {
    std::vector<std::string> ports;
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_COMPORT, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return ports;
    SP_DEVINFO_DATA dev{sizeof dev};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++) {
        wchar_t ids[512] = {};
        SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, nullptr, (BYTE*)ids, sizeof ids - 4,
                                          nullptr);
        if (!wcsstr(_wcsupr(ids), L"VID_303A&PID_1001")) continue;
        HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE) continue;
        wchar_t name[64];
        DWORD len = sizeof name;
        if (!RegGetValueW(key, nullptr, L"PortName", RRF_RT_REG_SZ, nullptr, name, &len))
            ports.push_back(sys::utf8(name));
        RegCloseKey(key);
    }
    SetupDiDestroyDeviceInfoList(set);
    return ports;
}

}  // namespace

namespace serial {

Opener opener(std::optional<std::string> port) {
    return [port] {
        auto ports = port ? std::vector{*port} : esp_ports();
        if (ports.empty()) throw std::runtime_error("no ESP32 USB Serial/JTAG port found");
        std::string errs;
        for (auto& p : ports) {
            try {
                auto dev = std::make_unique<Device>(std::make_unique<SerialPort>(p), 700ms);
                auto hello = dev->hello();
                if (hello.major != KBD_PROTO_MAJOR)
                    throw std::runtime_error(
                        std::format("protocol mismatch: device speaks {}.{}, this app {}.{}", hello.major,
                                    hello.minor, KBD_PROTO_MAJOR, KBD_PROTO_MINOR));
                dev->timeout = 1500ms;
                return Connection{std::move(dev), hello, p};
            } catch (const std::exception& e) {
                errs += (errs.empty() ? "" : "; ") + p + ": " + e.what();
            }
        }
        throw std::runtime_error(errs);
    };
}

}  // namespace serial
