cmake_minimum_required(VERSION 3.24)
project(mode_theme_popup_probe LANGUAGES CXX)

# End-to-end popup probe: creates its own private Software\NativeIME-Tests\POPUP-*
# key, drives theme / appearance / override changes through the production
# ModeIndicatorLoadThemeConfig + ModeIndicator, and asserts rendered pixels.
#
#   popup_probe.exe <output-dir>
#
# Run it on a private desktop (sumi-ui/verify tooling run-private-desktop.ps1).
add_executable(popup_probe popup_probe.cpp ../../src/mode_indicator.cpp)
target_include_directories(popup_probe PRIVATE ../../src)
target_compile_features(popup_probe PRIVATE cxx_std_17)
target_compile_definitions(popup_probe PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(popup_probe PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(popup_probe PRIVATE user32 gdi32 advapi32)
