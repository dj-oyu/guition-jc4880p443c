set(archive "${CMAKE_CURRENT_LIST_DIR}/vendor/lua-5.4.9.tar.gz")
set(extracted "${CMAKE_BINARY_DIR}/probe_lua_vendor")
set(lua_dir "${extracted}/lua-5.4.9/src")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    file(SHA256 "${archive}" hash)
    if(NOT hash STREQUAL "2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6")
        message(FATAL_ERROR "Lua 5.4.9 checksum mismatch")
    endif()
    if(NOT EXISTS "${lua_dir}/lzio.c")
        file(MAKE_DIRECTORY "${extracted}")
        file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${extracted}")
    endif()
endif()
set(lua_sources
    lapi.c lauxlib.c lbaselib.c lcode.c lctype.c ldebug.c ldo.c ldump.c lfunc.c lgc.c
    llex.c lmathlib.c lmem.c lobject.c lopcodes.c lparser.c lstate.c lstring.c lstrlib.c
    ltable.c ltablib.c ltm.c lundump.c lutf8lib.c lvm.c lzio.c)
list(TRANSFORM lua_sources PREPEND "${lua_dir}/")
idf_component_register(SRCS "probe_lua.c" ${lua_sources}
                       INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "${lua_dir}"
                       REQUIRES probe_tools PRIV_REQUIRES heap)
target_compile_definitions(${COMPONENT_LIB} PRIVATE LUAI_MAXCCALLS=64)
