// 2nd-stage bootloader hooks.
//
// The MAX3232 transmitter inputs have no pull-ups ("Connect unused inputs to
// GND or VCC", MAX3232 datasheet p.7), and the ESP32-S3 leaves IO10, IO11 and
// IO14 as un-pulled inputs at reset. Until the app sets up the UARTs (after
// the recovery-button gesture, which can wait up to 30 s) the RS-232 outputs
// to the FLARM and both instruments would sit at an undefined level: a
// continuous break or random bits. Pulling the TX lines high (= RS-232 idle /
// mark) here leaves only the ROM stage uncovered. app_main repeats this for
// boards whose bootloader predates the hook (OTA never updates the
// bootloader), and the UART drivers take the pins over later; the push-pull
// TX output overrides the weak pull-up.

#include "esp_rom_gpio.h"

// Referenced by the bootloader link (-u bootloader_hooks_include) so the
// linker keeps this file and its strong hook definitions.
void bootloader_hooks_include(void)
{
}

// Runs before bootloader_init(): no BSS, no flash cache. Only the ROM pad
// helper is used, which writes the IO_MUX pull bits and nothing else.
void bootloader_before_init(void)
{
    esp_rom_gpio_pad_pullup_only(10);  // FLARM_TX_TTL  -> U7 T1IN -> J1
    esp_rom_gpio_pad_pullup_only(11);  // INSTR2_TX_TTL -> U7 T2IN -> P3
    esp_rom_gpio_pad_pullup_only(14);  // INSTR1_TX_TTL -> U8 T1IN -> P2
}
