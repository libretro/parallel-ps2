add_granite_internal_lib(granite-vulkan
        context.c context.h
        vulkan_headers.h
        device.cpp device.hpp
        buffer_pool.c buffer_pool.h buffer_pool.hpp buffer_block.c buffer_block.h cmdbuf_handles.h frame.c frame.h queue_submit.c queue_submit.h
        image.hpp
        cmd_pool.c cmd_pool.h
        sync_pool.c sync_pool.h
        descriptor_set.c descriptor_set.h descriptor_set.hpp
        command_buffer.cpp command_buffer.hpp
        pipeline_layout.c pipeline_layout.h shader.hpp
        pipeline_hash.c pipeline_hash.h pipeline_build.c pipeline_build.h descriptor_binder.c descriptor_binder.h command_record.c command_record.h program_pipelines.c program_pipelines.h queue_plan.c queue_plan.h device_features.c device_features.h instance_setup.c instance_setup.h pipeline_records.c pipeline_records.h pipeline_cache.c pipeline_cache.h resource_layout.c resource_layout.h memory_select.c memory_select.h image_format.c image_format.h batch_composer.c batch_composer.h image_create.c image_create.h buffer_create.c buffer_create.h image_make.c image_make.h object_cache.c object_cache.h pipeline_compile.c pipeline_compile.h cmdbuf.c cmdbuf.h draw_state.c draw_state.h
        render_pass.c render_pass.h render_pass.hpp
        buffer.hpp
        memory_allocator.c memory_allocator.h memory_allocator.hpp
        granite_limits.h
        vulkan_common.hpp)

target_include_directories(granite-vulkan PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(PROFILER)
    target_compile_definitions(granite-vulkan PRIVATE ENABLE_PCSX2_PROFILER)
endif()

if (${CMAKE_BUILD_TYPE} MATCHES "Debug")
    target_compile_definitions(granite-vulkan PUBLIC VULKAN_DEBUG)
endif()

target_link_libraries(granite-vulkan
        PUBLIC granite-util Vulkan::Headers)
if (NOT WIN32)
    target_link_libraries(granite-vulkan PRIVATE ${CMAKE_DL_LIBS})
endif()
