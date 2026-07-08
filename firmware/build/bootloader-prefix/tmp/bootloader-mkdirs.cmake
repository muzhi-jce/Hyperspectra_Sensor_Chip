# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file Copyright.txt or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION 3.5)

file(MAKE_DIRECTORY
  "C:/Espressif/frameworks/esp-idf-v5.3.1/components/bootloader/subproject"
  "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader"
  "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader-prefix"
  "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader-prefix/tmp"
  "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader-prefix/src/bootloader-stamp"
  "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader-prefix/src"
  "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader-prefix/src/bootloader-stamp"
)

set(configSubDirs )
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader-prefix/src/bootloader-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "D:/Code/Projects/Hyperspectra_Sensor_Chip/firmware/build/bootloader-prefix/src/bootloader-stamp${cfgdir}") # cfgdir has leading slash
endif()
