cmake_minimum_required(VERSION 3.16)
project(servicios_radio_mail CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
  add_compile_options(/utf-8 /W3)
endif()

add_library(core STATIC
  core/util.cpp
  core/mime.cpp
  core/imap.cpp
  core/smtp.cpp
)
target_include_directories(core PUBLIC core)

find_package(Threads REQUIRED)
target_link_libraries(core PUBLIC Threads::Threads)

enable_testing()
foreach(t test_util test_mime test_imap test_smtp)
  add_executable(${t} tests/${t}.cpp)
  target_link_libraries(${t} core)
  add_test(NAME ${t} COMMAND ${t})
endforeach()

if(WIN32)
  # Ventana wxWidgets: los controles nativos que NVDA lee sin trucos.
  find_package(wxWidgets REQUIRED COMPONENTS core base adv)
  include(${wxWidgets_USE_FILE})
  add_executable(servicios_radio_correo WIN32
    win/app_wx.cpp
    win/transport_schannel.cpp
    win/config.cpp
  )
  target_include_directories(servicios_radio_correo PRIVATE core)
  target_link_libraries(servicios_radio_correo core ${wxWidgets_LIBRARIES}
    secur32 crypt32 ws2_32 user32 gdi32 shell32 comctl32 comdlg32 ole32 oleaut32 uuid)
  if(DEFINED SRC_BUILD_ID)
    target_compile_definitions(servicios_radio_correo PRIVATE SRC_BUILD_ID="${SRC_BUILD_ID}")
  endif()
  if(MSVC)
    target_link_options(servicios_radio_correo PRIVATE /ENTRY:wWinMainCRTStartup)
  endif()
endif()
