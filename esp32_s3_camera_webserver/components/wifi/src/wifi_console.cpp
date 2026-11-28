#include "wifi_station_module.hpp"

#include <cstring>

#include "esp_console.h"
#include "sdkconfig.h"
#if CONFIG_ESP_CONSOLE_UART
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#elif CONFIG_ESP_CONSOLE_USB_CDC
#include <fcntl.h>
#include <unistd.h>
#endif
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif

namespace wifi {
namespace {
constexpr char usage[] = R"(wifi set "SSID" ["PASSWORD"] | wifi status)";
#if CONFIG_ESP_CONSOLE_UART
constexpr auto consoleUart = static_cast<uart_port_t>(CONFIG_ESP_CONSOLE_UART_NUM);
#endif
} // namespace

void WiFiStationModule::startConsole()
{
#if CONFIG_ESP_CONSOLE_UART
    const esp_err_t uart = uart_driver_install(consoleUart, 512, 0, 0, nullptr, 0);
    if (uart == ESP_OK) {
        uart_vfs_dev_use_driver(consoleUart);
        primary_input_.active = true;
    } else {
        log_.error("could not start UART console ({})", esp_err_to_name(uart));
    }
#elif CONFIG_ESP_CONSOLE_USB_CDC
    stdin_flags_ = fcntl(STDIN_FILENO, F_GETFL);
    primary_input_.active = stdin_flags_ >= 0 &&
        fcntl(STDIN_FILENO, F_SETFL, stdin_flags_ | O_NONBLOCK) == 0;
    if (!primary_input_.active) {
        log_.error("could not start USB CDC console");
    }
#endif
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
    // The default build mirrors logs to native USB. Read its RX driver directly
    // because stdin only receives bytes from the primary console.
    usb_serial_jtag_driver_config_t usb = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    const esp_err_t err = usb_serial_jtag_driver_install(&usb);
    if (err == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
        usb_input_.active = true;
    } else {
        log_.error("could not start USB Serial/JTAG console ({})", esp_err_to_name(err));
    }
#endif
    if (primary_input_.active || usb_input_.active) {
        log_.info("serial commands: {}", usage);
    }
}

void WiFiStationModule::stopConsole()
{
#if CONFIG_ESP_CONSOLE_UART
    if (primary_input_.active) {
        uart_vfs_dev_use_nonblocking(consoleUart);
        uart_driver_delete(consoleUart);
    }
#elif CONFIG_ESP_CONSOLE_USB_CDC
    if (primary_input_.active) {
        fcntl(STDIN_FILENO, F_SETFL, stdin_flags_);
    }
#endif
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
    if (usb_input_.active) {
        usb_serial_jtag_vfs_use_nonblocking();
        usb_serial_jtag_driver_uninstall();
    }
#endif
    primary_input_ = {};
    usb_input_ = {};
}

void WiFiStationModule::pollConsole()
{
    [[maybe_unused]] char bytes[256];
#if CONFIG_ESP_CONSOLE_UART
    if (primary_input_.active) {
        const int count = uart_read_bytes(consoleUart, bytes, sizeof(bytes), 0);
        consumeInput(primary_input_, bytes, count);
    }
#elif CONFIG_ESP_CONSOLE_USB_CDC
    if (primary_input_.active) {
        consumeInput(primary_input_, bytes, read(STDIN_FILENO, bytes, sizeof(bytes)));
    }
#endif
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
    if (usb_input_.active) {
        const int count = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), 0);
        consumeInput(usb_input_, bytes, count);
    }
#endif
}

void WiFiStationModule::consumeInput(ConsoleInput& input, const char* bytes, int count)
{
    for (int i = 0; i < count; ++i) {
        const auto ch = static_cast<unsigned char>(bytes[i]);
        if (ch == '\r' || ch == '\n') {
            if (input.used == sizeof(input.line)) {
                log_.warn("serial command too long");
            } else if (input.used > 0) {
                input.line[input.used] = '\0';
                runCommand(input.line);
            }
            std::memset(input.line, 0, input.used);
            input.used = 0;
        } else if (ch == 21 || ch == 3) { // Ctrl-U or Ctrl-C clears a partial line.
            std::memset(input.line, 0, input.used);
            input.used = 0;
        } else if (input.used < sizeof(input.line)) {
            if (ch == '\b' || ch == 127) {
                if (input.used > 0) {
                    --input.used;
                }
            } else if (ch >= ' ') {
                input.line[input.used++] = ch;
            }
        }
    }
}

void WiFiStationModule::runCommand(char* line)
{
    char* argv[6]; // Allow one extra argument so excess input is rejected.
    const size_t argc = esp_console_split_argv(line, argv, 6);
    if (argc && std::strcmp(argv[0], "wifi") == 0) {
        if ((argc == 3 || argc == 4) && std::strcmp(argv[1], "set") == 0) {
            tryNetwork(argv[2], argc == 4 ? argv[3] : "");
            return;
        }
        if (argc == 1 || (argc == 2 && std::strcmp(argv[1], "status") == 0)) {
            printStatus();
            return;
        }
    }
    log_.info("serial commands: {}", usage);
}

void WiFiStationModule::printStatus()
{
    std::lock_guard lock(mutex_);
    if (state_ == State::Online || state_ == State::GotIp) {
        log_.info("connected, ip={}", ip_);
    } else if (trial_deadline_us_) {
        log_.info("trying new Wi-Fi credentials");
    } else if (preferred_.sta.ssid[0]) {
        log_.info("connecting to configured Wi-Fi network");
    } else {
        log_.info("waiting for serial Wi-Fi setup");
    }
}

} // namespace wifi
