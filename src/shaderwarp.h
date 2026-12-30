#pragma once
// Software Frame Warp: the same contract as Latewarp (see latewarp.h), done with a D3D12 compute shader instead of
// NVIDIA's runtime (nvngx_latewarp.dll). Used when the NVIDIA runtime is not usable on this machine or GPU.
//
// What it does per pixel, from the same inputs (rendered picture, depth, rendered and target cameras):
//   1. take the output pixel's view ray in the target camera,
//   2. find the pixel of the rendered picture that shows the same world point (reprojection through depth),
//   3. sample that pixel; pixels the warp cannot reach (holes: off the rendered picture, behind the camera, or where
//      the rendered depth there is not the surface the ray meets) keep the picture's own pixel at its own place, and
//      pixels next to a hole fall back to it at random (dithered) so the seam is scattered,
//   4. leave pixels marked in the mask where they are,
//   5. lay the HUD back on with the same formula the runtime is given:
//        out = backbuffer(here) + (colour(warped) - colour(here)) * (1 - ui.alpha(here)).
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>

struct WarpInputs;

class ShaderWarp {
public:
    ShaderWarp();
    ~ShaderWarp();
    // Makes the pipeline ready for `device`. Called again after releaseFeature (same device) or with another
    // device, it builds again; a device that failed once is not tried again until releaseFeature.
    bool init(ID3D12Device* device, const std::wstring& logDir);
    bool evaluate(ID3D12GraphicsCommandList* list, const WarpInputs& in);
    // Drops the pipeline, descriptor heap and camera buffers (the caller must make sure the GPU is idle). They are
    // built again by the next evaluate, or by init, for the same device; also called by Latewarp::releaseFeature.
    void releaseFeature();
    // Drops them and forgets the device: called when the device is being destroyed.
    void releaseDevice();
    bool ready() const { return ready_; }
    const std::string& status() const { return status_; }

private:
    bool build();
    void drop();
    ID3D12Device* device_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> signature_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> tile_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> upload_;
    uint8_t* upload_map_ = nullptr;
    uint32_t slot_ = 0, seed_ = 0;
    bool tried_ = false, ready_ = false;
    std::string status_ = "not initialised";
};
