set(tls_dir "${CMAKE_BINARY_DIR}/tls")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(idf_python PYTHON)
    set(tls_script "${CMAKE_CURRENT_LIST_DIR}/generate_tls.py")
    execute_process(
        COMMAND "${idf_python}" "${tls_script}" "${tls_dir}"
        RESULT_VARIABLE tls_result
    )
    if(NOT tls_result EQUAL 0)
        message(FATAL_ERROR "Could not prepare the local HTTPS certificate and key")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${tls_script}" "${tls_dir}/cert.pem" "${tls_dir}/key.pem")
endif()

idf_component_register(SRCS "main.c" 
                       INCLUDE_DIRS "." 
                       REQUIRES esp_wifi esp_phy driver nvs_flash spiffs esp_https_server esp_timer esp_netif esp_event esp_adc
                       EMBED_TXTFILES "${tls_dir}/cert.pem" "${tls_dir}/key.pem")
