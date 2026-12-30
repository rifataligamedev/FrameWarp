#pragma once
// Thin wrapper around NVIDIA Reflex 2 Frame Warp ("Latewarp"), called directly through NGX on D3D12.
// (From reflex2-warp-lab, cut down to what the add-on uses.)
//
// Frame Warp ships as nvngx_latewarp.dll and is NGX feature id 15 (NVSDK_NGX_Feature_Reserved15).
// The parameter names are the ones the runtime itself looks up.
//
// Matrices are 16 floats, row-major, row-vector convention:
//   clip = worldPos * WorldToView * ViewToClip
#include <d3d12.h>
#include <cstdint>
#include <string>
#include "shaderwarp.h"

struct NVSDK_NGX_Parameter;
struct NVSDK_NGX_Handle;

// Optional motion-vector inputs for the software warp's extra-layer RG-MC path. decode: 0 off, 1 pixel-space buffer
// (pixels = raw), 2 normalised buffer (pixels = raw * extent / 2, y flipped to screen down). flags bit 0 jittered,
// bit 1 camera_motion_included. rotation is row-major R_prev^T * R_cur for a row view ray; proj is
// {view_to_clip[0], view_to_clip[5]}. alpha is dt / T_game, already clamped and checked by the caller.
struct MotionWarpConstants {
    uint32_t decode = 0, flags = 0;
    float width = 0, height = 0;
    float invalid = 0;
    float jitterDelta[2] = {};
    float rotation[16] = {};
    float proj[2] = {};
    float alpha = 0;
};

struct WarpInputs {
    // Inputs must be in NON_PIXEL_SHADER_RESOURCE, output in UNORDERED_ACCESS.
    ID3D12Resource* colour = nullptr;  // the picture to warp
    ID3D12Resource* depth = nullptr;   // device depth (red channel is read raw)
    ID3D12Resource* output = nullptr;  // warped result
    // Optional, both or neither: the picture with the HUD on it and the HUD's own colour and alpha (the same size as
    // `colour`, which is then the picture without the HUD). The runtime then leaves the HUD where it is:
    //   out = backbuffer(here) + (colour(warped from) - colour(here)) * (1 - ui.alpha(here))
    ID3D12Resource* backbuffer = nullptr;
    ID3D12Resource* uiColorAlpha = nullptr;
    // Optional, only for the software warp, with `backbuffer`/`uiColorAlpha`: `colour` is the game's own frame and
    // still holds the HUD's pixels where the mask (uiColorAlpha's alpha) is set - the add-on's HUD-holding path,
    // which has no HUD-free picture. The shader warp then never samples a marked texel: output where the mark is set
    // is the game's pixel as drawn, the bicubic leaves marked texels out and scales the rest to sum to one, and a
    // pixel whose source is marked keeps the game's own pixel at its own place (see the shader warp).
    bool hudInColour = false;
    // Optional: red above zero marks a pixel the runtime is to leave where it is (Latewarp.NoWarpMask), and the part
    // of that texture that covers the picture.
    ID3D12Resource* noWarpMask = nullptr;
    uint32_t maskWidth = 0, maskHeight = 0;
    uint32_t width = 0, height = 0;            // picture and output
    uint32_t depthWidth = 0, depthHeight = 0;  // the part of the depth texture that holds the frame
    bool depthInverted = false;
    // "rendered" = the camera the picture was drawn with, "target" = the camera to warp to.
    const float* renderedWorldToView = nullptr;
    const float* renderedViewToClip = nullptr;
    const float* targetWorldToView = nullptr;
    const float* targetViewToClip = nullptr;
    // True when the target camera is the rendered camera turned on the spot (both at the same place, as in the
    // fallback for games without Streamline): the software warp then maps each pixel's direction in one step and
    // needs no depth (it may be null). NVIDIA's runtime is not told: a rotation-only warp without depth always goes
    // to the software warp, even when the runtime is available. Both projections must be the usual perspective
    // with clip[11] = 1 (as the fallback's are).
    bool rotationOnly = false;
    // Optional: a 128-byte buffer (Latewarp.MatrixBuffer) the card reads the two cameras from when it runs the warp,
    // in place of the four pointers above: write it with buildMatrixBuffer(), as late as you like.
    ID3D12Resource* matrixBuffer = nullptr;
    // Optional, software warp only (extra-layer pictures, setting ExtraMotionAware): the copied motion-vector texture
    // and the add-on-owned tile buffer. motion.decode == 0 or motionVectors == nullptr leaves today's path unchanged.
    ID3D12Resource* motionVectors = nullptr;
    ID3D12Resource* motionTiles = nullptr;
    MotionWarpConstants motion = {};
};

class Latewarp {
public:
    // featureDir: folder that contains nvngx_latewarp.dll. logDir: writable folder for NGX logs.
    bool init(ID3D12Device* device, const std::wstring& featureDir, const std::wstring& logDir);
    // Records one evaluation into `list`. NGX replaces the descriptor heaps on the command list.
    bool evaluate(ID3D12GraphicsCommandList* list, const WarpInputs& in);
    void releaseFeature();  // caller must make sure the GPU is idle
    // Lets go of everything made on the device (NVIDIA's feature and the shader warp's pipeline) and forgets it:
    // call when the device is being destroyed. init() with a new device does the same by itself.
    void releaseDevice();
    // The 32 floats of Latewarp.MatrixBuffer: [0..15] M = target clip -> rendered clip, [16..31] inverse(M).
    static void buildMatrixBuffer(float out[32], const float* targetWorldToView, const float* targetViewToClip,
                                  const float* renderedWorldToView, const float* renderedViewToClip);

    // True when either NVIDIA's runtime or the software (shader) warp can run here.
    bool ready() const { return supported_ || software_.ready(); }
    // True while NVIDIA's own feature is the one running; false when the add-on's shader warp is used instead.
    bool ngx_in_use() const { return supported_; }
    bool tried() const { return tried_; }
    const std::string& status() const { return supported_ ? status_ : software_.status(); }
    uint32_t lastResult() const { return lastResult_; }

private:
    bool check(uint32_t result, const char* what);
    void initNgx(const std::wstring& featureDir, const std::wstring& logDir);
    ShaderWarp software_;  // used when NVIDIA's runtime is not usable on this GPU
    ID3D12Device* device_ = nullptr;
    NVSDK_NGX_Parameter* params_ = nullptr;
    NVSDK_NGX_Handle* feature_ = nullptr;
    uint32_t width_ = 0, height_ = 0, frameId_ = 0, lastResult_ = 0;
    bool tried_ = false, supported_ = false, said_unusable_ = false;
    float mats_[4][16] = {};
    std::string status_ = "not initialised";
};

void logf(const char* fmt, ...);
