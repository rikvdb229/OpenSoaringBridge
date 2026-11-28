# 2nd-stage bootloader hooks (ESP-IDF bootloader_components mechanism, see
# examples/custom_bootloader/bootloader_hooks). Built only into the
# bootloader, never into the app.
idf_component_register(SRCS "hooks.c"
                       PRIV_REQUIRES esp_rom)
