#pragma once

namespace br::extensions {

// The dynamic wind field's resources, as its producer (the ProceduralWind plugin) registers them in a frame graph, for
// consumers that must not depend on that plugin (strand hair): a consumer looks them up by name (and finds none when the
// producer is not in the graph) and reads them through shaders/include/dynamicWindShared.hlsli, which holds the frame
// state's layout (DynamicWindFrameGPU), the field's sampling in Skyrim and renderer space, and the gust every consumer
// shares (DynamicWindGust). The frame state is one DynamicWindFrameGPU row; the slices are the two bracketing directions of
// the field, read through the descriptors the frame state names.
inline constexpr const char* DynamicWindFieldSlice0ResourceName = "Builtin::DynamicWind::FieldSlice0";
inline constexpr const char* DynamicWindFieldSlice1ResourceName = "Builtin::DynamicWind::FieldSlice1";
inline constexpr const char* DynamicWindFrameStateResourceName = "Builtin::DynamicWind::FrameState";

} // namespace br::extensions
