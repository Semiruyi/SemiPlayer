#include "ioc/ioc_container.hpp"

#include "application/api_layer.hpp"
#include "domain/resource/audio_frame_store/audio_frame_store.hpp"
#include "domain/resource/audio_packet_queue/audio_packet_queue.hpp"
#include "domain/resource/generation/generation.hpp"
#include "domain/resource/video_rendered_store/video_rendered_store.hpp"
#include "domain/resource/video_frame_store/video_frame_store.hpp"
#include "domain/resource/video_packet_queue/video_packet_queue.hpp"
#include "domain/worker/audio_decoder/default_audio_decoder.hpp"
#include "domain/worker/audio_output/default_audio_output.hpp"
#include "domain/worker/audio_resampler/default_audio_resampler.hpp"
#include "domain/worker/demuxer/default_demuxer.hpp"
#include "domain/worker/video_decoder/default_video_decoder.hpp"
#include "domain/worker/video_renderer/default_video_renderer.hpp"
#include "domain/worker/video_sync/default_video_sync.hpp"
#include "domain/worker/video_sync/video_sync_metrics.hpp"
#include "infrastructure/audio_output/miniaudio_audio_output_backend.hpp"
#include "infrastructure/audio_output/null_audio_output_backend.hpp"
#include "infrastructure/ffmpeg/audio_decoder/ffmpeg_audio_decoder_backend.hpp"
#include "infrastructure/ffmpeg/audio_resampler/ffmpeg_audio_resampler_backend.hpp"
#include "infrastructure/ffmpeg/demuxer/ffmpeg_demuxer_backend.hpp"
#include "infrastructure/ffmpeg/hardware_decode/ffmpeg_hardware_decode.hpp"
#include "infrastructure/ffmpeg/video_decoder/ffmpeg_video_decoder_backend.hpp"
#include "infrastructure/ffmpeg/video_renderer/ffmpeg_video_renderer_backend.hpp"
#include "infrastructure/log/log.hpp"
#include "infrastructure/gpu/gpu_device_manager.hpp"
#include "infrastructure/gpu/readback/d3d11_video_readback.hpp"
#include "infrastructure/statistics/performance_statistics.hpp"
#include "infrastructure/notifier/default_notifier.hpp"

#if defined(_WIN32)
#include "infrastructure/gpu/d3d11/d3d11_video_conversion.hpp"
#include <cstdlib>
#include <string_view>
#endif

#define SEMI_LOG_TAG "ioc"

