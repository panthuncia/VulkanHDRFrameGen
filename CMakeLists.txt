cmake_minimum_required(VERSION 3.24)
project(VulkanHDRFrameGen LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "This diagnostic requires Windows, Vulkan, DXGI, and D3D11/D3D12")
endif()

find_package(Vulkan REQUIRED)

add_library(VulkanHDRPresentLayer SHARED
    layer/HdrPresentLayer.cpp
    layer/HdrPresentLayer.h
    layer/VulkanHDRPresentLayer.def)
target_compile_features(VulkanHDRPresentLayer PRIVATE cxx_std_23)
target_compile_definitions(VulkanHDRPresentLayer PRIVATE UNICODE _UNICODE)
target_compile_options(VulkanHDRPresentLayer PRIVATE /W4 /permissive-)
target_include_directories(VulkanHDRPresentLayer PRIVATE "${Vulkan_INCLUDE_DIRS}")
set_target_properties(VulkanHDRPresentLayer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

set(LAYER_SHADER_OUTPUTS)
foreach(shader IN ITEMS fullscreen.vert hdr10_to_scrgb.frag)
    set(shaderOutput "${CMAKE_BINARY_DIR}/layer/${shader}.spv")
    add_custom_command(
        OUTPUT "${shaderOutput}"
        COMMAND "${Vulkan_GLSLC_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/layer/${shader}" -o "${shaderOutput}"
        DEPENDS "${CMAKE_CURRENT_LIST_DIR}/layer/${shader}"
        VERBATIM)
    list(APPEND LAYER_SHADER_OUTPUTS "${shaderOutput}")
endforeach()
add_custom_target(VulkanHDRPresentShaders DEPENDS ${LAYER_SHADER_OUTPUTS})
add_dependencies(VulkanHDRPresentLayer VulkanHDRPresentShaders)

set(DXVK_ROOT "${CMAKE_CURRENT_LIST_DIR}/external/dxvk" CACHE PATH "DXVK submodule")
set(STREAMLINE_ROOT "${CMAKE_CURRENT_LIST_DIR}/external/streamline" CACHE PATH "Streamline source submodule")
set(STREAMLINE_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/external/streamline-sdk-2.12.0" CACHE PATH
    "Extracted official NVIDIA Streamline SDK")
set(IMGUI_ROOT "${CMAKE_CURRENT_LIST_DIR}/external/imgui" CACHE PATH "Dear ImGui submodule")

foreach(required IN ITEMS
    "${DXVK_ROOT}/include/cs_dxvk_api.h"
    "${STREAMLINE_ROOT}/include/sl.h"
    "${IMGUI_ROOT}/imgui.cpp"
    "${DXVK_ROOT}/build/src/d3d11/dxvk_d3d11.dll"
    "${DXVK_ROOT}/build/src/dxgi/dxvk_dxgi.dll"
    "${STREAMLINE_SDK_ROOT}/bin/x64/sl.interposer.dll")
    if(NOT EXISTS "${required}")
        message(FATAL_ERROR "Missing dependency: ${required}\nRun build.ps1 without -SkipDependencies.")
    endif()
endforeach()

add_executable(VulkanHDRFrameGen WIN32
    src/Common.h
    src/DxvkRuntime.cpp
    src/DxvkRuntime.h
    src/FrameGenerationSession.h
    src/ImGuiD3D11Backend.cpp
    src/ImGuiD3D11Backend.h
    src/Log.cpp
    src/Log.h
    src/main.cpp
    src/Mode.h
    src/Renderer.cpp
    src/Renderer.h
    src/StreamlineD3D12.cpp
    src/StreamlineD3D12.h
    src/StreamlineVulkan.cpp
    src/StreamlineVulkan.h
    "${IMGUI_ROOT}/imgui.cpp"
    "${IMGUI_ROOT}/imgui_draw.cpp"
    "${IMGUI_ROOT}/imgui_tables.cpp"
    "${IMGUI_ROOT}/imgui_widgets.cpp"
    "${IMGUI_ROOT}/backends/imgui_impl_win32.cpp")

target_compile_features(VulkanHDRFrameGen PRIVATE cxx_std_23)
target_compile_definitions(VulkanHDRFrameGen PRIVATE UNICODE _UNICODE)
target_compile_options(VulkanHDRFrameGen PRIVATE /W4 /permissive- /wd5103)
# Keep debug info in the optimised build. This is a diagnostic sample whose whole
# job is producing analysable failures, and without a PDB a crash dump resolves to
# nothing but module+offset.
target_compile_options(VulkanHDRFrameGen PRIVATE $<$<CONFIG:Release>:/Zi>)
target_link_options(VulkanHDRFrameGen PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
target_include_directories(VulkanHDRFrameGen PRIVATE
    "${DXVK_ROOT}/include"
    "${STREAMLINE_ROOT}/include"
    "${IMGUI_ROOT}"
    "${IMGUI_ROOT}/backends")
target_link_libraries(VulkanHDRFrameGen PRIVATE d3d12 d3dcompiler shell32 user32 dbghelp Vulkan::Vulkan)

set_target_properties(VulkanHDRFrameGen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:VulkanHDRFrameGen>")

set(STREAMLINE_RUNTIME_FILES
    NvLowLatencyVk.dll
    nvngx_dlss.dll
    nvngx_dlssg.dll
    sl.common.dll
    sl.dlss.dll
    sl.dlss_g.dll
    sl.interposer.dll
    sl.pcl.dll
    sl.reflex.dll)

add_custom_command(TARGET VulkanHDRFrameGen POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:VulkanHDRFrameGen>/runtime"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${DXVK_ROOT}/build/src/d3d11/dxvk_d3d11.dll"
        "$<TARGET_FILE_DIR:VulkanHDRFrameGen>/runtime/dxvk_d3d11.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${DXVK_ROOT}/build/src/dxgi/dxvk_dxgi.dll"
        "$<TARGET_FILE_DIR:VulkanHDRFrameGen>/runtime/dxvk_dxgi.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:VulkanHDRPresentLayer>"
        "$<TARGET_FILE_DIR:VulkanHDRFrameGen>/runtime/VulkanHDRPresentLayer.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_LIST_DIR}/layer/VK_LAYER_VulkanHDRFrameGen_scRGB.json"
        "$<TARGET_FILE_DIR:VulkanHDRFrameGen>/runtime/VK_LAYER_VulkanHDRFrameGen_scRGB.json"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${LAYER_SHADER_OUTPUTS}
        "$<TARGET_FILE_DIR:VulkanHDRFrameGen>/runtime"
    VERBATIM)

add_dependencies(VulkanHDRFrameGen VulkanHDRPresentLayer)

foreach(runtimeFile IN LISTS STREAMLINE_RUNTIME_FILES)
    if(NOT EXISTS "${STREAMLINE_SDK_ROOT}/bin/x64/${runtimeFile}")
        message(FATAL_ERROR "Official Streamline SDK is missing bin/x64/${runtimeFile}")
    endif()
    add_custom_command(TARGET VulkanHDRFrameGen POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${STREAMLINE_SDK_ROOT}/bin/x64/${runtimeFile}"
            "$<TARGET_FILE_DIR:VulkanHDRFrameGen>/runtime/${runtimeFile}"
        VERBATIM)
endforeach()
