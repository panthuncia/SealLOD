# MaterialX (ThirdParty/MaterialX, a submodule pinned to a release tag): the document model and XML reader only, as static
# libraries for import-side code (importers, tools, the preprocessor) and the materials module's loader (ORGMaterialsMtlx).
# Never linked by ORGMaterials::Core, ORGMaterials::Org or another module (docs/material/Materials_Overhaul_Plan.md, OD14); the renderer library reaches it
# only through the materials module's loader, which loads the terrain module's document at run time (OP9.4, owner answer Q1).
#
# The upstream top-level CMakeLists.txt is not added: it forces CMAKE_INSTALL_PREFIX when it was defaulted, always configures
# MaterialXGenShader, registers install rules for every target, sets a ccache launcher and adds /W4 or -Wall to the whole
# directory. Only MaterialXCore and MaterialXFormat are needed, so they are built here from explicit source lists, with the
# upstream target names, include layout and generated header. Upgrading the pin means checking these lists against the
# release's source/MaterialXCore and source/MaterialXFormat folders.
#
# basicrenderer_add_materialx(<materialx source dir>) defines MaterialXCore and MaterialXFormat. MaterialXCore's property
# MATERIALX_LIBRARIES_DIR names the data library folder (libraries/: stdlib, pbrlib, bxdf, targets) that tools load.
function(basicrenderer_add_materialx materialx_dir)
    if(TARGET MaterialXFormat)
        return()
    endif()
    if(NOT EXISTS "${materialx_dir}/source/MaterialXCore/Document.cpp")
        message(FATAL_ERROR "MaterialX not found at ${materialx_dir}: run git submodule update --init ThirdParty/MaterialX")
    endif()

    # The version and namespace, as upstream's CMakeLists.txt sets them for the pinned release (v1.39.6).
    set(MATERIALX_MAJOR_VERSION 1)
    set(MATERIALX_MINOR_VERSION 39)
    set(MATERIALX_BUILD_VERSION 6)
    set(MATERIALX_NAMESPACE "MaterialX_v${MATERIALX_MAJOR_VERSION}_${MATERIALX_MINOR_VERSION}_${MATERIALX_BUILD_VERSION}")
    # Static: Generated.h's #cmakedefine MATERIALX_BUILD_SHARED_LIBS stays undefined, so the export macros are empty.
    set(MATERIALX_BUILD_SHARED_LIBS OFF)
    set(_generated_root "${CMAKE_CURRENT_BINARY_DIR}/_deps/MaterialX")
    configure_file("${materialx_dir}/source/MaterialXCore/Generated.h.in" "${_generated_root}/MaterialXCore/Generated.h")

    set(_src "${materialx_dir}/source")
    add_library(MaterialXCore STATIC
        "${_src}/MaterialXCore/Definition.cpp"
        "${_src}/MaterialXCore/Document.cpp"
        "${_src}/MaterialXCore/Element.cpp"
        "${_src}/MaterialXCore/Geom.cpp"
        "${_src}/MaterialXCore/Interface.cpp"
        "${_src}/MaterialXCore/Look.cpp"
        "${_src}/MaterialXCore/Material.cpp"
        "${_src}/MaterialXCore/Node.cpp"
        "${_src}/MaterialXCore/Property.cpp"
        "${_src}/MaterialXCore/Traversal.cpp"
        "${_src}/MaterialXCore/Types.cpp"
        "${_src}/MaterialXCore/Unit.cpp"
        "${_src}/MaterialXCore/Util.cpp"
        "${_src}/MaterialXCore/Value.cpp"
        "${_src}/MaterialXCore/Variant.cpp"
        "${_src}/MaterialXCore/Version.cpp")
    target_include_directories(MaterialXCore SYSTEM PUBLIC "${_src}" "${_generated_root}")

    # PugiXML compiles into MaterialXFormat, as upstream does.
    add_library(MaterialXFormat STATIC
        "${_src}/MaterialXFormat/Environ.cpp"
        "${_src}/MaterialXFormat/File.cpp"
        "${_src}/MaterialXFormat/Util.cpp"
        "${_src}/MaterialXFormat/XmlIo.cpp"
        "${_src}/MaterialXFormat/External/PugiXML/pugixml.cpp")
    target_link_libraries(MaterialXFormat PUBLIC MaterialXCore)
    # Its PugiXML is private to it (only XmlIo.cpp includes it) but a different release from the pugixml vcpkg gives assimp: a
    # binary linking both (the renderer library with assimp, since OP9.4) gets duplicate pugi:: symbols. Renaming the namespace
    # in MaterialXFormat's own translation units keeps the two apart.
    target_compile_definitions(MaterialXFormat PRIVATE pugi=MaterialX_pugi)

    foreach(_target MaterialXCore MaterialXFormat)
        set_target_properties(${_target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON FOLDER "ThirdParty/MaterialX")
        # Third-party code: no warnings, whatever the host's flags (SARP's clang++ build adds -Werror to everything).
        if(MSVC)
            target_compile_options(${_target} PRIVATE /W0 /WX-)
        else()
            target_compile_options(${_target} PRIVATE -w -Wno-error)
        endif()
    endforeach()
    add_library(MaterialX::MaterialXCore ALIAS MaterialXCore)
    add_library(MaterialX::MaterialXFormat ALIAS MaterialXFormat)
    set_target_properties(MaterialXCore PROPERTIES MATERIALX_LIBRARIES_DIR "${materialx_dir}/libraries")
endfunction()
