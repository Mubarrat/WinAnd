execute_process(
    COMMAND "${WORKER}" --run-elf "${SYSTEM_ROOT}" "${FIXTURE}" 2
        /system/bin/guest-process-fixture x 1 WINAND_TEST=1
    RESULT_VARIABLE status
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 20)
if(NOT "${status}" STREQUAL "73")
    message(FATAL_ERROR "Guest ELF worker returned ${status}; stdout=${stdout}; stderr=${stderr}")
endif()
