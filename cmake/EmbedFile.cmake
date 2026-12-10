if(NOT DEFINED IN_FILE OR NOT DEFINED OUT_HEADER OR NOT DEFINED SYMBOL_NAME)
    message(FATAL_ERROR "EmbedFile.cmake requires IN_FILE, OUT_HEADER, and SYMBOL_NAME")
endif()

file(READ "${IN_FILE}" _hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")

get_filename_component(_out_dir "${OUT_HEADER}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

file(WRITE "${OUT_HEADER}"
"#pragma once
#include <cstdint>

namespace Zero::Detail
{
    inline constexpr uint8_t ${SYMBOL_NAME}[] = { ${_bytes} };
}
")
