cmake_minimum_required(VERSION 3.18)

# ---- The product name. Change it here and nowhere else. ----
set(PRODUCT_NAME "Thorium")
set(PRODUCT_ID "com.nvmdcorporation.thorium")
set(PRODUCT_MAKER "NVMD Corporation")
# Never change PRODUCT_ID after release: saved projects refer to it.

project(lensplugin VERSION 0.2.16 LANGUAGES C CXX)
if(APPLE)
  enable_language(OBJCXX)
  if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0)
  endif()
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
find_package(Threads REQUIRED)

set(NVCC "" CACHE FILEPATH "CUDA compiler, see tools/get_cuda_compiler.sh. Empty builds without CUDA.")
set(CUDA_INCLUDE "" CACHE PATH "Folder with cuda_runtime.h, if nvcc does not find it")
set(ORT_DIR "" CACHE PATH "ONNX Runtime folder (include/ and the library), see tools/get_depth.sh")
set(OPENCL_HEADERS "/usr/include" CACHE PATH "Folder holding CL/cl.h, needed when building for another system")
set(DEPTH_FILE "" CACHE FILEPATH "Depth map file to put in the bundle")
set(AE_SDK "" CACHE PATH "After Effects SDK folder. With PREMIERE_SDK, also builds the Premiere plugin")
set(PREMIERE_SDK "" CACHE PATH "Premiere Pro C++ SDK folder")

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})
set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)

add_custom_command(OUTPUT ${GEN}/kernel_source.cpp
  COMMAND ${CMAKE_COMMAND} -DOUT=${GEN}/kernel_source.cpp -DVAR=kKernelSource "-DIN=${SRC}/shared.h|${SRC}/kernels.cl" -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed.cmake
  DEPENDS ${SRC}/shared.h ${SRC}/kernels.cl tools/embed.cmake VERBATIM)
add_custom_command(OUTPUT ${GEN}/lenses.txt ${GEN}/lens_data.cpp
  COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/data/lenses.txt -DOUT=${GEN}/lenses.txt -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/strip_refs.cmake
  COMMAND ${CMAKE_COMMAND} -DOUT=${GEN}/lens_data.cpp -DVAR=kLensData -DIN=${GEN}/lenses.txt -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed.cmake
  DEPENDS data/lenses.txt tools/embed.cmake tools/strip_refs.cmake VERBATIM)

add_custom_command(OUTPUT ${GEN}/filters.txt ${GEN}/filter_data.cpp
  COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/data/filters.txt -DOUT=${GEN}/filters.txt -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/strip_refs.cmake
  COMMAND ${CMAKE_COMMAND} -DOUT=${GEN}/filter_data.cpp -DVAR=kFilterData -DIN=${GEN}/filters.txt -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed.cmake
  DEPENDS data/filters.txt tools/embed.cmake tools/strip_refs.cmake VERBATIM)

add_custom_command(OUTPUT ${GEN}/optics.txt ${GEN}/optics_data.cpp
  COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/data/optics.txt -DOUT=${GEN}/optics.txt -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/strip_refs.cmake
  COMMAND ${CMAKE_COMMAND} -DOUT=${GEN}/optics_data.cpp -DVAR=kOpticsData -DIN=${GEN}/optics.txt -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed.cmake
  DEPENDS data/optics.txt tools/embed.cmake tools/strip_refs.cmake VERBATIM)

add_library(engine STATIC
  src/engine.cpp src/track.cpp src/lensdb.cpp src/lensmenu.cpp src/filterart.cpp src/depth.cpp src/backend_cpu.cpp src/backend_opencl.cpp src/backend_cuda.cpp
  ${GEN}/kernel_source.cpp ${GEN}/lens_data.cpp ${GEN}/optics_data.cpp ${GEN}/filter_data.cpp)
target_include_directories(engine PUBLIC src)
if(NOT APPLE)
  # only the CL folder: the rest of /usr/include belongs to this machine
  file(COPY ${OPENCL_HEADERS}/CL DESTINATION ${GEN}/opencl)
  target_include_directories(engine PUBLIC ${GEN}/opencl)
