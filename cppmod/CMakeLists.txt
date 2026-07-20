cmake_minimum_required(VERSION 3.22)
set(TARGET PalChatBridge)
project(${TARGET} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(${TARGET} SHARED
    src/main.cpp
)

target_include_directories(${TARGET} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

# UE4SS build defines (required by Unreal headers)
target_compile_definitions(${TARGET} PRIVATE
    UE_BUILD_SHIPPING=1
    UE_GAME
    PLATFORM_LINUX
    OSTYPE=Linux
    UBT_COMPILED_PLATFORM=Linux
)

# Suppress fmt/GCC template-body errors (same flag used by UE4SS build)
target_compile_options(${TARGET} PRIVATE -Wno-template-body -Wno-missing-braces)

# ---- UE4SS linking -------------------------------------------------------
# UE4SS_DIR:  Path to the ue4ss-linux source tree (with deps/ and build_linux/)
# UE4SS_BUILD_TYPE:  The CMAKE_BUILD_TYPE used when building UE4SS
#                    (e.g. RelWithDebInfo, Game__Dev__Linux64, Game__Shipping__Linux64)
# UE4SS_BUILD_DIR:   Override the build directory (defaults to ${UE4SS_DIR}/build_linux)
if(NOT DEFINED UE4SS_BUILD_TYPE)
    set(UE4SS_BUILD_TYPE "RelWithDebInfo" CACHE STRING "UE4SS build type (must match the CMAKE_BUILD_TYPE used to build UE4SS)")
endif()

if(DEFINED UE4SS_DIR)
    if(NOT DEFINED UE4SS_BUILD_DIR)
        set(UE4SS_BUILD_DIR "${UE4SS_DIR}/build_linux")
    endif()

    target_include_directories(${TARGET} PRIVATE
        "${UE4SS_DIR}/UE4SS/include"
        "${UE4SS_DIR}"
        "${UE4SS_DIR}/deps/first/Unreal/include"
        "${UE4SS_DIR}/deps/first/Unreal/include/Unreal"
        "${UE4SS_DIR}/deps/first/Unreal/include/Unreal/Core"
        "${UE4SS_DIR}/deps/first/Unreal/generated_include"
        "${UE4SS_BUILD_DIR}/_deps/fmt-src/include"
    )
    file(GLOB UE4SS_DEP_INCLUDES
        "${UE4SS_DIR}/deps/first/*/include"
    )
    target_include_directories(${TARGET} PRIVATE ${UE4SS_DEP_INCLUDES})

    target_link_directories(${TARGET} PRIVATE
        "${UE4SS_BUILD_DIR}/${UE4SS_BUILD_TYPE}/lib"
    )
    target_link_libraries(${TARGET} PRIVATE
        Unreal Helpers DynamicOutput File Input JSON LuaMadeSimple LuaRaw ParserBase IniParser fmt
    )
else()
    set(UE4SS_DEFAULT_DIR "/media/robin/sdc1/ue4ss-linux")
    if(EXISTS "${UE4SS_DEFAULT_DIR}")
        if(NOT DEFINED UE4SS_BUILD_DIR)
            set(UE4SS_BUILD_DIR "${UE4SS_DEFAULT_DIR}/build_linux")
        endif()

        target_include_directories(${TARGET} PRIVATE
            "${UE4SS_DEFAULT_DIR}/UE4SS/include"
            "${UE4SS_DEFAULT_DIR}"
            "${UE4SS_DEFAULT_DIR}/deps/first/Unreal/include"
            "${UE4SS_DEFAULT_DIR}/deps/first/Unreal/include/Unreal"
            "${UE4SS_DEFAULT_DIR}/deps/first/Unreal/include/Unreal/Core"
            "${UE4SS_DEFAULT_DIR}/deps/first/Unreal/generated_include"
            "${UE4SS_BUILD_DIR}/_deps/fmt-src/include"
        )
        file(GLOB UE4SS_DEP_INCLUDES
            "${UE4SS_DEFAULT_DIR}/deps/first/*/include"
        )
        target_include_directories(${TARGET} PRIVATE ${UE4SS_DEP_INCLUDES})

        target_link_directories(${TARGET} PRIVATE
            "${UE4SS_BUILD_DIR}/${UE4SS_BUILD_TYPE}/lib"
        )
        target_link_libraries(${TARGET} PRIVATE
            Unreal Helpers DynamicOutput File Input JSON LuaMadeSimple LuaRaw ParserBase IniParser fmt
        )
    else()
        message(WARNING "UE4SS_DIR not set and default path '${UE4SS_DEFAULT_DIR}' not found.")
        message(WARNING "Set -DUE4SS_DIR=/path/to/your/ue4ss-linux to fix this.")
    endif()
endif()

# On Linux, ensure the output is main.so
set_target_properties(${TARGET} PROPERTIES
    OUTPUT_NAME "main"
    PREFIX ""
    SUFFIX ".so"
)

# Install: copy to mod libs/ directory
install(TARGETS ${TARGET} DESTINATION "PalChatBridge/libs")
