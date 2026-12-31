# One culling walk for raster and rays against two (docs/clod-combined-culling.md). CPU only: the walk's shaders are turned into C++ and
# compiled once for each kind of view, and once for each fault that the test has to notice.
set(_regression_clodwalk_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")
set(_regression_clodwalk_tests "${_regression_clodwalk_clod}/tests/Regression")
set(_regression_clodwalk_out "${CMAKE_CURRENT_BINARY_DIR}/clodwalk")

add_executable(clodwalk_hlsl_to_cpp "${_regression_clodwalk_tests}/clodwalk_hlsl_to_cpp.cpp")
target_compile_features(clodwalk_hlsl_to_cpp PRIVATE cxx_std_23)

set(_regression_clodwalk_shaders "${_regression_clodwalk_clod}/shaders/computeCulling.hlsl")
foreach(_name clodSceneTypes clodPageAddress generated/clodPageLayout clodStructs clodPageAccess clodPartAccess clodPartPages clodCullingConfig
    clodCullingRecords clodTraversal clodPageWalk clodClusterCull)
    list(APPEND _regression_clodwalk_shaders "${_regression_clodwalk_clod}/shaders/include/${_name}.hlsli")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_regression_clodwalk_tests}/clodwalk_faults.h") # one kernel each
file(STRINGS "${_regression_clodwalk_tests}/clodwalk_faults.h" _regression_clodwalk_faults REGEX "^\t{ \"")
list(LENGTH _regression_clodwalk_faults _regression_clodwalk_fault_count)

add_executable(Regression_clodwalk_combined "${_regression_clodwalk_tests}/clodwalk_combined_test.cpp")
target_compile_features(Regression_clodwalk_combined PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodwalk_combined PRIVATE NOMINMAX)

function(_regression_clodwalk_variant name label fault)
    set(_text "${_regression_clodwalk_out}/${name}.h")
    add_custom_command(OUTPUT "${_text}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_regression_clodwalk_out}"
        COMMAND clodwalk_hlsl_to_cpp "${_regression_clodwalk_clod}/shaders" "${_text}" ${fault}
        DEPENDS clodwalk_hlsl_to_cpp ${_regression_clodwalk_shaders} VERBATIM)
    add_library(clodwalk_${name} OBJECT "${_regression_clodwalk_tests}/clodwalk_variant.cpp" "${_text}")
    target_compile_features(clodwalk_${name} PRIVATE cxx_std_23)
    target_include_directories(clodwalk_${name} PRIVATE "${_regression_clodwalk_clod}/include" "${_regression_clodwalk_out}"
        "${_regression_clodwalk_tests}")
    target_compile_definitions(clodwalk_${name} PRIVATE NOMINMAX CLODWALK_NAME=walk_${name} CLODWALK_LABEL="${label}" CLODWALK_TEXT="${name}.h"
        CLODWALK_FAULT=${fault} ${ARGN})
    target_link_libraries(Regression_clodwalk_combined PRIVATE clodwalk_${name})
endfunction()
_regression_clodwalk_variant(raster_voxels raster_voxels 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=1)
_regression_clodwalk_variant(raster_triangles raster_triangles 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=0)
_regression_clodwalk_variant(rays rays 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=0 CLOD_RT_VIEW=1)
_regression_clodwalk_variant(rays_keeping rays_keeping 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=0 CLOD_RT_VIEW=1 CLOD_RT_VIEW_STREAMS=1)
_regression_clodwalk_variant(both_voxels both_voxels 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=1 CLOD_UNIFIED_RT=1)
_regression_clodwalk_variant(both_triangles both_triangles 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=0 CLOD_UNIFIED_RT=1)
foreach(_kind voxels triangles) # with materials that do not write depth (CLOD_ROUTES)
    string(COMPARE EQUAL "${_kind}" voxels _voxels)
    _regression_clodwalk_variant(raster_${_kind}_routes raster_${_kind}_routes 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=${_voxels} CLOD_ROUTES=1)
    _regression_clodwalk_variant(both_${_kind}_routes both_${_kind}_routes 0 CLOD_WG_ENABLE_VOXEL_OUTPUT=${_voxels} CLOD_UNIFIED_RT=1
        CLOD_ROUTES=1)
endforeach()
foreach(_fault RANGE 1 ${_regression_clodwalk_fault_count})
    _regression_clodwalk_variant(fault_${_fault} both_voxels_routes ${_fault} CLOD_WG_ENABLE_VOXEL_OUTPUT=1 CLOD_UNIFIED_RT=1 CLOD_ROUTES=1)
endforeach()

foreach(_property agree faults settles)
    add_test(NAME Regression_clodwalk_${_property} COMMAND Regression_clodwalk_combined ${_property})
    set_tests_properties(Regression_clodwalk_${_property} PROPERTIES TIMEOUT 60)
endforeach()
