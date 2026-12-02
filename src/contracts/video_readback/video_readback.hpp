#pragma once

#include "contracts/media/media_types.hpp"

#include <expected>

namespace semi::contracts::video_readback {

enum class ReadbackOperation : std::uint8_t {
    Validate,
    Allocate,
    CreateStaging,
    Map,
};

struct ReadbackError {
    ReadbackOperation operation = ReadbackOperation::Validate;
    std::int32_t native_code = 0; // Backend-specific; zero if no native call failed.
    std::string message;
};

// Synchronous, sequential-use resource transfer. The caller retains input for
// the entire call. Success owns independent CPU storage, exposes
// CpuVideoFrameResource, and preserves format and visible dimensions.
// No conversion, timestamps, generation or playback policy belongs here.
class VideoReadback {
public:
    virtual ~VideoReadback() = default;

    [[nodiscard]] virtual std::expected<std::unique_ptr<const media::VideoFrameBuffer>, ReadbackError>
    readback_to_cpu_frame(const media::VideoFrameBuffer& input) = 0;

    // Writes visible RGBA8 rows into caller-owned storage.
    [[nodiscard]] virtual std::expected<void, ReadbackError>
    readback_rgba_into(const media::VideoFrameBuffer&, std::span<std::byte>, std::uint32_t) {
        return std::unexpected(ReadbackError{ReadbackOperation::Validate, 0, "packed RGBA readback is unsupported"});
    }
};

} // namespace semi::contracts::video_readback
