cmake_minimum_required(VERSION 3.16)

option(WASM "WASM codegen" OFF)

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Choose Debug or Release" FORCE)
endif()

project(cyth)

if (NOT MSVC)
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_link_options(-fsanitize=address -fsanitize=undefined)
    endif()
endif()

if (EMSCRIPTEN)
    add_link_options(--closure 1 -sFILESYSTEM=0 -sALLOW_MEMORY_GROWTH=1 -sALLOW_TABLE_GROWTH=1
                     -sEXPORTED_RUNTIME_METHODS=addFunction,UTF8ToString,HEAPU8 -sSTACK_SIZE=524288
                     "-sEXPORTED_FUNCTIONS=_free,_memory_alloc,_cyth_wasm_init,_cyth_wasm_load_function, \
                                            _cyth_wasm_compile,_cyth_wasm_set_error_callback,_cyth_wasm_set_result_callback, \
                                            _cyth_wasm_set_link_callback,_cyth_wasm_set_import_callback,_cyth_wasm_load_string, \
                                            _cyth_wasm_set_entry_point_name,_cyth_wasm_load_function_with_name,_cyth_wasm_set_export_functions"
                     )

    add_custom_target(test
        COMMAND node test/_test_wasm_web.js
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        DEPENDS cyth
    )

    add_custom_target(bundle
        COMMAND npm run build
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/src/editor
        DEPENDS cyth
    )

    add_custom_target(serve
        COMMAND npm run serve
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/src/editor
        DEPENDS cyth
    )

    add_custom_target(package
        COMMAND npx @vscode/vsce@3.9.2 package --allow-missing-repository 
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/src/extension
        DEPENDS cyth
    )
else()
    if (NOT MSVC)
        add_link_options(-pthread)
    endif()

    add_custom_target(test
        COMMAND node test/_test.js $<TARGET_FILE:cyth>
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        DEPENDS cyth
    )

    if (WASM)
        add_custom_target(testwasm
            COMMAND node test/_test_wasm.js $<TARGET_FILE:cyth>
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            DEPENDS cyth
        )
    endif()
endif()

set(SOURCES
    src/array.h src/checker.c src/checker.h src/expression.h src/lexer.c
    src/lexer.h src/main.h src/map.c src/map.h src/memory.c src/memory.h
    src/parser.c src/parser.h src/statement.h
)

if (WASM OR EMSCRIPTEN)
    add_subdirectory(third_party/binaryen)
    list(APPEND SOURCES src/codegen.c)
endif()

if (NOT EMSCRIPTEN)
    add_subdirectory(third_party/mir)
    add_subdirectory(third_party/bdwgc)
    list(APPEND SOURCES src/jit.c)
endif()

if (NOT EMSCRIPTEN)
    add_executable(cyth src/main.c ${SOURCES})
else()
    add_executable(cyth ${SOURCES})
endif()

if (NOT MSVC)
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_compile_options(cyth PRIVATE -fsanitize=address -fsanitize=undefined -D_DEBUG)
    elseif (EMSCRIPTEN)
        target_compile_options(cyth PRIVATE -flto)
    endif()
endif()

if (NOT EMSCRIPTEN)
    add_library(libcyth STATIC ${SOURCES})
    target_include_directories(libcyth PUBLIC src/include/)
    set_property(TARGET libcyth PROPERTY OUTPUT_NAME cyth)

    if (NOT MSVC)
        install(TARGETS cyth DESTINATION bin)
        install(TARGETS libcyth DESTINATION lib)
        install(DIRECTORY src/include/ DESTINATION include)
    endif()
endif()

if (NOT MSVC)
    target_compile_options(cyth PRIVATE -Wall -Wextra -pedantic -fsigned-char)
endif()

if (EMSCRIPTEN)
    add_custom_command(TARGET cyth POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
                $<TARGET_FILE_DIR:cyth>/cyth.js
                ${CMAKE_SOURCE_DIR}/src/editor/cyth.js
        COMMAND ${CMAKE_COMMAND} -E copy
                $<TARGET_FILE_DIR:cyth>/cyth.wasm
                ${CMAKE_SOURCE_DIR}/src/editor/cyth.wasm

        COMMAND ${CMAKE_COMMAND} -E copy
                $<TARGET_FILE_DIR:cyth>/cyth.js
                ${CMAKE_SOURCE_DIR}/src/extension/cyth.js
        COMMAND ${CMAKE_COMMAND} -E copy
                $<TARGET_FILE_DIR:cyth>/cyth.wasm
                ${CMAKE_SOURCE_DIR}/src/extension/cyth.wasm
    )
endif()

if (WASM OR EMSCRIPTEN)
    target_compile_definitions(cyth PRIVATE WASM=1)
    target_link_libraries(cyth PRIVATE binaryen)

    if (NOT EMSCRIPTEN)
        target_compile_definitions(libcyth PRIVATE WASM=1)
        target_link_libraries(libcyth PRIVATE binaryen)
        target_sources(libcyth PRIVATE $<TARGET_OBJECTS:binaryen>)
    endif()
endif()

if (NOT EMSCRIPTEN)
    target_link_libraries(cyth PRIVATE mir)
    target_link_libraries(cyth PRIVATE bdwgc)

    target_link_libraries(libcyth PRIVATE mir)
    target_link_libraries(libcyth PRIVATE bdwgc)
endif()
