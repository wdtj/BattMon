# Let the matching IDF component select its own sources and private headers
# using the Arduino SDK's feature set. PlatformIO handles compilation.
file(STRINGS "${SDK}/sdkconfig" settings REGEX "^CONFIG_")
foreach(line IN LISTS settings)
    if(line MATCHES "^([^=]+)=(.*)$")
        set(${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
endforeach()
macro(idf_component_register)
    file(WRITE "${OUT}/sources.txt" "${srcs}")
    file(WRITE "${OUT}/includes.txt" "${include_dirs};${priv_include_dirs}")
    return()
endmacro()
include("${BT}/CMakeLists.txt")
