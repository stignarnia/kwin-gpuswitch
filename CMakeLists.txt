# SPDX-FileCopyrightText: 2026 stignarnia
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.20)
project(kwin-gpuswitch LANGUAGES CXX)

set(KF6_MIN_VERSION "6.0.0")

find_package(ECM ${KF6_MIN_VERSION} REQUIRED NO_MODULE)
set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})

include(FeatureSummary)
include(KDEInstallDirs)
include(KDECMakeSettings)
include(KDECompilerSettings NO_POLICY_SCOPE)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 CONFIG REQUIRED COMPONENTS Core DBus Widgets)
find_package(KF6 ${KF6_MIN_VERSION} REQUIRED COMPONENTS Config CoreAddons)
find_package(KWin REQUIRED COMPONENTS kwin)

set(KWIN_GPUSWITCH_MIN_KWIN "6.8.0")
if(KWin_VERSION VERSION_LESS KWIN_GPUSWITCH_MIN_KWIN)
    message(FATAL_ERROR
        "kwin-gpuswitch needs KWin ${KWIN_GPUSWITCH_MIN_KWIN} or newer, but KWin ${KWin_VERSION} is installed. "
        "Older KWin versions cannot switch the compositing GPU without restarting.")
endif()

kcoreaddons_add_plugin(kwin_gpuswitch INSTALL_NAMESPACE "kwin/plugins")
target_sources(kwin_gpuswitch PRIVATE
    src/main.cpp
    src/gpuswitch.cpp
)
target_link_libraries(kwin_gpuswitch PRIVATE
    KWin::kwin
    Qt6::DBus
    KF6::ConfigCore
)

feature_summary(WHAT ALL FATAL_ON_MISSING_REQUIRED_PACKAGES)
