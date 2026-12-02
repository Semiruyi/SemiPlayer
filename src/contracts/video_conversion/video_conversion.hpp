#pragma once

#include "contracts/media/media_types.hpp"

#include <expected>

namespace semi::contracts::video_conversion {

struct ConversionError {
    std::int32_t native_code = 0;
    std::string message;
};

// Produces an independently owned image on the input device, with the
// requested pixel format and visible dimensions. Unsupported requests fail
// with ConversionError. The consumer may queue work on the same device
// without an intermediate CPU wait.
class VideoConversion {
public:
    virtual ~VideoConversion() = default;
    [[nodiscard]] virtual std::expected<std::unique_ptr<const media::VideoFrameBuffer>, ConversionError>
    convert(const media::VideoFrameBuffer& input, media::VideoPixelFormat output_format,
            std::uint32_t output_width, std::uint32_t output_height) = 0;
};

} // namespace semi::contracts::video_conversion
