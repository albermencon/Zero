if(NOT DEFINED VERT_SPV OR NOT DEFINED FRAG_SPV OR NOT DEFINED OUT_HEADER)
    message(FATAL_ERROR "EmbedSpv.cmake requires VERT_SPV, FRAG_SPV, and OUT_HEADER")
endif()

file(READ "${VERT_SPV}" _vert_hex HEX)
file(READ "${FRAG_SPV}" _frag_hex HEX)

string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _vert_bytes "${_vert_hex}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _frag_bytes "${_frag_hex}")

get_filename_component(_out_dir "${OUT_HEADER}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

file(WRITE "${OUT_HEADER}"
"#pragma once
#include <cstdint>
#include <cstddef>

namespace Zero::Detail
{
    inline constexpr uint8_t kUIVertSpv[] = { ${_vert_bytes} };
    inline constexpr uint8_t kUIFragSpv[] = { ${_frag_bytes} };
}
")
