idf_component_register(SRCS "wifi-connect.cpp"
                    INCLUDE_DIRS "."
                    REQUIRES settings-manager nvs_flash esp_wifi)

# JSON_ASSERT wirft (statt abort); in noexcept-Kontexten der Bibliothek bleibt es beim Abbruch wie zuvor
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-terminate)
