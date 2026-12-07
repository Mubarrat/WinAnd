cmake_minimum_required(VERSION 3.24)

function(winand_execute_with_dll_init_retry description working_directory)
    set(command ${ARGN})
    if(NOT command)
        message(FATAL_ERROR "${description}: no command was provided")
    endif()

    foreach(attempt RANGE 1 3)
        execute_process(
            COMMAND ${command}
            WORKING_DIRECTORY "${working_directory}"
            RESULT_VARIABLE result
            OUTPUT_VARIABLE standard_output
            ERROR_VARIABLE standard_error)
        if(result STREQUAL "0")
            return()
        endif()

        if("${result}" MATCHES "(0[xX][cC]0000142|-1073741502|3221225794)" AND attempt LESS 3)
            message(WARNING
                "${description}: Windows DLL initialization failed (0xc0000142); retrying (${attempt}/3)")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 1)
            continue()
        endif()

        message(FATAL_ERROR
            "${description} failed after ${attempt} attempt(s) with '${result}'.\n"
            "stdout:\n${standard_output}\nstderr:\n${standard_error}")
    endforeach()
endfunction()
