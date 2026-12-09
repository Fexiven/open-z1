idf_component_register(SRCS "src/pendant.c" "src/pendant_fmt.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES board nvs_flash esp_timer esp_driver_usb_serial_jtag ctrl lpc_link machine play)
