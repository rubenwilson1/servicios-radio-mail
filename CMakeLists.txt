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
  core/oauth.cpp
)
target_include_directories(core PUBLIC core)

find_package(Threads REQUIRED)
target_link_libraries(core PUBLIC Threads::Threads)

enable_testing()
foreach(t test_util test_mime test_imap test_smtp test_oauth)
  add_executable(${t} tests/${t}.cpp)
  target_link_libraries(${t} core)
  add_test(NAME ${t} COMMAND ${t})
endforeach()

if(WIN32)
  # Ventana wxWidgets: los controles nativos que NVDA lee sin trucos.
  find_package(wxWidgets REQUIRED COMPONENTS core base adv net)
  include(${wxWidgets_USE_FILE})
  add_executable(servicios_radio_correo WIN32
    win/app_wx.cpp
    win/transport_schannel.cpp
    win/config.cpp
    win/oauth_flow.cpp
    win/anuncio.cpp
  )
  target_include_directories(servicios_radio_correo PRIVATE core)
  target_link_libraries(servicios_radio_correo core ${wxWidgets_LIBRARIES}
    secur32 crypt32 ws2_32 winhttp uiautomationcore oleaut32 user32 gdi32 shell32 comctl32 comdlg32 ole32 oleaut32 uuid)
  # Prueba real de TLS contra Gmail: la ejecuta la compilacion de Windows.
  add_executable(prueba_tls_vivo win/test_tls_live.cpp win/transport_schannel.cpp)
  target_include_directories(prueba_tls_vivo PRIVATE core)
  target_link_libraries(prueba_tls_vivo core
    secur32 crypt32 ws2_32 winhttp uiautomationcore oleaut32 user32 gdi32 shell32)
  if(DEFINED SRC_BUILD_ID)
    target_compile_definitions(servicios_radio_correo PRIVATE SRC_BUILD_ID="${SRC_BUILD_ID}")
  endif()
endif()
