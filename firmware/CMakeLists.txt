cmake_minimum_required(VERSION 3.16)

# Components live in firmware/components/ and are auto-discovered by IDF.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The project name is the image file name (open_soaring_bridge.bin) and is
# stored inside the image. A firmware update is refused when the name in the
# new image differs from the running one, so do not rename this after boards
# have left the bench. Renamed from classic_flarm_bridge on 2026-11-22, when
# only two bench boards had been flashed.
project(open_soaring_bridge C CXX)
