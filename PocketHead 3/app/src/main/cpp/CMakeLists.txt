cmake_minimum_required(VERSION 3.22.1)
project(pockethead CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# NeuralAmpModelerCore is fetched next to the app by the build workflow (see README).
set(NAM_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/NeuralAmpModelerCore)
if(NOT EXISTS ${NAM_DIR}/Dependencies/eigen/Eigen)
  message(FATAL_ERROR "NeuralAmpModelerCore (with eigen) not found in third_party/. See README.")
endif()

find_package(oboe REQUIRED CONFIG)

# Compile NAM sources straight into the library: its model types register themselves
# with static initializers, which a static library would silently drop.
file(GLOB NAM_SOURCES ${NAM_DIR}/NAM/*.cpp ${NAM_DIR}/NAM/wavenet/*.cpp)

add_library(pockethead SHARED audio.cpp ${NAM_SOURCES})
target_include_directories(pockethead PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${NAM_DIR}
  ${NAM_DIR}/Dependencies/eigen ${NAM_DIR}/Dependencies/nlohmann)
target_compile_definitions(pockethead PRIVATE NAM_SAMPLE_FLOAT NAM_ENABLE_A2_FAST)
target_compile_options(pockethead PRIVATE -O3 -fexceptions -frtti)
target_link_libraries(pockethead oboe::oboe log)
target_link_options(pockethead PRIVATE -Wl,-z,max-page-size=16384)
