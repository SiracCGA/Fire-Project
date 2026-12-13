# This file was automatically generated for projects
# without default 'CMakeLists.txt' file.

FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.*)

idf_component_register(SRCS ${app_sources})

idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
get_target_property(tusb_interface_sources ${tusb_lib} INTERFACE_SOURCES)
if(tusb_interface_sources)
    list(FILTER tusb_interface_sources EXCLUDE REGEX "espressif__usb_device_uvc/tusb/usb_descriptors\\.c$")
    set_target_properties(${tusb_lib} PROPERTIES INTERFACE_SOURCES "${tusb_interface_sources}")
endif()
