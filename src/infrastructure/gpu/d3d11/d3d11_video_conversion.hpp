#pragma once

#include "contracts/video_conversion/video_conversion.hpp"

namespace semi::infra::gpu {

class GpuDeviceManager;

class D3D11VideoConversion final : public contracts::video_conversion::VideoConversion {
public:
    explicit D3D11VideoConversion(std::shared_ptr<GpuDeviceManager> devices);
    ~D3D11VideoConversion() override;

    // Converts D3D11 NV12 to RGBA8 on the same device.
    [[nodiscard]] std::expected<std::unique_ptr<const contracts::media::VideoFrameBuffer>,
                                contracts::video_conversion::ConversionError>
    convert(const contracts::media::VideoFrameBuffer& input, contracts::media::VideoPixelFormat output_format,
            std::uint32_t output_width, std::uint32_t output_height) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace semi::infra::gpu
