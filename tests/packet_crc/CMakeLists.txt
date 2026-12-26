cmake_minimum_required(VERSION 3.16)

# Test target name
set(TEST_NAME test_packet_crc)

set(TEST_SOURCES
    test_packet_crc.c
)

set(UNIT_SOURCES
    ${PROJECT_SOURCE_DIR}/Core/Src/crc16.c
    ${PROJECT_SOURCE_DIR}/Core/Src/packet.c
)

set(UNIT_LIBS
    c-logger
)

add_executable(${TEST_NAME}
    ${TEST_SOURCES}
    ${UNIT_SOURCES}
)

# Link unit libraries
target_link_libraries(${TEST_NAME}
    PRIVATE
        ${UNIT_LIBS}
        unity
)

# Include paths
target_include_directories(${TEST_NAME}
    PRIVATE
        ${PROJECT_SOURCE_DIR}/Core/Inc
)

# Register with CTest
add_test(
    NAME ${TEST_NAME}
    COMMAND ${TEST_NAME}
)