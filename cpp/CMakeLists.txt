cmake_minimum_required(VERSION 3.20)
project(ledger_cpp LANGUAGES CXX)

# Windows x64 only: the implementation uses Win32 memory-mapped files and Winsock.
if(NOT WIN32)
  message(FATAL_ERROR "ledger-cpp currently targets Windows x64 (Win32 mmap + Winsock).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(ledger ledger.cpp)

if(MSVC)
  target_compile_options(ledger PRIVATE /O2 /MT /GS- /utf-8 /W3)
  target_link_options(ledger PRIVATE /OPT:REF /OPT:ICF)
else()
  # MinGW / clang-cl
  target_compile_options(ledger PRIVATE -O2)
endif()

target_link_libraries(ledger PRIVATE ws2_32)
