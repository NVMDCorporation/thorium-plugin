# Builds for Rocky Linux 8. Get the compiler with tools/get_linux_compiler.sh.
set(ROCKY_TOOLS $ENV{ROCKY_TOOLS} CACHE PATH "Folder given to get_linux_compiler.sh")
set(CMAKE_C_COMPILER ${ROCKY_TOOLS}/bin/x86_64-conda-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER ${ROCKY_TOOLS}/bin/x86_64-conda-linux-gnu-g++)
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static-libstdc++ -static-libgcc")
