#include "infrastructure/gpu/d3d11/d3d11_video_conversion.hpp"
#include "infrastructure/gpu/d3d11/d3d11_device.hpp"
#include "infrastructure/gpu/d3d11/d3d11_video_frame_resource.hpp"

#include <d3d11_1.h>
#include <wrl/client.h>
#include <utility>

namespace semi::infra::gpu {
namespace {
using Microsoft::WRL::ComPtr;
using contracts::media::VideoColorSpace;
using contracts::media::VideoFrameBuffer;
using contracts::media::VideoPixelFormat;
using contracts::video_conversion::ConversionError;

constexpr auto kOutputFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr auto kOutputColor = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

std::unexpected<ConversionError> failure(const char* message, HRESULT code = E_INVALIDARG) {
    return std::unexpected(ConversionError{static_cast<std::int32_t>(code), message});
}

class RgbaTextureFrame final : public VideoFrameBuffer {
public:
    RgbaTextureFrame(std::shared_ptr<D3D11Device> device, ComPtr<ID3D11Texture2D> texture,
                     std::uint32_t width, std::uint32_t height)
        : device_(std::move(device)), texture_(std::move(texture)),
          resource_(device_.get(), texture_.Get(), 0), width_(width), height_(height) {}

    VideoPixelFormat pixel_format() const noexcept override { return VideoPixelFormat::Rgba8; }
    std::uint32_t width() const noexcept override { return width_; }
    std::uint32_t height() const noexcept override { return height_; }
    const contracts::media::VideoFrameResource& resource() const noexcept override { return resource_; }

private:
    std::shared_ptr<D3D11Device> device_;
    ComPtr<ID3D11Texture2D> texture_;
    D3D11VideoFrameResource resource_;
    std::uint32_t width_;
    std::uint32_t height_;
};

struct ProcessorKey {
    const D3D11Device* device;
    UINT input_width;
    UINT input_height;
    UINT visible_width;
    UINT visible_height;
    UINT output_width;
    UINT output_height;
    DXGI_COLOR_SPACE_TYPE color;
    bool operator==(const ProcessorKey&) const = default;
};

struct Processor {
    ProcessorKey key;
    std::shared_ptr<D3D11Device> device;
    ComPtr<ID3D11VideoDevice> video_device;
    ComPtr<ID3D11VideoContext1> context;
    ComPtr<ID3D11VideoProcessorEnumerator1> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
};

std::expected<Processor, ConversionError> create_processor(
    ProcessorKey key, const std::shared_ptr<D3D11Device>& device) {
    Processor result{};
    result.key = key;
    result.device = device;
    auto status = device->native_device()->QueryInterface(
        IID_PPV_ARGS(result.video_device.GetAddressOf()));
    if (FAILED(status)) return failure("cannot acquire D3D11 video device", status);
    status = device->native_context()->QueryInterface(IID_PPV_ARGS(result.context.GetAddressOf()));
    if (FAILED(status)) return failure("cannot acquire D3D11 video context 1", status);

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    // Required nominal rate for a progressive, one-input/one-output blit.
    desc.InputFrameRate = {60, 1};
    desc.OutputFrameRate = desc.InputFrameRate;
    desc.InputWidth = key.input_width;
    desc.InputHeight = key.input_height;
    desc.OutputWidth = key.output_width;
    desc.OutputHeight = key.output_height;
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    status = result.video_device->CreateVideoProcessorEnumerator(&desc, enumerator.GetAddressOf());
    if (FAILED(status)) return failure("cannot create D3D11 video processor enumerator", status);
    status = enumerator.As(&result.enumerator);
    if (FAILED(status)) return failure("D3D11 format conversion query is unavailable", status);
    BOOL supported = FALSE;
    status = result.enumerator->CheckVideoProcessorFormatConversion(
        DXGI_FORMAT_NV12, key.color, kOutputFormat, kOutputColor, &supported);
    if (FAILED(status)) return failure("D3D11 conversion capability query failed", status);
    if (!supported) return failure("D3D11 driver does not support this NV12 to RGBA conversion", E_NOTIMPL);
    status = result.video_device->CreateVideoProcessor(result.enumerator.Get(), 0,
                                                       result.processor.GetAddressOf());
    if (FAILED(status)) return failure("cannot create D3D11 video processor", status);

    const RECT src{0, 0, static_cast<LONG>(key.visible_width), static_cast<LONG>(key.visible_height)};
    const RECT dst{0, 0, static_cast<LONG>(key.output_width), static_cast<LONG>(key.output_height)};
    auto* context = result.context.Get();
    auto* processor = result.processor.Get();
    context->VideoProcessorSetStreamFrameFormat(processor, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    context->VideoProcessorSetStreamAutoProcessingMode(processor, 0, FALSE);
    context->VideoProcessorSetStreamColorSpace1(processor, 0, key.color);
    context->VideoProcessorSetOutputColorSpace1(processor, kOutputColor);
    context->VideoProcessorSetStreamSourceRect(processor, 0, TRUE, &src);
    context->VideoProcessorSetStreamDestRect(processor, 0, TRUE, &dst);
    context->VideoProcessorSetOutputTargetRect(processor, TRUE, &dst);
    context->VideoProcessorSetOutputAlphaFillMode(processor, D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE, 0);
    return result;
}
} // namespace

struct D3D11VideoConversion::Impl {
    explicit Impl(std::shared_ptr<GpuDeviceManager> manager) : devices(std::move(manager)) {}
    std::shared_ptr<GpuDeviceManager> devices;
    std::optional<Processor> processor;
};

D3D11VideoConversion::D3D11VideoConversion(std::shared_ptr<GpuDeviceManager> devices)
    : impl_(std::make_unique<Impl>(std::move(devices))) {}

D3D11VideoConversion::~D3D11VideoConversion() = default;

std::expected<std::unique_ptr<const VideoFrameBuffer>, ConversionError>
D3D11VideoConversion::convert(const VideoFrameBuffer& input, VideoPixelFormat output_format,
                              std::uint32_t width, std::uint32_t height) {
    if (output_format != VideoPixelFormat::Rgba8) {
        return failure("D3D11 video conversion supports only RGBA8 output", E_NOTIMPL);
    }
    const auto* src = contracts::media::resource_as<D3D11VideoFrameResource>(input);
    if (!src || !src->device || !src->texture || input.pixel_format() != VideoPixelFormat::Nv12) {
        return failure("D3D11 video conversion requires a D3D11 NV12 frame");
    }
    DXGI_COLOR_SPACE_TYPE color;
    switch (input.color_space()) {
    case VideoColorSpace::Unspecified:
    case VideoColorSpace::Bt601Limited: color = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601; break;
    case VideoColorSpace::Bt601Full: color = DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601; break;
    case VideoColorSpace::Bt709Limited: color = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709; break;
    case VideoColorSpace::Bt709Full: color = DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709; break;
    default: return failure("D3D11 video conversion requires SDR BT.601 or BT.709", E_NOTIMPL);
    }
    const auto device = impl_->devices->acquire_d3d11();
    if (!device) return std::unexpected(ConversionError{device.error().native_code, device.error().message});
    if (device->get() != src->device) return failure("D3D11 frame belongs to a different device");
    auto* native = (*device)->native_device();
    D3D11_TEXTURE2D_DESC layout{};
    src->texture->GetDesc(&layout);
    ComPtr<ID3D11Device> texture_device;
    src->texture->GetDevice(texture_device.GetAddressOf());
    constexpr auto kMaxSize = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (texture_device.Get() != native || layout.Format != DXGI_FORMAT_NV12 ||
        layout.MipLevels != 1 || layout.SampleDesc.Count != 1 ||
        layout.Usage != D3D11_USAGE_DEFAULT || src->array_slice >= layout.ArraySize ||
        input.width() == 0 || input.height() == 0 ||
        input.width() > layout.Width || input.height() > layout.Height ||
        width == 0 || height == 0 || width > kMaxSize || height > kMaxSize) {
        return failure("invalid D3D11 conversion texture layout or dimensions");
    }
    const ProcessorKey key{src->device, layout.Width, layout.Height, input.width(), input.height(),
                           width, height, color};
    auto lock = (*device)->lock_context();
    if (!impl_->processor || impl_->processor->key != key) {
        auto processor = create_processor(key, *device);
        if (!processor) return std::unexpected(std::move(processor.error()));
        impl_->processor = std::move(*processor);
    }
    auto& state = *impl_->processor;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_view_desc{};
    input_view_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    input_view_desc.Texture2D.ArraySlice = src->array_slice;
    ComPtr<ID3D11VideoProcessorInputView> input_view;
    auto status = state.video_device->CreateVideoProcessorInputView(
        src->texture, state.enumerator.Get(), &input_view_desc, input_view.GetAddressOf());
    if (FAILED(status)) return failure("cannot create D3D11 video processor input view", status);

    D3D11_TEXTURE2D_DESC output_desc{};
    output_desc.Width = width;
    output_desc.Height = height;
    output_desc.MipLevels = 1;
    output_desc.ArraySize = 1;
    output_desc.Format = kOutputFormat;
    output_desc.SampleDesc.Count = 1;
    output_desc.Usage = D3D11_USAGE_DEFAULT;
    output_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> texture;
    status = native->CreateTexture2D(&output_desc, nullptr, texture.GetAddressOf());
    if (FAILED(status)) return failure("cannot create D3D11 RGBA texture", status);
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_view_desc{};
    output_view_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> output_view;
    status = state.video_device->CreateVideoProcessorOutputView(
        texture.Get(), state.enumerator.Get(), &output_view_desc, output_view.GetAddressOf());
    if (FAILED(status)) return failure("cannot create D3D11 video processor output view", status);

    auto output = std::make_unique<RgbaTextureFrame>(*device, std::move(texture), width, height);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    status = state.context->VideoProcessorBlt(state.processor.Get(), output_view.Get(), 0, 1, &stream);
    if (FAILED(status)) return failure("D3D11 VideoProcessorBlt failed", status);
    return output;
}

} // namespace semi::infra::gpu
