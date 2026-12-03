idf_component_register(SRCS "brew-engine.cpp"
                    INCLUDE_DIRS "."
                    REQUIRES driver nvs_flash esp_http_server esp_timer onewire_bus mqtt settings-manager app_update esp_lcd
                    EMBED_FILES "index.html.gz" "manifest.json" "logo.svg.gz")

# JSON_ASSERT wirft (statt abort); in noexcept-Kontexten der Bibliothek bleibt es beim Abbruch wie zuvor
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-terminate)
