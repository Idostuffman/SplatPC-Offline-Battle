if(NOT DEFINED INPUT_FILE OR NOT DEFINED OUTPUT_FILE)
    message(FATAL_ERROR "embed_model.cmake requires -DINPUT_FILE=... and -DOUTPUT_FILE=...")
endif()

get_filename_component(_out_dir "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

if(EXISTS "${INPUT_FILE}")
    file(READ "${INPUT_FILE}" _hex HEX)
    string(LENGTH "${_hex}" _hex_len)
    math(EXPR _byte_count "${_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    string(REGEX REPLACE ",$" "" _bytes "${_bytes}")
    file(WRITE "${OUTPUT_FILE}"
"#pragma once
#include <cstddef>
#include <cstdint>

namespace offline_battle::ai {
inline constexpr size_t kBuiltinLearnedModelSize = ${_byte_count}u;
inline constexpr uint8_t kBuiltinLearnedModelBytes[] = {${_bytes}};
} // namespace offline_battle::ai
")
else()
    file(WRITE "${OUTPUT_FILE}"
"#pragma once
#include <cstddef>
#include <cstdint>

namespace offline_battle::ai {
inline constexpr size_t kBuiltinLearnedModelSize = 0u;
inline constexpr uint8_t kBuiltinLearnedModelBytes[1] = {0u};
} // namespace offline_battle::ai
")
endif()
