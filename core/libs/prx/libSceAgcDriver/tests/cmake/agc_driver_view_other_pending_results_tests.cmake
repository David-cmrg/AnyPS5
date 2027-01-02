if(BUILD_TESTING AND TARGET agc_driver_view_other_pending_results_tests)
    add_test(NAME agc_driver_view_other_pending_results_watched COMMAND agc_driver_view_other_pending_results_tests watched)
    set_tests_properties(agc_driver_view_other_pending_results_watched PROPERTIES
        ENVIRONMENT "ANYPS5_NO_SHADER_CACHE=1" SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    if(WIN32)
        set_tests_properties(agc_driver_view_other_pending_results_watched PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
    endif()
endif()
