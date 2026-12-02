# Linux (S1-22): compiles the locales the component tests read (de_DE.UTF-8 for TL-LEX-055 and C.UTF-8) into
# LOCALE_ROOT, for LOCPATH. Usage: cmake -DLOCALEDEF=<localedef> -DLOCALE_ROOT=<folder> -P LinuxLocaleSetup.cmake
file(MAKE_DIRECTORY "${LOCALE_ROOT}")
foreach(_locale IN ITEMS "de_DE" "C")
    if(EXISTS "${LOCALE_ROOT}/${_locale}.UTF-8/LC_NUMERIC")
        continue()
    endif()
    execute_process(
        COMMAND "${LOCALEDEF}" -i "${_locale}" -f UTF-8 "${LOCALE_ROOT}/${_locale}.UTF-8"
        RESULT_VARIABLE _result
        OUTPUT_VARIABLE _output
        ERROR_VARIABLE _output)
    # localedef returns 1 for warnings with a usable result; the locale exists when LC_NUMERIC was written.
    if(NOT EXISTS "${LOCALE_ROOT}/${_locale}.UTF-8/LC_NUMERIC")
        message(FATAL_ERROR "localedef could not compile ${_locale}.UTF-8 (${_result}): ${_output}")
    endif()
endforeach()
