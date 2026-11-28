idf_component_register(
    SRCS "app_main.c" "usb_hid.c" "keys.c" "typer.c" "net.c" "tailnet.c" "web.c" "logbuf.c" "serial_cmd.c" "board_led.c" "schedule.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_http_server esp_wifi esp_netif esp_event esp_timer esp_ringbuf esp_app_format
                  app_update nvs_flash json mbedtls lwip microlink esp_driver_uart esp_driver_gpio
)

# Serve the page gzipped: smaller in flash and quicker over Tailscale relays.
idf_build_get_property(python PYTHON)
set(page_src "${CMAKE_CURRENT_SOURCE_DIR}/www/index.html")
set(page_gz "${CMAKE_CURRENT_BINARY_DIR}/index.html.gz")
add_custom_command(
    OUTPUT "${page_gz}"
    COMMAND "${python}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/gzip_page.py" "${page_src}" "${page_gz}"
    DEPENDS "${page_src}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/gzip_page.py"
    VERBATIM
)
add_custom_target(page_gz DEPENDS "${page_gz}")
target_add_binary_data(${COMPONENT_LIB} "${page_gz}" BINARY DEPENDS page_gz)
