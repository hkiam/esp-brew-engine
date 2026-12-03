idf_component_register(SRCS "gf_g30.cpp" "grainfather-ble.cpp"
                    INCLUDE_DIRS "."
                    REQUIRES bt esp_timer)

# NimBLE-GATT-Tabellen nutzen Designated Initializer; nicht genannte Felder sind bewusst 0
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
