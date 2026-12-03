idf_component_register(SRCS "probe.c" INCLUDE_DIRS "." REQUIRES microlink nvs_flash esp_wifi)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=nvs_open")
