add_executable(orchid-loader-audit EXCLUDE_FROM_ALL ${CMAKE_SOURCE_DIR}/tools/loader-audit.cpp)
target_link_libraries(orchid-loader-audit PRIVATE core frontend_common video_core nlohmann_json::nlohmann_json OpenSSL::Crypto)
if (NOT MSVC)
    target_compile_options(orchid-loader-audit PRIVATE -Wno-conversion -Wno-unused-variable
        -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers)
endif()
