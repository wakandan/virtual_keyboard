cmake_minimum_required(VERSION 3.16)

# Base settings first, then your private settings (Wi-Fi, Tailscale key, page password).
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.credentials")
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.credentials")
endif()
# Another board layers its own settings on top (BOARD=2 ./vk build passes VK_BOARD=2).
if(VK_BOARD)
    if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.board${VK_BOARD}")
        message(FATAL_ERROR "No sdkconfig.board${VK_BOARD}")
    endif()
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.board${VK_BOARD}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(PROJECT_VER "0.1.0")
project(mac_keyboard)
