# The Premiere version. The controls and their tests build anywhere; the plugin
# itself needs Adobe's two SDKs, which may not be put in this repository.
add_library(premiere_panel STATIC controls.cpp frame.cpp ../src/log.cpp)
target_compile_definitions(premiere_panel PRIVATE PRODUCT_NAME="${PRODUCT_NAME}")
target_include_directories(premiere_panel PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(premiere_panel PUBLIC engine)
add_executable(premiere_tests ../tests/premiere_tests.cpp)
target_include_directories(premiere_tests PRIVATE ../tests)
target_link_libraries(premiere_tests PRIVATE premiere_panel gpuhost)
add_test(NAME premiere COMMAND premiere_tests)
add_executable(no_depth_tests ../tests/no_depth_tests.cpp)      # brings its own, failing, depth map
target_include_directories(no_depth_tests PRIVATE ../tests)
target_link_libraries(no_depth_tests PRIVATE premiere_panel)
add_test(NAME no_depth COMMAND no_depth_tests)
if(NOT MSVC)
  target_compile_options(premiere_panel PRIVATE -Wall -Wextra)
endif()

if(NOT AE_SDK OR NOT PREMIERE_SDK OR NOT (WIN32 OR APPLE))
  return()
endif()
find_path(AE_HEADERS AE_Effect.h PATHS ${AE_SDK} ${AE_SDK}/Examples/Headers NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_path(PREMIERE_HEADERS PrSDKGPUFilter.h PATHS ${PREMIERE_SDK} ${PREMIERE_SDK}/Examples/Headers NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)

# The two kits have different files with the same names, so each half gets its own order.
add_library(premiere_effect OBJECT effect.cpp)
target_include_directories(premiere_effect SYSTEM PRIVATE ${AE_HEADERS} ${AE_HEADERS}/SP ${PREMIERE_HEADERS})
add_library(premiere_gpu OBJECT gpu.cpp)
target_include_directories(premiere_gpu SYSTEM PRIVATE ${PREMIERE_HEADERS})
foreach(half premiere_effect premiere_gpu)
  target_link_libraries(${half} PRIVATE premiere_panel)
  target_compile_definitions(${half} PRIVATE PRODUCT_NAME="${PRODUCT_NAME}" PRODUCT_ID="${PRODUCT_ID}" PRODUCT_MAKER="${PRODUCT_MAKER}"
    VERSION_MAJOR=${PROJECT_VERSION_MAJOR} VERSION_MINOR=${PROJECT_VERSION_MINOR})
  if(WIN32)
    target_compile_definitions(${half} PRIVATE _WINDOWS WIN32)
  endif()
  if(NOT MSVC)
    target_compile_options(${half} PRIVATE -Wall -Wextra)
  endif()
endforeach()

# The PiPL describes the effect to Premiere before it runs any of it. effect.cpp
# checks that these numbers are the ones it answers with.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(PIPL_API_MAJOR 13)
set(PIPL_API_MINOR 29)
set(PIPL_FLAGS 0x4008002)
set(PIPL_FLAGS2 0x8)
math(EXPR PIPL_VERSION "(${PROJECT_VERSION_MAJOR} << 19) | (${PROJECT_VERSION_MINOR} << 15) | (3 << 9) | 1")
target_compile_definitions(premiere_effect PRIVATE PIPL_API_MAJOR=${PIPL_API_MAJOR} PIPL_API_MINOR=${PIPL_API_MINOR}
  PIPL_FLAGS=${PIPL_FLAGS} PIPL_FLAGS2=${PIPL_FLAGS2} PIPL_VERSION=${PIPL_VERSION})
set(PIPL_WORDS ${PRODUCT_NAME} ${PRODUCT_MAKER} ${PRODUCT_ID} EffectMain
  ${PIPL_API_MAJOR}.${PIPL_API_MINOR} ${PIPL_VERSION} ${PIPL_FLAGS} ${PIPL_FLAGS2})
set(PIPL_MAKER ${CMAKE_CURRENT_SOURCE_DIR}/pipl.py)

add_library(premiere_plugin MODULE $<TARGET_OBJECTS:premiere_effect> $<TARGET_OBJECTS:premiere_gpu>)
target_link_libraries(premiere_plugin PRIVATE premiere_panel)
if(APPLE)
  set(HOME_DIR ${CMAKE_BINARY_DIR}/premiere/${PRODUCT_NAME}.plugin/Contents)
  set(BINARY_DIR ${HOME_DIR}/MacOS)
  set(SUFFIX "")
  configure_file(Info.plist.in ${HOME_DIR}/Info.plist @ONLY)
  file(WRITE ${HOME_DIR}/PkgInfo "eFKTFXTC")
  target_link_options(premiere_plugin PRIVATE
    -Wl,-exported_symbol,_EffectMain -Wl,-exported_symbol,_PluginDataEntryFunction2 -Wl,-exported_symbol,_xGPUFilterEntry)
else()
  set(HOME_DIR ${CMAKE_BINARY_DIR}/premiere/${PRODUCT_NAME})
  set(BINARY_DIR ${HOME_DIR})
  set(SUFFIX ".aex")
endif()
set_target_properties(premiere_plugin PROPERTIES PREFIX "" SUFFIX "${SUFFIX}" OUTPUT_NAME "${PRODUCT_NAME}"
  LIBRARY_OUTPUT_DIRECTORY ${BINARY_DIR})
set(files ${GEN}/lenses.txt ${GEN}/filters.txt ${CMAKE_SOURCE_DIR}/THIRD_PARTY.txt)
if(ORT_DIR)
  file(GLOB ort ${ORT_DIR}/lib/*)
  list(APPEND files ${ort})
endif()
if(APPLE)
  add_custom_command(TARGET premiere_plugin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${HOME_DIR}/Resources
    COMMAND Python3::Interpreter ${PIPL_MAKER} mac ${HOME_DIR}/Resources/${PRODUCT_NAME}.rsrc ${PIPL_WORDS} VERBATIM)
else()
  enable_language(RC)
  add_custom_command(OUTPUT pipl.rc DEPENDS ${PIPL_MAKER} VERBATIM
    COMMAND Python3::Interpreter ${PIPL_MAKER} windows pipl.rc ${PIPL_WORDS})
  target_sources(premiere_plugin PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/pipl.rc)
endif()
add_custom_command(TARGET premiere_plugin POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory ${HOME_DIR}/Resources
  COMMAND ${CMAKE_COMMAND} -E copy ${files} ${HOME_DIR}/Resources/)
if(DEPTH_FILE)
  add_custom_command(TARGET premiere_plugin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${DEPTH_FILE} ${HOME_DIR}/Resources/depth.onnx)
endif()

if(NOT MSVC)
  # Adobe names its plugin kinds with four letters in quotes
  set_source_files_properties(effect.cpp ../tests/premiere_host_effect.cpp PROPERTIES COMPILE_OPTIONS -Wno-multichar)
endif()

# Stands in for Premiere and drives the finished plugin.
add_library(fake_effect OBJECT ../tests/premiere_host_effect.cpp)
target_include_directories(fake_effect SYSTEM PRIVATE ${AE_HEADERS} ${AE_HEADERS}/SP ${PREMIERE_HEADERS})
add_library(fake_gpu OBJECT ../tests/premiere_host_gpu.cpp)
target_include_directories(fake_gpu SYSTEM PRIVATE ${PREMIERE_HEADERS})
foreach(half fake_effect fake_gpu)
  target_include_directories(${half} PRIVATE ../tests)
  target_link_libraries(${half} PRIVATE premiere_panel gpuhost)
  target_compile_definitions(${half} PRIVATE PRODUCT_ID="${PRODUCT_ID}" $<$<BOOL:${WIN32}>:_WINDOWS> $<$<BOOL:${WIN32}>:WIN32>)
endforeach()
add_executable(premiere_host_tests $<TARGET_OBJECTS:fake_effect> $<TARGET_OBJECTS:fake_gpu>)
target_link_libraries(premiere_host_tests PRIVATE premiere_panel gpuhost)
