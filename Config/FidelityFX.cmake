set(FIDELITYFX_ROOT
        "${CMAKE_SOURCE_DIR}/KerberosEngine/ThirdParty/FidelityFX-SDK"
)

set(FIDELITYFX_BIN_ROOT
        "${CMAKE_SOURCE_DIR}/KerberosEngine/ThirdParty/FidelityFX-SDK/PrebuiltSignedDLL"
)

set(FIDELITYFX_INCLUDE_DIR
        "${FIDELITYFX_ROOT}/ffx-api/include"
)

set(FFX_API_BACKEND
        VK_X64
        CACHE STRING
        "FidelityFX API backend to build"
)

set(FFX_FSR2 ON CACHE BOOL "" FORCE)
set(FFX_FSR3 ON CACHE BOOL "" FORCE)
set(FFX_FSR3UPSCALER ON CACHE BOOL "" FORCE)
set(FFX_OF ON CACHE BOOL "" FORCE)
set(FFX_FI ON CACHE BOOL "" FORCE)
set(FFX_AUTO_COMPILE_SHADERS ON CACHE BOOL "" FORCE)
set(FFX_BUILD_AS_DLL OFF CACHE BOOL "" FORCE)

add_subdirectory(
        "${FIDELITYFX_ROOT}/ffx-api"
        "${CMAKE_BINARY_DIR}/FidelityFX/ffx-api"
        EXCLUDE_FROM_ALL
)

# The FidelityFX SDK's sdk/toolchain.cmake force-sets CMAKE_GENERATOR_PLATFORM
# (plus the VS platform variables) in the cache to select its x64 backend.
# Ninja has no concept of a generator platform, so leaving that cached value
# behind makes every later `cmake --build` fail with:
#   Generator Ninja does not support platform specification, but platform x64 was specified.
# The SDK only reads the value while its own subdirectories are being
# configured, so drop it again for single-config generators once that is done.
if(NOT CMAKE_GENERATOR MATCHES "Visual Studio")
    unset(CMAKE_GENERATOR_PLATFORM CACHE)
    unset(CMAKE_VS_PLATFORM_NAME CACHE)
    unset(CMAKE_VS_PLATFORM_TOOLSET_HOST_ARCHITECTURE CACHE)
endif()

# The SDK enables /W4 /WX whenever MSVC is detected, which clang-cl matches
# too. Clang diagnoses constructs MSVC accepts and emits extra warnings, so
# don't let third-party warnings fail a clang-cl build. Keep the warnings
# visible, just not fatal.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    foreach(_ffx_target IN ITEMS
            amd_fidelityfx_vk
            ffx_backend_vk_x64
            ffx_frameinterpolation_x64
            ffx_fsr2_x64
            ffx_fsr3_x64
            ffx_fsr3upscaler_x64
            ffx_opticalflow_x64)
        if(TARGET ${_ffx_target})
            target_compile_options(${_ffx_target} PRIVATE -Wno-error)
        endif()
    endforeach()
    unset(_ffx_target)
endif()

add_library(Kerberos::FidelityFX ALIAS amd_fidelityfx_vk)

target_include_directories(amd_fidelityfx_vk
        PUBLIC
        "${FIDELITYFX_INCLUDE_DIR}"
)

add_custom_target(KerberosFidelityFXRuntime ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:KerberosEngine>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:amd_fidelityfx_vk>"
        "$<TARGET_FILE_DIR:KerberosEngine>"
        DEPENDS amd_fidelityfx_vk
)
