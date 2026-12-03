idf_component_register(SRCS "main.cpp"
                        INCLUDE_DIRS "."
                        REQUIRES settings-manager wifi-connect brew-engine grainfather-ble)
# nlohmann_json (über brew-engine.h/wifi-connect.h eingebunden), siehe brew-engine/CMakeLists.txt
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-terminate)