endif()
target_link_libraries(engine PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(APPLE)
  target_sources(engine PRIVATE src/backend_metal.mm)
  set_source_files_properties(src/backend_metal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(engine PUBLIC "-framework Metal" "-framework Foundation")
else()
  target_sources(engine PRIVATE src/backend_metal_stub.cpp)
endif()
if(MSVC)
  target_compile_options(engine PRIVATE /W3)
else()
  target_compile_options(engine PRIVATE -Wall -Wextra -Wno-unused-parameter)
  set_source_files_properties(src/backend_cpu.cpp PROPERTIES COMPILE_OPTIONS "-O3")
endif()

if(NVCC AND NOT APPLE)
  if(CUDA_INCLUDE)
    set(cuda_inc -I${CUDA_INCLUDE})
  endif()
  add_custom_command(OUTPUT ${GEN}/kernels.ptx ${GEN}/kernels_ptx.cpp
    COMMAND ${NVCC} -ptx -arch=compute_52 -O3 -Wno-deprecated-gpu-targets -I${SRC} ${cuda_inc} ${SRC}/kernels.cu -o ${GEN}/kernels.ptx
    COMMAND ${CMAKE_COMMAND} -DOUT=${GEN}/kernels_ptx.cpp -DVAR=kCudaPtx -DIN=${GEN}/kernels.ptx -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed.cmake
    DEPENDS ${SRC}/kernels.cu ${SRC}/kernels.cl ${SRC}/shared.h tools/embed.cmake VERBATIM)
  target_sources(engine PRIVATE ${GEN}/kernels_ptx.cpp)
  target_compile_definitions(engine PRIVATE HAVE_CUDA_PTX)
endif()
if(ORT_DIR)
  target_include_directories(engine PRIVATE ${ORT_DIR}/include)
  target_compile_definitions(engine PRIVATE HAVE_ORT)
endif()

# ---- The plugin ----
set(OFX third_party/openfx)
file(GLOB OFX_SUPPORT ${OFX}/support_src/*.cpp)
add_library(plugin MODULE src/plugin.cpp src/log.cpp ${OFX_SUPPORT})
target_include_directories(plugin SYSTEM PRIVATE ${OFX}/include ${OFX}/support_include)
target_link_libraries(plugin PRIVATE engine)
target_compile_definitions(plugin PRIVATE PRODUCT_NAME="${PRODUCT_NAME}" PRODUCT_ID="${PRODUCT_ID}" PRODUCT_MAKER="${PRODUCT_MAKER}"
  VERSION_MAJOR=${PROJECT_VERSION_MAJOR} VERSION_MINOR=${PROJECT_VERSION_MINOR})
if(NVCC AND NOT APPLE)
  target_compile_definitions(plugin PRIVATE PLUGIN_CUDA)
endif()
set(BUNDLE ${CMAKE_CURRENT_BINARY_DIR}/${PRODUCT_NAME}.ofx.bundle/Contents)
if(APPLE)
  set(ARCH_DIR MacOS)
elseif(WIN32)
  set(ARCH_DIR Win64)
else()
  set(ARCH_DIR Linux-x86-64)
  # keep our symbols, and libstdc++, away from the host's
  target_link_options(plugin PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL
    -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map)
endif()
set_target_properties(plugin PROPERTIES PREFIX "" SUFFIX ".ofx" OUTPUT_NAME "${PRODUCT_NAME}"
  LIBRARY_OUTPUT_DIRECTORY ${BUNDLE}/${ARCH_DIR})
configure_file(src/Info.plist.in ${BUNDLE}/Info.plist @ONLY)
add_custom_command(TARGET plugin POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory ${BUNDLE}/Resources
  COMMAND ${CMAKE_COMMAND} -E copy ${GEN}/lenses.txt ${BUNDLE}/Resources/lenses.txt
  COMMAND ${CMAKE_COMMAND} -E copy ${GEN}/filters.txt ${BUNDLE}/Resources/filters.txt
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/packaging/art/plugin.png ${BUNDLE}/Resources/${PRODUCT_ID}.png
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY.txt ${BUNDLE}/Resources/THIRD_PARTY.txt)
if(ORT_DIR)
  file(GLOB ORT_LIBS ${ORT_DIR}/lib/*)
  add_custom_command(TARGET plugin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${ORT_LIBS} ${BUNDLE}/Resources/)
endif()
if(DEPTH_FILE)
  add_custom_command(TARGET plugin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${DEPTH_FILE} ${BUNDLE}/Resources/depth.onnx)
endif()

# ---- Tests ----
enable_testing()
if(APPLE)
  add_library(gpuhost STATIC tests/gpuhost.mm)
  set_source_files_properties(tests/gpuhost.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(gpuhost PUBLIC engine)
else()
  add_library(gpuhost INTERFACE)
  target_link_libraries(gpuhost INTERFACE engine)
endif()
add_executable(render tests/render.cpp)
target_link_libraries(render PRIVATE gpuhost)
add_executable(bench tests/bench.cpp)
target_link_libraries(bench PRIVATE gpuhost)
add_executable(engine_tests tests/engine_tests.cpp)
target_link_libraries(engine_tests PRIVATE gpuhost)
add_executable(track_tests tests/track_tests.cpp)
target_link_libraries(track_tests PRIVATE engine)
add_test(NAME track COMMAND track_tests)
add_test(NAME engine COMMAND engine_tests ${CMAKE_CURRENT_SOURCE_DIR}/data/lenses.txt ${CMAKE_CURRENT_SOURCE_DIR}/data/filters.txt)
add_executable(host_tests tests/host_tests.cpp)
target_include_directories(host_tests SYSTEM PRIVATE ${OFX}/include)
target_link_libraries(host_tests PRIVATE premiere_panel gpuhost)
add_test(NAME host COMMAND host_tests $<TARGET_FILE:plugin>)
if(UNIX AND NOT APPLE AND ORT_DIR)
  add_executable(crowded_host tests/crowded_host.cpp)
  target_include_directories(crowded_host SYSTEM PRIVATE ${OFX}/include)
  target_link_libraries(crowded_host PRIVATE gpuhost)
  target_link_options(crowded_host PRIVATE -no-pie -rdynamic -static-libstdc++ -static-libgcc
    -Wl,--allow-multiple-definition,--whole-archive,-l:libstdc++.a,--no-whole-archive)
  add_test(NAME crowded_host COMMAND crowded_host $<TARGET_FILE:plugin>)
endif()
add_subdirectory(premiere)
include(photo/photo.cmake)
