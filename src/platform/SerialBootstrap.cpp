#include "SerialBootstrap.h"

#include <Arduino.h>

#include "console_config.h"

namespace SerialBootstrap {

void begin()
{
  Serial.begin(115200);
#if CONSOLE_DUAL_PORT
  Serial0.begin(CONSOLE_UART0_BAUD, SERIAL_8N1, CONSOLE_UART0_RX_PIN, CONSOLE_UART0_TX_PIN);
#endif
}

}  // namespace SerialBootstrap
