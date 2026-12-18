# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

# The infrastructure interface and the CLI stream of an NCP are OpenThread options without a Kconfig
# symbol, so they are set here, before find_package(Zephyr) configures the OpenThread module. They
# only affect the NCP library, an RCP image does not build it.
set(OT_NCP_INFRA_IF ON CACHE BOOL "NCP infrastructure interface")
set(OT_NCP_CLI_STREAM ON CACHE BOOL "NCP CLI stream")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(ncp)

target_sources( app
    PRIVATE
        src/main.c
)

include(${ZEPHYR_BASE}/samples/net/common/common.cmake)

set(gen_dir ${ZEPHYR_BINARY_DIR}/include/generated/)

# With border routing the OpenThread core calls the infrastructure interface platform functions.
# The NCP library defines them, but it is linked before the core, so force them in.
if(CONFIG_OPENTHREAD_COPROCESSOR_NCP AND CONFIG_OPENTHREAD_BORDER_ROUTING)
    zephyr_link_libraries(
        -Wl,-u,otPlatInfraIfHasAddress
        -Wl,-u,otPlatInfraIfSendIcmp6Nd
    )
endif()