namespace semi::ioc {
IoCContainer& IoCContainer::instance() {
    static IoCContainer container;
    return container;
}

bool IoCContainer::assemble() noexcept {
    if (assembled_) {
        SEMI_LOG_INFO("assemble skipped: already assembled");
        return true;
    }

    SEMI_LOG_INFO("assemble begin");
    try {
        auto notifier = std::make_shared<infra::DefaultNotifier>();
        std::shared_ptr<infra::PerformanceStatistics> performance_statistics;
        try {
            performance_statistics = std::make_shared<infra::PerformanceStatistics>(notifier);
        } catch (...) {
            // Optional diagnostics must not prevent player initialization.
            SEMI_LOG_WARN("performance statistics unavailable");
        }
        auto audio_realtime_notifier =
            std::make_shared<contracts::audio_output::AudioOutputRealTimeNotifier>();
        auto generation = std::make_shared<domain::Generation>(notifier);
        auto audio_packet_queue = std::make_shared<domain::AudioPacketQueue>(notifier);
        auto video_packet_queue = std::make_shared<domain::VideoPacketQueue>(notifier);
        auto video_frame_store = std::make_shared<domain::VideoFrameStore>(notifier);
        auto video_rendered_store = std::make_shared<domain::VideoRenderedStore>(notifier);
        auto decoded_audio_frame_store = std::make_shared<domain::AudioFrameStore>(notifier);
        auto playback_audio_frame_store = std::make_shared<domain::AudioFrameStore>(notifier);

        auto demuxer_backend = std::make_shared<infra::ffmpeg::demuxer::FfmpegDemuxerBackend>();
        auto gpu_devices = std::make_shared<infra::gpu::GpuDeviceManager>();
        auto audio_decoder_backend =
            std::make_shared<infra::ffmpeg::audio_decoder::FfmpegAudioDecoderBackend>();
        auto audio_resampler_backend =
            std::make_shared<infra::ffmpeg::audio_resampler::FfmpegAudioResamplerBackend>();
        auto video_decoder_backend =
            std::make_shared<infra::ffmpeg::video_decoder::FfmpegVideoDecoderBackend>(
                infra::ffmpeg::hardware_decode::make_platform_hardware_decode_provider(gpu_devices));
        std::shared_ptr<contracts::video_conversion::VideoConversion> video_conversion;
#if defined(_WIN32)
        const auto* gpu_conversion = std::getenv("SEMI_PLAYER_GPU_CONVERSION");
        if (gpu_conversion && std::string_view(gpu_conversion) == "1") {
            video_conversion = std::make_shared<infra::gpu::D3D11VideoConversion>(gpu_devices);
        }
#endif
        auto video_renderer_backend =
            std::make_shared<infra::ffmpeg::video_renderer::FfmpegVideoRendererBackend>(
                std::make_shared<infra::gpu::D3D11VideoReadback>(notifier), notifier,
                std::move(video_conversion));
#if defined(SEMI_USE_NULL_AUDIO_OUTPUT)
        auto audio_output_backend =
            std::make_shared<infra::audio_output::NullAudioOutputBackend>(audio_realtime_notifier);
#else
        auto audio_output_backend =
            std::make_shared<infra::audio_output::MiniaudioAudioOutputBackend>(
                audio_realtime_notifier);
#endif

        auto demuxer = std::make_shared<domain::DefaultDemuxer>(
            demuxer_backend, audio_packet_queue, notifier, generation, video_packet_queue);
        auto audio_decoder = std::make_shared<domain::DefaultAudioDecoder>(
            audio_packet_queue, decoded_audio_frame_store, audio_decoder_backend, notifier,
            generation);
        auto audio_resampler = std::make_shared<domain::DefaultAudioResampler>(
            decoded_audio_frame_store, playback_audio_frame_store, audio_resampler_backend,
            notifier, generation);
        auto audio_output = std::make_shared<domain::DefaultAudioOutput>(
            playback_audio_frame_store, audio_output_backend, notifier, audio_realtime_notifier,
            generation);
        auto video_decoder = std::make_shared<domain::DefaultVideoDecoder>(
            video_packet_queue, video_frame_store, video_decoder_backend, notifier, generation);
        auto video_renderer = std::make_shared<domain::DefaultVideoRenderer>(
            video_frame_store, video_rendered_store, video_renderer_backend, notifier, generation);
        auto video_sync_metrics = std::make_shared<domain::VideoSyncMetrics>();
        auto video_sync = std::make_shared<domain::DefaultVideoSync>(
            video_rendered_store, audio_output, notifier, generation, video_sync_metrics);

        auto api_layer = std::make_shared<application::ApiLayer>(
            demuxer, audio_decoder, audio_resampler, audio_output, notifier, generation,
            video_decoder, video_renderer, video_sync);
        if (!api_layer->start()) {
            SEMI_LOG_ERROR("ApiLayer start failed");
            return false;
        }
        performance_statistics_ = std::move(performance_statistics);
        gpu_devices_ = std::move(gpu_devices);
        notifier_ = std::move(notifier);
        generation_ = std::move(generation);
        audio_packet_queue_ = std::move(audio_packet_queue);
        decoded_audio_frame_store_ = std::move(decoded_audio_frame_store);
        playback_audio_frame_store_ = std::move(playback_audio_frame_store);
        video_packet_queue_ = std::move(video_packet_queue);
        video_frame_store_ = std::move(video_frame_store);
        video_rendered_store_ = std::move(video_rendered_store);
        demuxer_ = std::move(demuxer);
        audio_decoder_ = std::move(audio_decoder);
        audio_resampler_ = std::move(audio_resampler);
        audio_output_ = std::move(audio_output);
        video_decoder_ = std::move(video_decoder);
        video_renderer_ = std::move(video_renderer);
        video_sync_ = std::move(video_sync);
        api_layer_ = std::move(api_layer);
    } catch (...) {
        SEMI_LOG_ERROR("ApiLayer assemble failed");
        return false;
    }
    assembled_ = true;
    SEMI_LOG_INFO("assemble done");
    return true;
}

bool IoCContainer::dispose() noexcept {
    if (!assembled_) {
        SEMI_LOG_INFO("dispose skipped: not assembled");
        return true;
    }

    SEMI_LOG_INFO("dispose begin");
    // 逆序：依赖者先于被依赖者。ApiLayer 必须先排空其命令线程。
    if (api_layer_ && !api_layer_->stop()) {
        SEMI_LOG_ERROR("ApiLayer stop failed");
        return false;
    }
    api_layer_.reset();
    audio_output_.reset();
    audio_resampler_.reset();
    audio_decoder_.reset();
    video_sync_.reset();
    video_renderer_.reset();
    video_decoder_.reset();
    demuxer_.reset();
    video_packet_queue_.reset();
    video_frame_store_.reset();
    video_rendered_store_.reset();
    playback_audio_frame_store_.reset();
    decoded_audio_frame_store_.reset();
    audio_packet_queue_.reset();
    generation_.reset();
    gpu_devices_.reset();
    // Workers have submitted their final snapshots; drain the file writer.
    performance_statistics_.reset();
    notifier_.reset();
    assembled_ = false;
    SEMI_LOG_INFO("dispose done");
    return true;
}

bool IoCContainer::is_assembled() const noexcept {
    return assembled_;
}

std::shared_ptr<application::ApiLayer> IoCContainer::api_layer() const noexcept {
    return api_layer_;
}

} // namespace semi::ioc
