# Vendored libretro subset: the string_helpers / thread_priority / cli_parser /
# dynamic_library / message_queue TUs are excluded (their consumers are not
# built in the libretro core; verified via nm). Header-only utilities that the
# compiled TUs include are retained.
add_granite_internal_lib(granite-util
        logging.hpp
        aligned_alloc.hpp
        bitops.hpp
        enum_cast.hpp
        hash.h hash.hpp
        intrusive.hpp
        object_pool.hpp
        slot_pool.hpp
        deferred_list.hpp
        owned.hpp
        intrusive_hash_map.hpp
        small_vector.hpp
        thread_index.c thread_id.h thread_id.hpp
        insert_map.c insert_map.h
        flat_map.c flat_map.h
        slot_pool.c slot_pool.h deferred_list.c deferred_list.h
        dynamic_array.hpp
        thread_prims.hpp
       )
target_include_directories(granite-util PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# thread_prims.hpp is Granite's threading on rthreads rather than <thread>,
# so libretro-common's headers have to be reachable. PUBLIC because
# granite-vulkan links granite-util and parallel-gs links granite-vulkan, and
# both include thread_prims.hpp. The static Makefile already has
# -I$(LIBRETRO_COMM_DIR)/include globally, so only CMake needed telling.
target_include_directories(granite-util PUBLIC
        ${CMAKE_SOURCE_DIR}/libretro/libretro-common/include)
if (NOT WIN32 AND NOT NINTENDO_SWITCH2)
    target_link_libraries(granite-util PUBLIC dl)
    # bionic has no librt (clock_*/timer_* live in libc); linking it
    # unconditionally fails the NDK lanes at final link with
    # "unable to find library -lrt".
    if (NOT APPLE AND NOT ANDROID)
        target_link_libraries(granite-util PUBLIC rt)
    endif()
endif()
