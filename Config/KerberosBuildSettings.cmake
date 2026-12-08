include_guard(GLOBAL)

add_library(KerberosBuildSettings INTERFACE)

target_compile_features(KerberosBuildSettings INTERFACE cxx_std_23)

target_compile_options(KerberosBuildSettings INTERFACE
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
    $<$<CXX_COMPILER_ID:MSVC>:/WX>
    $<$<CXX_COMPILER_ID:MSVC>:/MP>
    $<$<CXX_COMPILER_ID:MSVC>:/permissive->

    $<$<CXX_COMPILER_ID:MSVC>:/w15038> # C5038: member initialization order
    $<$<CXX_COMPILER_ID:MSVC>:/w14265> # C4265: missing virtual destructor
    $<$<CXX_COMPILER_ID:MSVC>:/w14266> # C4266: hidden virtual functions
    $<$<CXX_COMPILER_ID:MSVC>:/w14062> # C4062: unhandled enum in switch
#    $<$<CXX_COMPILER_ID:MSVC>:/w14625> # C4625: copy ctor was implicitly defined as deleted
#    $<$<CXX_COMPILER_ID:MSVC>:/w14626> # C4626: assignment operator was implicitly defined as deleted
    $<$<CXX_COMPILER_ID:MSVC>:/w15266> # C5266: 'const' qualifier on return type has no effect

    $<$<CXX_COMPILER_ID:MSVC>:/wd4068> # C4068: unknown pragma

    $<$<CXX_COMPILER_ID:MSVC>:/wd4996> # C4996: deprecated warning

    $<$<CXX_COMPILER_ID:GNU>:-Wall>
    $<$<CXX_COMPILER_ID:GNU>:-Wextra>
    $<$<CXX_COMPILER_ID:GNU>:-Werror>
    $<$<CXX_COMPILER_ID:GNU>:-Wpedantic>

    # clang-cl parses a bare -Wall as MSVC /Wall, which means -Weverything.
    # Forward it to clang explicitly so it means the normal warning group.
    $<$<AND:$<CXX_COMPILER_ID:Clang>,$<STREQUAL:$<CXX_COMPILER_FRONTEND_VARIANT>,MSVC>>:-clang:-Wall>
    $<$<AND:$<CXX_COMPILER_ID:Clang>,$<STREQUAL:$<CXX_COMPILER_FRONTEND_VARIANT>,GNU>>:-Wall>
    $<$<CXX_COMPILER_ID:Clang>:-Wextra>
    $<$<CXX_COMPILER_ID:Clang>:-Wpedantic>
    $<$<CXX_COMPILER_ID:Clang>:-Werror>
    # CMake passes -TP for C++ module compiles too; clang-cl reports it as
    # unused when the module flag already selects the language. This is a
    # driver warning, so it must be a regular option rather than -clang:.
    $<$<CXX_COMPILER_ID:Clang>:-Wno-unused-command-line-argument>
)

# Some third-party headers (VMA, yaml-cpp, spdlog) are reached through
# non-system include paths. Suppress the compiler-extension warnings they
# trigger instead of failing the whole build on them.
#
# clang-cl forwards -clang: arguments to clang after the regular options, so
# these must use the same prefix to stay ordered after -clang:-Wall; otherwise
# -Wall re-enables the warning. -Wno-unused-command-line-argument also covers
# the -TP CMake passes for C++ module compiles.
set(_kbr_clang_suppressions
    -Wno-ignored-attributes
    -Wno-nullability-extension
    -Wno-nullability-completeness
    -Wno-language-extension-token
    -Wno-missing-field-initializers
    -Wno-microsoft-enum-value
    -Wno-unneeded-internal-declaration
    -Wno-int-in-bool-context
)
foreach(_flag IN LISTS _kbr_clang_suppressions)
    target_compile_options(KerberosBuildSettings INTERFACE
        $<$<AND:$<CXX_COMPILER_ID:Clang>,$<STREQUAL:$<CXX_COMPILER_FRONTEND_VARIANT>,MSVC>>:-clang:${_flag}>
        $<$<AND:$<CXX_COMPILER_ID:Clang>,$<STREQUAL:$<CXX_COMPILER_FRONTEND_VARIANT>,GNU>>:${_flag}>
    )
endforeach()
unset(_flag)
unset(_kbr_clang_suppressions)

target_compile_definitions(KerberosBuildSettings INTERFACE
    # Keep MSVC's debug preprocessor environment identical for module producers
    # and consumers. Some third-party CMake code adds _DEBUG to engine flags.
    $<$<AND:$<CONFIG:Debug>,$<CXX_COMPILER_ID:MSVC>>:_DEBUG>
    $<$<CONFIG:Debug>:KBR_DEBUG>
    $<$<CONFIG:Release>:KBR_RELEASE>
    $<$<CONFIG:RelWithDebInfo>:KBR_RELEASE>
    $<$<CONFIG:Dist>:KBR_DIST>
)

if(MSVC)
    add_compile_options(/FC)
    add_compile_options(/EHsc)
endif()

if(KBR_ENABLE_ASAN)
    target_compile_options(KerberosBuildSettings INTERFACE
        $<$<CXX_COMPILER_ID:MSVC>:/fsanitize=address>
        $<$<OR:$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:GNU>>:-fsanitize=address>
        $<$<OR:$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:GNU>>:-fno-omit-frame-pointer>
    )
    target_link_options(KerberosBuildSettings INTERFACE
        $<$<CXX_COMPILER_ID:MSVC>:/fsanitize=address>
        $<$<OR:$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:GNU>>:-fsanitize=address>
        $<$<OR:$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:GNU>>:-fno-omit-frame-pointer>
    )
endif()

if(KBR_ENABLE_FUZZING)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_compile_options(KerberosBuildSettings INTERFACE -fsanitize=fuzzer-no-link)
        target_link_options(KerberosBuildSettings INTERFACE -fsanitize=fuzzer-no-link)
    else()
        message(WARNING "KBR_ENABLE_FUZZING is ON, but fuzzing instrumentation is only supported with Clang.")
    endif()
endif()
