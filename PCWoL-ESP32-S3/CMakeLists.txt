# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

# Версія прошивки: esp_app_desc, Matter (SoftwareVersionString у Домі), веб-сторінка
set(PROJECT_VER "v1.s3")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(MetterWoL)
