cmake_minimum_required(VERSION 3.10)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "Vita toolchain")
endif()

project(scebt_probe C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Keep the established internal target and exported stub ABI, but publish the
# kernel plugin under the controller product name.
set(RELEASE_BASENAME vita_ns_controller)

add_executable(${PROJECT_NAME}
  trace.c
  kernel/diagnostic_trace.c
  protocol/procon.c
  protocol/ds4.c
  storage/bond_record.c
  storage/bond_state.c
)
target_include_directories(${PROJECT_NAME} PRIVATE
  kernel
  protocol
  storage
)
target_compile_definitions(${PROJECT_NAME} PRIVATE __VITA_KERNEL__)

# -DVITA_NS_DS4=ON: present the Vita as a Sony DualShock 4 instead of a
# Switch Pro Controller (same plugin file name, same user API).
option(VITA_NS_DS4 "Emulate a DualShock 4 (Bluetooth) instead of a Pro Controller" OFF)
if(VITA_NS_DS4)
  target_compile_definitions(${PROJECT_NAME} PRIVATE VITA_NS_DS4)
  message(STATUS "vita-ns-controller: DualShock 4 mode")
endif()

# -DVITA_NS_KERNEL_INPUT=ON: 125 Hz kernel polling of the buttons, sticks and
# rear touchpad, so the Vita works as a controller without an app in front.
option(VITA_NS_KERNEL_INPUT "Read the controls in the kernel at 125 Hz" OFF)
if(VITA_NS_KERNEL_INPUT)
  target_compile_definitions(${PROJECT_NAME} PRIVATE VITA_NS_KERNEL_INPUT)
  target_link_libraries(${PROJECT_NAME} SceCtrlForDriver_stub SceTouchForDriver_stub)
  message(STATUS "vita-ns-controller: kernel input polling")
endif()
target_compile_options(${PROJECT_NAME} PRIVATE
  -Wall -Wextra -Werror -O2 -std=gnu99 -fno-pic -fno-PIC
)
target_link_options(${PROJECT_NAME} PRIVATE -nostdlib -Wl,-q)
target_link_libraries(${PROJECT_NAME}
  taihenForKernel_stub
  SceIofilemgrForDriver_stub
  SceModulemgrForDriver_stub
  SceModulemgrForKernel_stub
  SceProcEventForDriver_stub
  ScePowerForDriver_stub
  SceSysclibForDriver_stub
  SceSysmemForDriver_stub
  SceSysrootForKernel_stub
  SceThreadmgrForDriver_stub
  gcc
)

vita_create_self(${RELEASE_BASENAME}.skprx ${PROJECT_NAME}
  CONFIG ${CMAKE_SOURCE_DIR}/${PROJECT_NAME}.yml
  UNSAFE
)

vita_create_stubs(${PROJECT_NAME}_stubs ${PROJECT_NAME}
  ${CMAKE_SOURCE_DIR}/${PROJECT_NAME}.yml
  KERNEL
)
