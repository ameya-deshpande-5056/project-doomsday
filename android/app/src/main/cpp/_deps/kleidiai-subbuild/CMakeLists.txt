# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file Copyright.txt or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION 3.22.1-g37088a8)

# We name the project and the target for the ExternalProject_Add() call
# to something that will highlight to the user what we are working on if
# something goes wrong and an error message is produced.

project(kleidiai-populate NONE)



include(ExternalProject)
ExternalProject_Add(kleidiai-populate
                     "UPDATE_DISCONNECTED" "False" "URL" "https://github.com/ARM-software/kleidiai/releases/download/v1.32.0/kleidiai-v1.32.0-src.tar.gz" "URL_HASH" "MD5=05f1953428ffe8e8c7f585dc6d508887"
                    SOURCE_DIR          "/media/ameya/Elements/free-ai/free-ai-wrapper/android/app/src/main/cpp/_deps/kleidiai-src"
                    BINARY_DIR          "/media/ameya/Elements/free-ai/free-ai-wrapper/android/app/src/main/cpp/_deps/kleidiai-build"
                    CONFIGURE_COMMAND   ""
                    BUILD_COMMAND       ""
                    INSTALL_COMMAND     ""
                    TEST_COMMAND        ""
                    USES_TERMINAL_DOWNLOAD  YES
                    USES_TERMINAL_UPDATE    YES
)


