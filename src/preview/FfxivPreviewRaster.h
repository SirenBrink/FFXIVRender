// Adapted from this project's OptiScaler implementation (GPL-3.0).
#pragma once
namespace FfxivPreviewRaster {
// The five opaque and five semitransparent G-buffer attachments belong to
// the same raster cycle. A material may bind any one of them as RTV0.
inline bool Geometry(bool previewDepth,bool enabled,int colourEntry){
    return previewDepth && enabled && colourEntry>=8 && colourEntry<=17;
}
inline bool Mesh(bool previewDepth,bool enabled,bool inputLayout){
    return previewDepth && enabled && inputLayout;
}
inline bool DepthPrepass(bool previewDepth,bool enabled,unsigned /*cameraBytes*/,int colourEntry,bool depthWrites=false){
    return previewDepth && enabled && depthWrites && !(colourEntry>=8 && colourEntry<=17);
}
// A clear only establishes the resource's lifetime. It does not establish
// that its depth-producing draw was intercepted (it may be deferred/native).
// Choose one offset at the start of the cycle; never turn jitter on halfway
// through a preview after some geometry already used native raster positions.
inline bool CanJitter(bool requested,bool historyReady,bool freshDepth,bool startsWithDepthWriter){
    return requested && historyReady && freshDepth && startsWithDepthWriter;
}
}
