#pragma once

#include <Arduino.h>

// GPIO43 is the panel's UART0 TX pin and is also the only practical signal
// pin on the exposed P1 connector. Once it is used for the IR transmitter,
// application logging must never drive the hardware UART. Keep the existing
// diagnostic calls compilable while turning them into no-ops.
class SilentSerialSink {
 public:
  void begin(unsigned long) {}
  void end() {}

  size_t println() { return 0; }

  template <typename T>
  size_t println(const T &) {
    return 0;
  }

  template <typename... Args>
  size_t printf(const char *, Args...) {
    return 0;
  }
};

static SilentSerialSink silent_serial_sink;

#ifdef Serial
#undef Serial
#endif
#define Serial silent_serial_sink
