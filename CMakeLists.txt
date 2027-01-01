# CMakeList.txt : Top-level CMake project file, do global configuration
# and include sub-projects here.
#
cmake_minimum_required (VERSION 3.10)

if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW)
endif()
if(POLICY CMP0177)
  cmake_policy(SET CMP0177 NEW)
endif()

foreach(_basicrenderer_cached_tool
    CMAKE_C_COMPILER
    CMAKE_CXX_COMPILER
    CMAKE_LINKER
    CMAKE_AR
    CMAKE_MT
    CMAKE_RC_COMPILER
    Z_VCPKG_CL)
  if(DEFINED ${_basicrenderer_cached_tool}
      AND IS_ABSOLUTE "${${_basicrenderer_cached_tool}}"
      AND NOT EXISTS "${${_basicrenderer_cached_tool}}")
    message(STATUS "Clearing stale cached tool path ${_basicrenderer_cached_tool}: ${${_basicrenderer_cached_tool}}")
    unset(${_basicrenderer_cached_tool} CACHE)
  endif()
endforeach()

set(BASICRENDERER_VCPKG_ROOT "" CACHE PATH
  "Preferred vcpkg root for BasicRenderer (takes precedence over VCPKG_ROOT)")

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE OR CMAKE_TOOLCHAIN_FILE STREQUAL "")
  set(_basicrenderer_vcpkg_toolchain "")
  set(_basicrenderer_vcpkg_root_source "")

  if(NOT BASICRENDERER_VCPKG_ROOT STREQUAL "")
    set(_basicrenderer_vcpkg_toolchain "${BASICRENDERER_VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
    set(_basicrenderer_vcpkg_root_source "BASICRENDERER_VCPKG_ROOT")
  elseif(DEFINED ENV{BASICRENDERER_VCPKG_ROOT} AND NOT "$ENV{BASICRENDERER_VCPKG_ROOT}" STREQUAL "")
    set(_basicrenderer_vcpkg_toolchain "$ENV{BASICRENDERER_VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
    set(_basicrenderer_vcpkg_root_source "the BASICRENDERER_VCPKG_ROOT environment variable")
  elseif(DEFINED ENV{VCPKG_ROOT} AND NOT "$ENV{VCPKG_ROOT}" STREQUAL "")
    set(_basicrenderer_vcpkg_toolchain "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
    set(_basicrenderer_vcpkg_root_source "the VCPKG_ROOT environment variable")
  endif()

  if(CMAKE_HOST_WIN32 AND NOT EXISTS "${_basicrenderer_vcpkg_toolchain}")
    file(GLOB _basicrenderer_vs_vcpkg_toolchains
      "C:/Program Files/Microsoft Visual Studio/*/*/VC/vcpkg/scripts/buildsystems/vcpkg.cmake"
    )
    if(_basicrenderer_vs_vcpkg_toolchains)
      list(GET _basicrenderer_vs_vcpkg_toolchains 0 _basicrenderer_vcpkg_toolchain)
    endif()
  endif()

  if(EXISTS "${_basicrenderer_vcpkg_toolchain}")
    message(STATUS "Using vcpkg toolchain: ${_basicrenderer_vcpkg_toolchain}")
    set(CMAKE_TOOLCHAIN_FILE "${_basicrenderer_vcpkg_toolchain}" CACHE FILEPATH "")
  elseif(NOT _basicrenderer_vcpkg_root_source STREQUAL "")
    message(FATAL_ERROR "${_basicrenderer_vcpkg_root_source} is set, but the vcpkg toolchain file was not found at '${_basicrenderer_vcpkg_toolchain}'.")
  else()
    message(FATAL_ERROR "Could not find vcpkg. Set BASICRENDERER_VCPKG_ROOT, VCPKG_ROOT, or pass -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake.")
  endif()
endif()

# Enable debug information for MSVC builds.
if (POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
endif()

if (POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()

project ("BasicRenderer")

# The MSVC ABI under any front end: cl, clang-cl, or clang++ targeting *-windows-msvc. `MSVC` alone is false for clang++,
# which takes GNU-style flags; cl-style flags stay behind `MSVC`.
if(MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
  set(BASICRENDERER_MSVC_ABI ON)
else()
  set(BASICRENDERER_MSVC_ABI OFF)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/MsvcAbiPackages.cmake")
basicrenderer_find_msvc_abi_packages()

# The spdlog flavor every renderer library links. One per binary: header-only copies of its definitions collide with the
# compiled library's at link time. It seeds BasicRHI's, OpenRenderGraph's and AsyncStateGraph's own switches.
set(BASICRENDERER_SPDLOG_TARGET "spdlog::spdlog_header_only" CACHE STRING "spdlog target linked by BasicRenderer (spdlog::spdlog: the compiled library)")
foreach(_basicrenderer_spdlog_var IN ITEMS BASICRHI_SPDLOG_TARGET OPENRENDERGRAPH_SPDLOG_TARGET ORG_ASYNC_STATE_GRAPH_SPDLOG_TARGET)
  if(NOT DEFINED CACHE{${_basicrenderer_spdlog_var}})
    set(${_basicrenderer_spdlog_var} "${BASICRENDERER_SPDLOG_TARGET}" CACHE STRING "spdlog target (BASICRENDERER_SPDLOG_TARGET)")
  endif()
endforeach()

if(CMAKE_MAP_IMPORTED_CONFIG_DEBUG STREQUAL "RelWithDebInfo;Release")
  unset(CMAKE_MAP_IMPORTED_CONFIG_DEBUG CACHE)
endif()

if(BASICRENDERER_MSVC_ABI AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_definitions($<$<CONFIG:Debug>:_ITERATOR_DEBUG_LEVEL=0>)
  if(NOT MSVC)
    # The MSVC CRT's "unsafe function" deprecations, which clang++ (GNU driver) turns into -Werror failures.
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    # Precompiled headers carry the templates they instantiate, so translation units using them don't instantiate them
    # again (passed to cc1: compiles without a PCH ignore it silently).
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:SHELL:-Xclang -fpch-instantiate-templates>")
  endif()
endif()

function(basicrenderer_use_release_library_for_debug target_name)
  if(NOT TARGET ${target_name})
    return()
  endif()

  # vcpkg's app-local deployment searches the Debug bin directory for Debug
  # builds.  Linking the ASan build against release fmt makes the executable
  # import fmt.dll, while deployment provides the Debug runtime, fmtd.dll.
  # Keep fmt's link configuration aligned with app-local deployment for ASan.
  if(ENABLE_ADDRESS_SANITIZER AND target_name STREQUAL "fmt::fmt")
    return()
  endif()

  set_target_properties(${target_name} PROPERTIES MAP_IMPORTED_CONFIG_DEBUG Release)
  foreach(_basicrenderer_imported_prop IN ITEMS IMPORTED_LOCATION IMPORTED_IMPLIB)
    get_target_property(_basicrenderer_imported_release_value ${target_name} ${_basicrenderer_imported_prop}_RELEASE)
    if(_basicrenderer_imported_release_value)
      set_target_properties(${target_name} PROPERTIES ${_basicrenderer_imported_prop}_DEBUG "${_basicrenderer_imported_release_value}")
    endif()
  endforeach()
endfunction()

if(MSVC)
  # Keep compiler debug info in .obj files (/Z7). This avoids large shared
  # compiler PDBs, which can hit MSVC/PDB API limits before the final link.
  # The linker still emits an executable PDB when /DEBUG is enabled.
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
    "$<IF:$<CONFIG:Debug,RelWithDebInfo>,Embedded,>"
  )

  foreach(_basicrenderer_debug_info_config DEBUG RELWITHDEBINFO)
    foreach(_basicrenderer_debug_info_lang C CXX)
      set(_basicrenderer_debug_info_flags_var
        "CMAKE_${_basicrenderer_debug_info_lang}_FLAGS_${_basicrenderer_debug_info_config}"
      )
      if(DEFINED ${_basicrenderer_debug_info_flags_var})
        string(REPLACE "/Zi" "/Z7" ${_basicrenderer_debug_info_flags_var} "${${_basicrenderer_debug_info_flags_var}}")
        string(REPLACE "/ZI" "/Z7" ${_basicrenderer_debug_info_flags_var} "${${_basicrenderer_debug_info_flags_var}}")
        set(${_basicrenderer_debug_info_flags_var}
          "${${_basicrenderer_debug_info_flags_var}}"
          CACHE STRING "MSVC ${_basicrenderer_debug_info_config} ${_basicrenderer_debug_info_lang} flags" FORCE
        )
      endif()
    endforeach()
  endforeach()
endif()

option(BASICRHI_ENABLE_RESHAPE "Enable GPU-Reshape-backed debug instrumentation in BasicRHI" OFF)
set(BASICRHI_ENABLE_IMGUI ON CACHE BOOL "Build ImGui instrumentation widgets required by BasicRenderer" FORCE)
set(BASICRHI_ENABLE_VULKAN ON CACHE BOOL "Build the Vulkan backend BasicRenderer's D3D12/Vulkan interop uses" FORCE)
set(OPENRENDERGRAPH_ENABLE_MEMORY_UI ON CACHE BOOL "Build the OpenRenderGraph memory widget used by BasicRenderer." FORCE)
set(OPENRENDERGRAPH_ENABLE_SCHEDULE_UI ON CACHE BOOL "Build the persistent schedule inspector used by BasicRenderer." FORCE)
option(BASICRENDERER_BUILD_BRNIFLY "Build the GPL-separated BRNifly NIF middleware executable" ON)
option(BASICRENDERER_WITH_MATERIALX "Build MaterialX (MaterialXCore, MaterialXFormat; ThirdParty/MaterialX) for import-side tools" ON)
set(BASICRENDERER_VULKAN_INCLUDE_DIR "" CACHE PATH "Preferred Vulkan SDK include directory. Leave empty to auto-detect a Vulkan SDK with VK_EXT_descriptor_heap.")

function(basicrenderer_detect_vulkan_headers out_var)
  set(_basicrenderer_vulkan_include_candidates)

  if(BASICRENDERER_VULKAN_INCLUDE_DIR)
    list(APPEND _basicrenderer_vulkan_include_candidates "${BASICRENDERER_VULKAN_INCLUDE_DIR}")
  endif()

  if(DEFINED ENV{VULKAN_SDK} AND NOT "$ENV{VULKAN_SDK}" STREQUAL "")
    list(APPEND _basicrenderer_vulkan_include_candidates "$ENV{VULKAN_SDK}/Include")
  endif()

  if(CMAKE_HOST_WIN32)
    file(GLOB _basicrenderer_vulkan_sdk_dirs LIST_DIRECTORIES true "C:/VulkanSDK/*")
    list(SORT _basicrenderer_vulkan_sdk_dirs COMPARE NATURAL ORDER DESCENDING)
    foreach(_basicrenderer_vulkan_sdk_dir IN LISTS _basicrenderer_vulkan_sdk_dirs)
      list(APPEND _basicrenderer_vulkan_include_candidates "${_basicrenderer_vulkan_sdk_dir}/Include")
    endforeach()
  endif()

  foreach(_basicrenderer_vulkan_include IN LISTS _basicrenderer_vulkan_include_candidates)
    set(_basicrenderer_vulkan_core "${_basicrenderer_vulkan_include}/vulkan/vulkan_core.h")
    if(EXISTS "${_basicrenderer_vulkan_core}")
      file(STRINGS "${_basicrenderer_vulkan_core}" _basicrenderer_vulkan_has_descriptor_heap
        REGEX "^#define VK_EXT_descriptor_heap 1$")
      if(_basicrenderer_vulkan_has_descriptor_heap)
        set(${out_var} "${_basicrenderer_vulkan_include}" PARENT_SCOPE)
        return()
      endif()
    endif()
  endforeach()

  set(${out_var} "" PARENT_SCOPE)
endfunction()

basicrenderer_detect_vulkan_headers(BASICRENDERER_DETECTED_VULKAN_INCLUDE_DIR)
if(BASICRENDERER_DETECTED_VULKAN_INCLUDE_DIR)
  set(Vulkan_INCLUDE_DIR "${BASICRENDERER_DETECTED_VULKAN_INCLUDE_DIR}" CACHE PATH "Vulkan include directory" FORCE)
  message(STATUS "BasicRenderer: using Vulkan headers from ${BASICRENDERER_DETECTED_VULKAN_INCLUDE_DIR}")
endif()

if (WIN32)
  add_compile_definitions(NOMINMAX)
endif()

if (BASICRENDERER_MSVC_ABI)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
  else()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
  endif()
  add_compile_definitions(_SILENCE_STDEXT_ARR_ITERS_DEPRECATION_WARNING)
endif()
if (MSVC)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/bigobj>)
endif()

set(_basicrenderer_clang_warning_options
  -Werror
  -Wno-error=deprecated-declarations
  -Wno-error=deprecated-volatile
  -Wno-unused-command-line-argument
  -Wno-unused-function
  -Wno-switch
  -Wno-reorder-ctor
  -Wno-unused-variable
  -Wno-unused-but-set-variable
  -Wno-unused-private-field
  -Wno-misleading-indentation
  -Wno-nonportable-include-path
  -Wno-inconsistent-missing-override
  -Wno-format
  -Wno-implicit-float-conversion
  -Wno-missing-braces
  -Wno-braced-scalar-init
  -Wno-pessimizing-move
  -Wno-self-assign-field
  -Wno-unused-lambda-capture
  "-Wno-#pragma-messages"
)
foreach(_basicrenderer_clang_warning_option IN LISTS _basicrenderer_clang_warning_options)
  add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:Clang>>:${_basicrenderer_clang_warning_option}>)
endforeach()

#set(CMAKE_VS_JUST_MY_CODE_DEBUGGING ON) # Skip external code in the debugger.

# Gather precompiled dependencies
set(USD_BASE_URL
  "https://github.com/panthuncia/OpenUSDArtifacts/releases/download/25.05.01"
)
set(USD_DBG_ZIP  "${CMAKE_SOURCE_DIR}/ThirdParty/OpenUSD_dbg.zip")
set(USD_REL_ZIP  "${CMAKE_SOURCE_DIR}/ThirdParty/OpenUSD_rel.zip")
set(USD_DBG_DIR  "${CMAKE_SOURCE_DIR}/ThirdParty/usd_dbg")
set(USD_REL_DIR  "${CMAKE_SOURCE_DIR}/ThirdParty/usd_rel")
set(BASICRENDERER_USD_VARIANT "" CACHE STRING "USD package variant to use: dbg or rel. Leave empty for automatic selection.")

# Download if the folder isn't already there
if(NOT EXISTS "${USD_DBG_DIR}")
  file(DOWNLOAD
    "${USD_BASE_URL}/OpenUSD_dbg.zip"
    "${USD_DBG_ZIP}"
    SHOW_PROGRESS
  )
  file(ARCHIVE_EXTRACT
    INPUT  "${USD_DBG_ZIP}"
    DESTINATION "${USD_DBG_DIR}"
  )
  file(REMOVE "${USD_DBG_ZIP}")
endif()

if(NOT EXISTS "${USD_REL_DIR}")
  file(DOWNLOAD
    "${USD_BASE_URL}/OpenUSD_rel.zip"
    "${USD_REL_ZIP}"
    SHOW_PROGRESS
  )
  file(ARCHIVE_EXTRACT
    INPUT  "${USD_REL_ZIP}"
    DESTINATION "${USD_REL_DIR}"
  )
  file(REMOVE "${USD_REL_ZIP}")
endif()

# Older TBB versions bundled with the USD artifacts use kind_type for four
# private states, while the enum only declares the first two. Recent Clang
# versions reject the resulting out-of-range enum constants. Extend the
# declared range without changing the values or layout used by the prebuilt
# TBB binaries. Newer artifacts declare the private states directly and need
# no patch.
function(basicrenderer_patch_usd_tbb_task_header usd_dir)
  set(_task_header "${usd_dir}/include/tbb/task.h")
  if(NOT EXISTS "${_task_header}")
    return()
  endif()

  file(READ "${_task_header}" _task_header_contents)
  if(_task_header_contents MATCHES "kind_type_max = 4" OR
     _task_header_contents MATCHES "internal_dying")
    return()
  endif()

  string(REGEX REPLACE
    "enum kind_type \\{[ \t\r\n]+isolated,[ \t\r\n]+bound[ \t\r\n]+\\};"
    "enum kind_type {\n        isolated,\n        bound,\n        kind_type_max = 4\n    };"
    _patched_task_header_contents
    "${_task_header_contents}"
  )
  if(_patched_task_header_contents STREQUAL _task_header_contents)
    message(FATAL_ERROR "Could not apply the Clang compatibility patch to '${_task_header}'.")
  endif()
  file(WRITE "${_task_header}" "${_patched_task_header_contents}")
endfunction()

function(basicrenderer_patch_usd_pxr_config usd_dir)
  set(_pxr_config "${usd_dir}/pxrConfig.cmake")
  if(NOT EXISTS "${_pxr_config}")
    return()
  endif()

  file(READ "${_pxr_config}" _pxr_config_contents)
  string(FIND "${_pxr_config_contents}" "elseif(NOT TARGET TBB::tbb)" _tbb_target_guard_pos)
  if(NOT _tbb_target_guard_pos EQUAL -1)
    return()
  endif()

  string(REPLACE
    "else()\n    add_library(TBB::tbb SHARED IMPORTED)"
    "elseif(NOT TARGET TBB::tbb)\n    add_library(TBB::tbb SHARED IMPORTED)"
    _patched_pxr_config_contents
    "${_pxr_config_contents}"
  )
  if(_patched_pxr_config_contents STREQUAL _pxr_config_contents)
    string(REPLACE
      "else()\r\n    add_library(TBB::tbb SHARED IMPORTED)"
      "elseif(NOT TARGET TBB::tbb)\r\n    add_library(TBB::tbb SHARED IMPORTED)"
      _patched_pxr_config_contents
      "${_pxr_config_contents}"
    )
  endif()
  if(_patched_pxr_config_contents STREQUAL _pxr_config_contents)
    message(FATAL_ERROR "Could not apply the existing-TBB-target compatibility patch to '${_pxr_config}'.")
  endif()
  file(WRITE "${_pxr_config}" "${_patched_pxr_config_contents}")
endfunction()

basicrenderer_patch_usd_tbb_task_header("${USD_DBG_DIR}")
basicrenderer_patch_usd_tbb_task_header("${USD_REL_DIR}")
basicrenderer_patch_usd_pxr_config("${USD_DBG_DIR}")
basicrenderer_patch_usd_pxr_config("${USD_REL_DIR}")

# Include sub-projects.
if(NOT BASICRENDERER_USD_VARIANT)
  if(CMAKE_CONFIGURATION_TYPES)
    set(BASICRENDERER_USD_VARIANT "rel")
  elseif(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(BASICRENDERER_USD_VARIANT "dbg")
  else()
    set(BASICRENDERER_USD_VARIANT "rel")
  endif()
endif()

if(NOT BASICRENDERER_USD_VARIANT STREQUAL "dbg" AND NOT BASICRENDERER_USD_VARIANT STREQUAL "rel")
  message(FATAL_ERROR "BASICRENDERER_USD_VARIANT must be 'dbg' or 'rel'.")
endif()

set(_usd_selected_dir "${CMAKE_SOURCE_DIR}/ThirdParty/usd_${BASICRENDERER_USD_VARIANT}")
list(APPEND CMAKE_PREFIX_PATH "${_usd_selected_dir}")
set(PXR_DIR "${_usd_selected_dir}/lib/cmake/pxr")

if(BASICRHI_ENABLE_RESHAPE)
  if(NOT WIN32)
    message(FATAL_ERROR "BASICRHI_ENABLE_RESHAPE currently requires Windows.")
  endif()

  set(ENABLE_BACKEND_DX12 ON CACHE BOOL "" FORCE)
  set(ENABLE_BACKEND_VULKAN OFF CACHE BOOL "" FORCE)
  set(ENABLE_UIX OFF CACHE BOOL "" FORCE)
  set(ENABLE_NUGET_RESTORE OFF CACHE BOOL "" FORCE)
  set(ENABLE_X86_BOOTSTRAPPER OFF CACHE BOOL "" FORCE)
  set(ENABLE_UNIT_TESTS OFF CACHE BOOL "" FORCE)
  set(GPU_RESHAPE_DISABLE_VISUAL_STUDIO_COMMAND_WRAPPERS ON CACHE BOOL "" FORCE)

  add_subdirectory("GPU-Reshape" EXCLUDE_FROM_ALL)
endif()

add_subdirectory("ThirdParty")
# MaterialX's document model and XML reader, import side only: the materials module's tools link it, ORGMaterials::Core and
# ORGMaterials::Org never do (docs/material/Materials_Overhaul_Plan.md, OD14). The module says how it is built; here, because
# BasicRenderer/ is added before the module and its importers test the target.
if(BASICRENDERER_WITH_MATERIALX)
    include("${CMAKE_CURRENT_SOURCE_DIR}/Plugins/Materials/cmake/MaterialX.cmake")
    org_materials_add_materialx("${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/MaterialX")
endif()
set(ORG_MODULE_SERVICES_ENABLE_DXC ON CACHE BOOL "" FORCE)
set(ORG_MODULE_SERVICES_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ORG_MODULE_SERVICES_BUILD_TOOLS ON CACHE BOOL "" FORCE)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/RendererDependencies.cmake")
basicrenderer_resolve_dependencies("${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
# Before BasicRenderer/: the demo links the scripting host when it is available.
# Its own binary dir: the default (<build>/BasicRenderer/Scripting) is the runtime root's scripting folder on a
# case-insensitive filesystem.
add_subdirectory("Scripting" "${CMAKE_CURRENT_BINARY_DIR}/_scripting")
add_subdirectory ("BasicRenderer")
# ORGModuleServices' own tests are off here (above), but for those of the video memory classes, which need no device.
add_subdirectory("ORGModuleServices/tests/Memory" "${CMAKE_CURRENT_BINARY_DIR}/ORGModuleServicesMemoryTests")
# The modules build their tests, tools and samples only when a host asks. BasicRenderer runs them all.
foreach(_br_module_switch
        ORGCLUSTERLOD_BUILD_TESTS ORGCLUSTERLOD_BUILD_TOOLS ORGVSM_BUILD_TESTS ORGTRANSPARENCY_BUILD_TESTS ORGCORTAO_BUILD_TESTS
        ORGDEPTHPYRAMID_BUILD_TESTS ORGSTOCHASTIC_BUILD_TESTS ORGTERRAIN_BUILD_TESTS
        ORGHAIR_BUILD_TESTS ORGHAIR_BUILD_TOOLS ORGHAIR_BUILD_SAMPLES)
    option(${_br_module_switch} "Built with BasicRenderer" ON)
endforeach()
# CLod's GPU-free module (the ORG-ClusterLOD repository): cache format, generator, CLodEval. BasicRenderer's caches share its
# cache root, which SARP_CACHE_ROOT names (br::InstallCLodHostPaths). CLodEval runs BasicRenderer's tools with these variables.
set(CLOD_EVAL_CACHE_ROOT_VARIABLE "SARP_CACHE_ROOT")
set(CLOD_EVAL_ASSET_SETTINGS_VARIABLE "SARP_ASSET_SETTINGS_CONFIG")
set(CLOD_SPDLOG_TARGET "${BASICRENDERER_SPDLOG_TARGET}")
set(CLOD_TBB_LINK_LIBRARY "${BASICRENDERER_VCPKG_TBB12_LIBRARY}")
set(CLOD_EVAL_PROVENANCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(CLOD_EVAL_RUNTIME_DIR "${CMAKE_BINARY_DIR}/BasicRenderer")
# The runtime too (CLodRuntime), built from the module against the renderer's libraries and linked by the renderer.
set(CLOD_BUILD_RUNTIME ON CACHE BOOL "" FORCE)
# The renderer uses both of CLod's optional parts: its shadow variant and its transparent output.
if(DEFINED CLOD_WITH_VIRTUAL_SHADOWS AND NOT CLOD_WITH_VIRTUAL_SHADOWS)
    message(FATAL_ERROR "BasicRenderer needs CLod's virtual shadow map writer: CLOD_WITH_VIRTUAL_SHADOWS must be ON")
endif()
if(DEFINED CLOD_WITH_TRANSPARENCY AND NOT CLOD_WITH_TRANSPARENCY)
    message(FATAL_ERROR "BasicRenderer needs CLod's transparent output: CLOD_WITH_TRANSPARENCY must be ON")
endif()
add_subdirectory("Plugins/ClusterLOD")
# The virtual shadow map library (the ORG-VirtualShadowMaps repository): the writer contract CLod, grass and hair draw through,
# the page management and its graph extension (ORGVirtualShadowMaps/VsmExtension.h), and its shaders.
add_subdirectory("Plugins/VirtualShadows")
# The transparency module (the ORG-Transparency repository): the contract a geometry provider's transparent passes use
# (CLod's transparent output includes it), the AVBOIT extension the renderer adds around them, and a sample provider.
add_subdirectory("Plugins/Transparency")
# CORTAO screen-space ambient occlusion (the ORG-CORTAO repository): its passes, resources and shaders.
add_subdirectory("Plugins/CORTAO")
# The depth pyramid (Plugins/DepthPyramid): SPD over the views' linear depth, in place.
add_subdirectory("Plugins/DepthPyramid")
# Stochastic direct lighting (Plugins/StochasticLighting): the estimator, guide and denoiser over the host's HLSL interfaces.
add_subdirectory("Plugins/StochasticLighting")
# Terrain texturing (Plugins/Terrain): the layered terrain material and its runtime virtual texture.
add_subdirectory("Plugins/Terrain")
# The materials module (Plugins/Materials, docs/material/Materials_Module_Plan.md): ORGMaterials::Core (the slab
# material language, SlabCore, and the program runtime; no OpenRenderGraph), ORGMaterials::Org (the module object and its passes)
# and the closure and surface shaders.
# Its tests and tools (SlabCore's included) are BasicRenderer's too: the module builds them only when it is told to (or is the top-level
# project), and the terrain library's checks below run its tools.
if(NOT DEFINED ORGMATERIALS_BUILD_TESTS)
    set(ORGMATERIALS_BUILD_TESTS ON)
endif()
option(ORGMATERIALS_BUILD_TOOLS "Built with BasicRenderer" ON)
option(ORGMATERIALS_BUILD_SAMPLES "Built with BasicRenderer" ON)
set(ORGMATERIALS_BUILD_MATERIALX_LOADER ${BASICRENDERER_WITH_MATERIALX})
set(SLABCORE_OPENPBR_BSDF_DIR "${CMAKE_CURRENT_SOURCE_DIR}/openpbr-bsdf" CACHE PATH "openpbr-bsdf source tree (its impl/data/ LTC table)")
add_subdirectory("Plugins/Materials")
# Slab kinds defined outside the materials module and registered with it (P5b.5, OP8.1): the generic kind tests' external kinds,
# which the demo registers at startup (example_kinds::RegisterExampleKinds).
add_subdirectory("Plugins/ExampleMaterialKinds")
# Material providers supplied from outside the materials module (OP8.3): a function, a world-planar view its own pass writes and a
# geometry stream, declared in a provider library; the demo registers them (src/Integrations/ExampleProviders).
add_subdirectory("Plugins/ExampleMaterialProviders")
# A surface contributor outside the materials module (OP8.4): analytic spheres a compute pass writes into the canonical surface
# with a material program, a coated one storing records; the demo adds it (src/Integrations/ExampleContributor).
add_subdirectory("Plugins/ExampleContributor")
# The modules' provider libraries (OP8.2, OP8.3), with MaterialX: the terrain's is a valid MaterialX document over orgmlib, and each
# library's serialized form (<library>.mtlx.bin, checked in beside it; OP9.7b) is what MaterialsProviderLibraries writes from
# the document through MaterialX and gives the same library as the document does (rerun the tool without --check after editing
# a library). Here, after the materials module defines the tools (BasicRenderer/ is added before it).
if(TARGET MaterialsMtlxValidate)
    get_property(_terrain_mtlx_args GLOBAL PROPERTY MATERIALS_MTLX_ARGS)
    add_test(NAME TerrainProviderLibraryValidate
        COMMAND MaterialsMtlxValidate ${_terrain_mtlx_args} "${CMAKE_CURRENT_SOURCE_DIR}/Plugins/Terrain/shaders/terrain_providers.mtlx")
endif()
if(TARGET MaterialsProviderLibraries)
    get_property(_example_provider_files GLOBAL PROPERTY EXAMPLE_PROVIDERS_SHADER_FILES)
    list(FILTER _example_provider_files INCLUDE REGEX "\\.mtlx$")
    add_test(NAME MaterialsProviderLibrariesCheck
        COMMAND MaterialsProviderLibraries --check "${CMAKE_CURRENT_SOURCE_DIR}/Plugins/Terrain/shaders/terrain_providers.mtlx"
            ${_example_provider_files})
endif()
# The renderer compiles the modules' shaders at run time from a folder per module in its runtime root (beside shaders/), each
# registered as the module's include prefix (src/Integrations/BrModuleShaderRoots.cpp: br::RegisterRendererShaderIncludePrefixes,
# and the module again from its options' shaderDirectory). The VSM's come from VsmShaders/ ("VsmShaders/" prefix), through
# which the renderer's own shaders reach the writer contract too. The renderer's implementations of the modules' HLSL
# interfaces are in shaders/host/<module>/, registered as each module's host prefix ("CLodHost/", "VsmHost/", ...).
vsm_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/VsmShaders")
# The same for the CLod runtime's shaders, from CLodShaders/ ("CLodShaders/" prefix): so far the passes' constant headers.
clod_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/CLodShaders")
# And the transparency module's shaders, from OitShaders/ ("OitShaders/" prefix): the AVBOIT passes', and the provider-facing
# ones the renderer's structs.hlsli and CLod's transparent output include.
oit_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/OitShaders")
# And CORTAO's, from CortaoShaders/ ("CortaoShaders/" prefix).
cortao_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/CortaoShaders")
# And the depth pyramid's, from DepthPyramidShaders/ ("DepthPyramidShaders/" prefix).
depth_pyramid_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/DepthPyramidShaders")
# And stochastic lighting's, from StochasticShaders/ ("StochasticShaders/" prefix). They include the renderer's
# StochasticHost/stochastic_*.hlsli.
stochastic_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/StochasticShaders")
# And the terrain module's, from TerrainShaders/ ("TerrainShaders/" prefix). They include the renderer's
# TerrainHost/terrain_textures.hlsli, and the renderer's material shaders include its terrain.hlsli.
terrain_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/TerrainShaders")
# And the materials module's, from MaterialsShaders/ ("MaterialsShaders/" prefix): the closure and surface headers the renderer's
# material evaluation and lighting include. The WARP slab tests compile them from the same staged folder.
materials_stage_module_shaders(BasicRenderer "${CMAKE_BINARY_DIR}/BasicRenderer/MaterialsShaders")
# OD25 (docs/material/Materials_Overhaul_Plan.md, OP5c.2): a shader that includes materialProgram.hlsli names its program host, and
# one that does not fails to compile with materialProgram.hlsli's message and its own name. Compiles against the staged folder.
add_test(NAME MaterialsProgramHostRequired
    COMMAND "${CMAKE_COMMAND}"
        "-DDXC=${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/dxc.exe"
        "-DSHADER=${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests/data/materials_no_program_host_test.hlsl"
        "-DINCLUDE_DIR=${CMAKE_BINARY_DIR}/BasicRenderer"
        "-DEXPECT=materialProgram.hlsli: this shader names no program host"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/cmake/ExpectShaderCompileError.cmake")
if(TARGET MaterialsNodeImportGpuTests)
    add_dependencies(MaterialsNodeImportGpuTests BasicRenderer_MaterialsShaders)
endif()
# Gate T2 of the materials overhaul (docs/material/Materials_Codegen.md): every fixture material's generated HLSL on WARP against
# the f64 reference, per slice. Needs the MaterialX loader (ORGMaterialsMtlx) and the WARP harness the slab GPU tests use; it
# links ORGMaterials::Core (no graph-facing library), and writes the generated
# programs under its own include root in the build tree.
if(TARGET MaterialsNodeImportGpuTests AND TARGET ORGMaterialsMtlx)
    find_package(DirectX-Headers CONFIG REQUIRED)
    get_property(_materials_codegen_fixtures GLOBAL PROPERTY MATERIALS_MTLX_FIXTURES)
    get_property(_materials_codegen_args GLOBAL PROPERTY MATERIALS_MTLX_ARGS)
    add_executable(MaterialsCodegenGpuTests
        "BasicRenderer/tests/MaterialsCodegenGpuTests.cpp")
    target_link_libraries(MaterialsCodegenGpuTests PRIVATE ORGMaterials::Core ORGMaterialsMtlx ORGMaterials::MaterialsSkyrim Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(MaterialsCodegenGpuTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests")
    target_compile_features(MaterialsCodegenGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(MaterialsCodegenGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "MATERIALS_CODEGEN_TEST_SHADER=L\"${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests/data/materials_codegen_test.hlsl\""
        "MATERIALS_CODEGEN_DATA_DIR=L\"${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests/data/MaterialsCodegen\""
        "MATERIALS_CODEGEN_OUTPUT_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer/MaterialsCodegenTest\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    if(MSVC)
        target_compile_options(MaterialsCodegenGpuTests PRIVATE /Zc:preprocessor /EHsc)
    endif()
    add_dependencies(MaterialsCodegenGpuTests BasicRenderer_MaterialsShaders)
    add_test(NAME MaterialsCodegenGpuTests COMMAND MaterialsCodegenGpuTests ${_materials_codegen_args} ${_materials_codegen_fixtures})
    # Every value graph of MaterialX's stdlib test suite as blend exports (about 480 cases, under 10 s on WARP).
    get_property(_materials_codegen_testsuite GLOBAL PROPERTY MATERIALS_MTLX_TESTSUITE)
    add_test(NAME MaterialsCodegenTestSuiteGpuTests
        COMMAND MaterialsCodegenGpuTests ${_materials_codegen_args} --testsuite "${_materials_codegen_testsuite}" --testsuite-runs 100000)
    foreach(_materials_codegen_test MaterialsCodegenGpuTests MaterialsCodegenTestSuiteGpuTests)
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_materials_codegen_test} PROPERTIES
                WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_materials_codegen_test} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
        endif()
    endforeach()
endif()
# OP4 stage 1 of the materials overhaul (docs/material/Materials_Surface_Gpu.md): the GPU surface files (storage layout 7, the
# fit, run-time composition, the generic lighting) on WARP against SlabCore, on random forms and the fixture materials' surfaces.
if(TARGET MaterialsNodeImportGpuTests AND TARGET ORGMaterialsMtlx)
    get_property(_materials_surface_fixtures GLOBAL PROPERTY MATERIALS_MTLX_FIXTURES)
    get_property(_materials_surface_args GLOBAL PROPERTY MATERIALS_MTLX_ARGS)
    add_executable(MaterialsSurfaceGpuTests "BasicRenderer/tests/MaterialsSurfaceGpuTests.cpp")
    target_link_libraries(MaterialsSurfaceGpuTests PRIVATE ORGMaterials::Core ORGMaterialsMtlx ORGExampleMaterialKinds::ExampleMaterialKinds
        Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(MaterialsSurfaceGpuTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/Plugins/ExampleMaterialKinds/tests")
    target_compile_features(MaterialsSurfaceGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(MaterialsSurfaceGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "MATERIALS_SURFACE_TEST_SHADER=L\"${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests/data/materials_surface_test.hlsl\""
        "MATERIALS_SURFACE_KERNEL_SHADER=L\"${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests/data/materials_surface_kernel_test.hlsl\""
        "MATERIALS_CODEGEN_DATA_DIR=L\"${CMAKE_CURRENT_SOURCE_DIR}/BasicRenderer/tests/data/MaterialsCodegen\""
        "MATERIALS_SURFACE_OUTPUT_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer/MaterialsSurfaceTest\""
        "EXAMPLE_KINDS_SHADER_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/Plugins/ExampleMaterialKinds/shaders\""
        "TEST_KINDS_SHADER_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/Plugins/ExampleMaterialKinds/tests/TestKinds\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    if(MSVC)
        target_compile_options(MaterialsSurfaceGpuTests PRIVATE /Zc:preprocessor /EHsc)
    endif()
    add_dependencies(MaterialsSurfaceGpuTests BasicRenderer_MaterialsShaders)
    # One ctest per part. The GPU tests run on the hardware GPU (SlabGpuHarness.h; BR_GPU_TESTS_WARP=1 for WARP). "registered":
    # storage, the fit and lighting with registered kinds (the example and test kinds, --registered).
    foreach(_materials_surface_part record fit compose lighting sampling emission cost kernel registered)
        set(_materials_surface_test "MaterialsSurfaceGpuTests.${_materials_surface_part}")
        if(_materials_surface_part STREQUAL "registered")
            set(_materials_surface_command --registered --only record,fit,lighting)
        else()
            set(_materials_surface_command --only ${_materials_surface_part})
        endif()
        add_test(NAME ${_materials_surface_test} COMMAND MaterialsSurfaceGpuTests ${_materials_surface_command}
            ${_materials_surface_args} ${_materials_surface_fixtures})
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_materials_surface_test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_materials_surface_test} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
        endif()
    endforeach()
endif()
# The example material kinds' HLSL (Plugins/ExampleMaterialKinds), registered as "ExampleKindsShaders/" by the demo's
# registration of the kinds at startup.
example_material_kinds_stage_shaders(BasicRendererDemo "${CMAKE_BINARY_DIR}/BasicRenderer/ExampleKindsShaders")
# The example material providers' HLSL and provider library (Plugins/ExampleMaterialProviders), registered as
# "ExampleProvidersShaders/" by the demo at startup.
example_providers_stage_shaders(BasicRendererDemo "${CMAKE_BINARY_DIR}/BasicRenderer/ExampleProvidersShaders")
# The example contributor's HLSL (Plugins/ExampleContributor), registered as "ExampleContributorShaders/" by the demo when
# BR_DEMO_EXAMPLE_CONTRIBUTOR=1.
example_contributor_stage_shaders(BasicRendererDemo "${CMAKE_BINARY_DIR}/BasicRenderer/ExampleContributorShaders")
foreach(_slab_gpu_test SlabGpuTests SlabComposeGpuTests SlabSurfaceGpuTests)
    if(TARGET ${_slab_gpu_test})
        add_dependencies(${_slab_gpu_test} BasicRenderer_MaterialsShaders)
    endif()
endforeach()
add_subdirectory("CLodCore")
add_subdirectory("Plugins/ProceduralWind")
add_subdirectory("Plugins/Hair")
add_subdirectory("BasicRenderer/src/Integrations/Hair" "${CMAKE_CURRENT_BINARY_DIR}/Integrations/Hair")
add_subdirectory("BasicRenderer/src/Integrations/ExampleProviders" "${CMAKE_CURRENT_BINARY_DIR}/Integrations/ExampleProviders")
add_subdirectory("BasicRenderer/src/Integrations/ExampleContributor" "${CMAKE_CURRENT_BINARY_DIR}/Integrations/ExampleContributor")
add_subdirectory("BasicRenderer/src/Integrations/DemoSplats" "${CMAKE_CURRENT_BINARY_DIR}/Integrations/DemoSplats")

add_subdirectory("CLodCacheTool")
add_subdirectory("LensCore")
add_subdirectory("CLodCapture")
if(BASICRENDERER_BUILD_BRNIFLY)
  add_subdirectory("BRNifly")
endif()
add_subdirectory("UsdPlugins")

# Regression tests: bugs found by review, one fragment per area. Sources are in their module's tests/Regression, or in BasicRenderer's
# where the test needs the host as well (a module's own tests may not include one).
find_package(directx-headers CONFIG REQUIRED)
set(BR_REGRESSION_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(BASICRENDERER_OUTPUT_ROOT "${CMAKE_BINARY_DIR}/BasicRenderer")
foreach(_area IN ITEMS bruse clodbuild clodrt hair matcore matrt oms orggraph orgres rhidx12 rhivk screen stoter vsm
    access fixhigh layout life limits parity rev seq
    asset flight frame host light material object
    pclod pfiles pgraph pshader hcore hhost
    bruse6 clodbuild6 clodrt6 clodvox6 hair6 matcore6 matrt6 oms6 orggraph6 orgres6 rhidx126 rhivk6 screen6 slab6 stoter6 vsm6
    bruse7 clodbuild7 clodrt7 clodvox7 hair7 matcore7 oms7 orggraph7 orgres7 rhidx127 rhivk7 screen7 slab7 vsm7
    clodcull8 clodraster8 clodwalk hair8 import8 light8 matgraph8 orgexec8 orghost8 posters8 rhi8 rhiprog8 rt8 shadows8 slab8
    glasspages
    film
    d281
    motion
    capture
    voxelguard
    drows_clod drows_core drows_files drows_material drows_scene drows_shadows drows_tools)
    include("${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/cmake/${_area}.cmake")
endforeach()
# One target that builds them, for a parent project that leaves this directory out of its `all`; and the renderer's DLLs for each.
get_property(_regression_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
list(FILTER _regression_targets INCLUDE REGEX "^Regression_")
add_custom_target(BasicRendererRegressionTests DEPENDS ${_regression_targets})
get_property(_regression_tests DIRECTORY PROPERTY TESTS)
list(FILTER _regression_tests INCLUDE REGEX "^Regression_")
# Tracy listens for a viewer in every process that links it. On all interfaces, Windows asks about each new executable: a firewall
# dialog per test, each of which holds the GPU, until no device can be created.
foreach(_test IN LISTS _regression_tests)
    set_property(TEST "${_test}" APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_append:${BASICRENDERER_OUTPUT_ROOT}"
        "PATH=path_list_append:${BR_REGRESSION_ROOT}/ThirdParty/NvPerf/bin/x64" "TRACY_ONLY_LOCALHOST=set:1")
endforeach()
