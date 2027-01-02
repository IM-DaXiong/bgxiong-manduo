#include "MonitorReader.h"
#include "domain/SpeedMap.h"
#include "common/PathUtf8.h"
#include "ProxyFrame.h"
#include <QCache>
#include <QPainter>
#include <QSemaphore>
#include <QThreadPool>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
#include <mutex>
#include <vector>
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

namespace manduo::media {
// Only probe a device for eligible local video in the active preview.
// A failed device or stream stays on the software path for this graph.
struct MonitorReader::Device {
    AVBufferRef* ref{};
    bool attempted=false;
    std::shared_ptr<AVBufferRef> cuda;
    bool triedCuda=false;
    ~Device() { av_buffer_unref(&ref); }
    AVBufferRef* acquireCuda() {
        // Creating a context for each refill can stall the graphics queue.
        // Share only the device. Packets, surfaces and codecs stay private.
        if (!triedCuda) {
            triedCuda=true;
            static std::mutex guard;
            static std::weak_ptr<AVBufferRef> active;
            std::lock_guard lock(guard);
            cuda=active.lock();
            if (!cuda) {
                AVBufferRef* device=nullptr;
                if (av_hwdevice_ctx_create(&device,AV_HWDEVICE_TYPE_CUDA,nullptr,nullptr,0)>=0) {
                    cuda.reset(device,[](AVBufferRef* p){av_buffer_unref(&p);});
                    active=cuda;
                }
            }
        }
        return cuda?av_buffer_ref(cuda.get()):nullptr;
    }
    AVBufferRef* acquire(const AVCodec* codec) {
#ifdef _WIN32
        for (int i=0;const auto* config=avcodec_get_hw_config(codec,i);++i) {
            if (config->device_type!=AV_HWDEVICE_TYPE_D3D11VA ||
                !(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) continue;
            if (!attempted) {
                attempted=true;
                av_hwdevice_ctx_create(&ref,config->device_type,nullptr,nullptr,0);
            }
            return ref?av_buffer_ref(ref):nullptr;
        }
#endif
        return nullptr;
    }
};

// Transport needs only geometry and timing. For an indexed CFR movie
// these can be verified without opening a decoder on the UI thread.
// The actual reader still checks decoded format, orientation and PTS.
std::optional<SourceInfo> MonitorReader::indexedTiming(const std::filesystem::path& file) {
    if (file.empty()) return {};
    AVFormatContext* raw=nullptr;
    AVDictionary* opts=nullptr;
    av_dict_set(&opts,"protocol_whitelist","file",0);
    const int result=avformat_open_input(&raw,pathToUtf8(file).c_str(),nullptr,&opts);
    av_dict_free(&opts);
    if (result<0) return {};
    auto close=[](AVFormatContext* p){avformat_close_input(&p);};
    std::unique_ptr<AVFormatContext,decltype(close)> input(raw,close);
    if (raw->iformat!=av_find_input_format("mov")) return {};
    AVStream* stream=nullptr;
    for (unsigned n=0;n<raw->nb_streams;++n) {
        auto* s=raw->streams[n];
        if (s->codecpar->codec_type!=AVMEDIA_TYPE_VIDEO) continue;
        if (stream || s->disposition & AV_DISPOSITION_ATTACHED_PIC) return {};
        stream=s;
    }
    if (!stream || stream->start_time!=0 || stream->nb_frames<2 || stream->nb_frames>120000 ||
        stream->duration<=0 || stream->time_base.num<=0 || stream->time_base.den<=0 ||
        avformat_index_get_entries_count(stream)!=stream->nb_frames) return {};
    const auto* p=stream->codecpar;
    const auto rate=stream->avg_frame_rate;
    if (std::max(p->width,p->height)<3840 || !supportsSize(p->width,p->height) ||
        (p->codec_id!=AV_CODEC_ID_HEVC && p->codec_id!=AV_CODEC_ID_H264) ||
        !p->extradata_size || rate.num<=0 || rate.den<=0 || av_q2d(rate)>240 ||
        (stream->r_frame_rate.num && av_cmp_q(rate,stream->r_frame_rate)!=0) ||
        av_rescale_q(stream->nb_frames,av_inv_q(rate),stream->time_base)!=stream->duration) return {};
    const auto* first=avformat_index_get_entry(stream,0);
    if (!first || first->timestamp==AV_NOPTS_VALUE) return {};
    for (int n=1;n<stream->nb_frames;++n) {
        const auto* e=avformat_index_get_entry(stream,n);
        if (!e || av_sat_sub64(e->timestamp,first->timestamp)!=av_rescale_q(n,av_inv_q(rate),stream->time_base))
            return {};
    }
    SourceInfo info;
    info.video=true;
    info.frames=int(stream->nb_frames);
    info.timeBase={stream->time_base.num,stream->time_base.den};
    info.fps={rate.num,rate.den};
    info.width=p->width; info.height=p->height;
    return info;
}

bool MonitorReader::supportsSize(int width,int height) {
    return width>0 && height>0 && std::max(width,height)>=1280 && int64_t(width)*height<=4096*2160;
}

// A history belongs to one source selection. Retain the NV12 downloads
// themselves, never GPU surfaces, scaled previews or composited pictures.
// The interactive decoder holds a reference only while converting a hit.
struct MonitorReader::History {
    using Frame=std::shared_ptr<AVFrame>;
    struct Item { int index=-1; Frame frame; };
    std::mutex mutex;
    std::vector<Item> window;
    // A seek outside the downloaded pictures otherwise pays for opening
    // the container, stream analysis and worker creation on mouse release.
    std::atomic_bool preparing{};
    std::unique_ptr<Reader> seekReader;
    Frame lookup(int n) {
        std::lock_guard lock(mutex);
        if (window.empty()) return {};
        auto& item=window[size_t(n)%window.size()];
        return item.index==n ? item.frame : Frame{};
    }
    void remember(int n,AVFrame*& picture) {
        if (!picture || picture->format!=AV_PIX_FMT_NV12 || !picture->buf[0]) return;
        std::lock_guard lock(mutex);
        if (window.empty()) {
            const size_t bytes=picture->buf[0]->size;
            if (!bytes || bytes>32*1024*1024) return;
            window.resize(std::min<size_t>(128,1536ull*1024*1024/bytes));
        }
        auto& item=window[size_t(n)%window.size()];
        auto* next=av_frame_alloc();
        if (!next) return;
        if (item.frame && item.frame.use_count()==1 && item.frame->width==picture->width &&
            item.frame->height==picture->height) av_frame_move_ref(next,item.frame.get());
        item.frame.reset(picture,[](AVFrame* p){av_frame_free(&p);});
        picture=next;
        item.index=n;
    }
};

std::shared_ptr<MonitorReader::History> MonitorReader::makeHistory() {
    return std::make_shared<History>();
}

struct MonitorReader::Reader {
    std::filesystem::path path;
    AVFormatContext* input{};
    AVCodecContext* codec{};
    AVStream* stream{};
    AVPacket* packet{};
    AVFrame* transfer{};
    QSize decodedSize;
    SwsContext* scaler{};
    std::array<SwsContext*,9> bands{};
    QImage seam;
    AVPixelFormat packedFormat=AV_PIX_FMT_NONE;
    bool packedFull=false;
    QSize scaledSize;
    AVPixelFormat scaledFormat=AV_PIX_FMT_NONE;
    bool scaledFull=false;
    Rational rate{};
    // Reference the decoder's buffers. Keep the neighbouring pictures native
    // so release and small backwards steps do not require a second GOP seek.
    std::vector<AVFrame*> recent;
    size_t tail=0;
    int64_t last=-1;
    bool draining=false,needSeek=false;
    bool longAvc=false,threadedSeek=false;
    std::array<std::pair<int,QImage>,2> full;
    // Key by original source frame, before transitions or overlays. Never
    // return a draft for a full-resolution request. Costs are in KiB.
    QCache<int,QImage> drafts{64*1024};
    int writeSlot=0;
    ~Reader() {
        for (auto& f:recent) av_frame_free(&f);
        av_packet_free(&packet);
        av_frame_free(&transfer);
        avcodec_free_context(&codec);
        avformat_close_input(&input);
        sws_freeContext(scaler);
        for (auto* band:bands) sws_freeContext(band);
    }
    bool open(const std::filesystem::path& file, Rational fps, Device* device, bool preview=false, bool native=false) {
        path=file;
        rate=fps;
        if (avformat_open_input(&input,pathToUtf8(file).c_str(),nullptr,nullptr)<0) return false;
        // On AVC MP4 the sample tables and SPS already carry timing,
        // geometry and colour. Do not software-decode the opening GOP in
        // the discovery codec before opening the actual preview decoder.
        bool headersOnly=false;
        if (preview && input->nb_streams && input->iformat &&
            std::strstr(input->iformat->name,"mp4")) {
            const auto* p=input->streams[0]->codecpar;
            headersOnly=p->codec_id==AV_CODEC_ID_H264 && p->extradata_size>4 &&
                p->extradata[0]==1 && p->extradata[1]==AV_PROFILE_H264_HIGH &&
                std::max(p->width,p->height)>=3840 && p->color_range==AVCOL_RANGE_MPEG;
        }
        std::vector<AVDictionary*> opts(headersOnly?input->nb_streams:0,nullptr);
        if (headersOnly) av_dict_set(&opts[0],"skip_frame","all",0);
        const int rc=avformat_find_stream_info(input,headersOnly?opts.data():nullptr);
        for (auto& item:opts) av_dict_free(&item);
        if (rc<0) return false;
        for (unsigned i=0;i<input->nb_streams;++i) {
            auto* s=input->streams[i];
            if (s->codecpar->codec_type!=AVMEDIA_TYPE_VIDEO) continue;
            if (stream || (s->disposition & AV_DISPOSITION_ATTACHED_PIC)) return false;
            stream=s;
        }
        if (!stream || stream->start_time!=0 || fps.num<=0 || fps.den<=0 ||
            av_cmp_q(stream->avg_frame_rate,stream->r_frame_rate)!=0 ||
            av_cmp_q(stream->avg_frame_rate,{int(fps.num),int(fps.den)})!=0) return false;
        const auto* p=stream->codecpar;
        const auto aspect=av_guess_sample_aspect_ratio(input,stream,nullptr);
        if (!supportsSize(p->width,p->height) ||
            (aspect.num && aspect.num!=aspect.den) ||
            av_packet_side_data_get(p->coded_side_data,p->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX) ||
            (p->codec_id!=AV_CODEC_ID_H264 && p->codec_id!=AV_CODEC_ID_HEVC) ||
            (p->format!=AV_PIX_FMT_YUV420P && p->format!=AV_PIX_FMT_YUV420P10LE &&
             p->format!=AV_PIX_FMT_YUVJ420P &&
             !(headersOnly && p->format==AV_PIX_FMT_NONE && p->profile==AV_PROFILE_H264_HIGH)) ||
            p->color_trc==AVCOL_TRC_SMPTE2084 || p->color_trc==AVCOL_TRC_ARIB_STD_B67 ||
            (p->color_space!=AVCOL_SPC_UNSPECIFIED && p->color_space!=AVCOL_SPC_BT709)) return false;
        decodedSize=QSize(p->width,p->height);
        const bool large=std::max(p->width,p->height)>=3840;
        auto* decoder=avcodec_find_decoder(p->codec_id);
        if (!decoder) return false;
        // CUVID scales on the decoder before a host transfer. Use only
        // for progressive material with a representable chroma grid.
        const auto resized=decodedSize.scaled(960,960,Qt::KeepAspectRatio);
        const auto* cuvid=large && device && (preview || p->codec_id==AV_CODEC_ID_HEVC) &&
            p->format!=AV_PIX_FMT_YUVJ420P &&
            (p->field_order==AV_FIELD_PROGRESSIVE || p->field_order==AV_FIELD_UNKNOWN) &&
            (!preview || !(resized.width()%2 || resized.height()%2)) ?
            avcodec_find_decoder_by_name(p->codec_id==AV_CODEC_ID_H264?"h264_cuvid":"hevc_cuvid") : nullptr;
        // Native HW acceleration keeps reference pictures on the decoder.
        // Download only the requested picture on a long random seek.
        const bool hwNative=large && native && device
            && p->format!=AV_PIX_FMT_YUVJ420P;
        auto* gpu=(cuvid || hwNative)?device->acquireCuda():nullptr;
        if (gpu && !hwNative) decoder=cuvid;
        codec=avcodec_alloc_context3(decoder);
        if (!codec) {av_buffer_unref(&gpu);return false;}
        codec->hw_device_ctx=gpu;
        if (avcodec_parameters_to_context(codec,p)<0) return false;
        codec->pkt_timebase=stream->time_base;
        codec->thread_count=std::clamp(int(std::thread::hardware_concurrency()/2),2,12);
        // Keep 4K's five native surfaces. HD timeline drags often reverse inside
        // a long GOP. Retain decoded neighbours on the CPU, without copying or
        // scaling skipped pictures, within about one 8-bit 4K window per file.
        int count=5;
        if (!large) {
            const int64_t bytes=int64_t((p->width+63)&~63)*((p->height+63)&~63)*
                                (p->format==AV_PIX_FMT_YUV420P10LE?6:3)/2;
            count=std::clamp(int((64*1024*1024)/bytes),5,48);
        }
        recent.resize(count);
        // Long-GOP 8-bit AVC on many-core CPUs can decode forward to a
        // scrub target faster than a native-surface decoder with readback.
        const bool threadedAvc=p->codec_id==AV_CODEC_ID_H264 &&
                               p->format==AV_PIX_FMT_YUV420P && codec->thread_count>=8;
        threadedSeek=large && threadedAvc && !gpu;
        if (gpu) {
            codec->thread_count=1;
            if (hwNative) codec->extra_hw_frames=int(recent.size())+1;
            transfer=av_frame_alloc();
            if (!transfer) return false;
            if (preview) {
                decodedSize=resized;
                auto geometry=std::to_string(resized.width())+"x"+std::to_string(resized.height());
                if (av_opt_set(codec->priv_data,"resize",geometry.c_str(),0)<0) return false;
            }
            codec->get_format=[](AVCodecContext*,const AVPixelFormat* choices) {
                for (auto* p=choices;*p!=AV_PIX_FMT_NONE;++p)
                    if (*p==AV_PIX_FMT_CUDA) return *p;
                return AV_PIX_FMT_NONE;
            };
        } else if (!preview && large && !threadedAvc && p->format!=AV_PIX_FMT_YUVJ420P &&
            device && (codec->hw_device_ctx=device->acquire(decoder))) {
            codec->thread_count=1;
            codec->extra_hw_frames=int(recent.size())+1;
            codec->get_format=[](AVCodecContext*,const AVPixelFormat* choices) {
                for (auto* p=choices;*p!=AV_PIX_FMT_NONE;++p)
                    if (*p==AV_PIX_FMT_D3D11) return *p;
                return AV_PIX_FMT_NONE;
            };
            transfer=av_frame_alloc();
            if (!transfer) return false;
        }
        if (native && p->codec_id==AV_CODEC_ID_H264 && large && transfer) {
            const int count=std::min(4096,avformat_index_get_entries_count(stream));
            int64_t previous=AV_NOPTS_VALUE;
            for (int i=0;i<count && !longAvc;++i) {
                auto* key=avformat_index_get_entry(stream,i);
                if (!key || !(key->flags&AVINDEX_KEYFRAME)) continue;
                longAvc=previous!=AV_NOPTS_VALUE && key->timestamp-previous>=pts(90);
                previous=key->timestamp;
            }
            if (!longAvc && previous!=AV_NOPTS_VALUE && stream->duration!=AV_NOPTS_VALUE)
                longAvc=stream->duration>previous && avformat_index_get_entries_count(stream)==count &&
                        stream->duration-previous>=pts(90);
        }
        packet=av_packet_alloc();
        for (auto& f:recent) if (!(f=av_frame_alloc())) return false;
        return packet && avcodec_open2(codec,decoder,nullptr)>=0;
    }
    int64_t pts(int64_t n) const {
        return av_rescale_q(n,{int(rate.den),int(rate.num)},stream->time_base);
    }
    AVFrame* read(int frame,const std::function<bool()>& obsolete,bool preparing=false) {
        const auto target=pts(frame);
        for (auto* f:recent)
            if (f->data[0] && f->best_effort_timestamp==target) return f;
        // Don't rewind to an earlier keyframe to skip just a few frames.
        // Index entries may be DTS, before the key picture's presentation.
        // Leave space for open-GOP leading pictures on reordered streams.
        const auto seekTo=pts(std::max(0,frame-2*codec->has_b_frames-2));
        const int index=av_index_search_timestamp(stream,seekTo,AVSEEK_FLAG_BACKWARD);
        const auto* key=index<0?nullptr:avformat_index_get_entry(stream,index);
        // After sending EOF the decoder still holds reordered pictures.
        // Keep receiving them instead of seeking back through the last GOP.
        if (needSeek || target<=last || (!draining && (key ? key->timestamp>last+pts(6) : target>last+pts(60)))) {
            if (av_seek_frame(input,stream->index,seekTo,AVSEEK_FLAG_BACKWARD)<0) return nullptr;
            avcodec_flush_buffers(codec);
            draining=false;
            last=-1;
            needSeek=true;
        }
        while (!obsolete()) {
            auto* f=recent[tail];
            int rc=avcodec_receive_frame(codec,f);
            if (rc==0) {
                last=f->best_effort_timestamp;
                needSeek=false;
                tail=(tail+1)%recent.size();
                if (last==AV_NOPTS_VALUE || last>target) return nullptr;
                if (last==target) return f;
                continue;
            }
            if (rc!=AVERROR(EAGAIN) || draining) return nullptr;
            do {
                av_packet_unref(packet);
                rc=av_read_frame(input,packet);
            } while (rc>=0 && packet->stream_index!=stream->index);
            draining=rc==AVERROR_EOF;
            if (rc<0 && !draining) return nullptr;
            // Packet PTS (not decode order) decides what can be skipped.
            // Keep the target, its neighbours and every reference picture.
            const bool skip=!preparing && !draining && (!transfer || codec->codec_id==AV_CODEC_ID_H264) &&
                            packet->pts!=AV_NOPTS_VALUE &&
                            packet->pts<target-pts(int(recent.size()));
            codec->skip_frame=skip ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
            const int sent=avcodec_send_packet(codec,draining?nullptr:packet);
            codec->skip_frame=AVDISCARD_DEFAULT;
            if (sent<0) return nullptr;
        }
        return nullptr;
    }
    QImage convert(AVFrame* f,int limit,QImage* spare=nullptr) {
        if (!f || QSize(f->width,f->height)!=decodedSize) return {};
        if ((f->format==AV_PIX_FMT_D3D11 || f->format==AV_PIX_FMT_CUDA) && transfer) {
            if (av_hwframe_transfer_data(transfer,f,0)<0) return {};
            transfer->color_range=f->color_range==AVCOL_RANGE_UNSPECIFIED?stream->codecpar->color_range:f->color_range;
            f=transfer;
        }
        if (f->format!=AV_PIX_FMT_NV12 && f->format!=AV_PIX_FMT_P010LE &&
            (!stream || f->format!=stream->codecpar->format)) return {};
        QSize size(f->width,f->height);
        if (limit>0 && std::max(f->width,f->height)>limit) size.scale(limit,limit,Qt::KeepAspectRatio);
        // YUVJ420P has the same planes as YUV420P. Supply range separately
        // so swscale can reuse the context for full-range camera footage.
        const auto format=f->format==AV_PIX_FMT_YUVJ420P?AV_PIX_FMT_YUV420P:AVPixelFormat(f->format);
        const bool fullRange=f->color_range==AVCOL_RANGE_JPEG || f->format==AV_PIX_FMT_YUVJ420P;
        // Match the unscaled planar AVC fast path on the CPU, including
        // its chroma placement. Also applies to a paused NV12 history hit.
        const int flags=(!limit && format==AV_PIX_FMT_NV12 && (!stream || stream->codecpar->codec_id==AV_CODEC_ID_H264))
            ? SWS_POINT : SWS_BILINEAR;
        if (spare && !limit) {
            // Convert straight to Qt's upload format. Reuse an evicted slot
            // only when the scene graph no longer references its storage.
            QImage out;
            if (spare->size()==size && spare->format()==QImage::Format_RGB32 && spare->isDetached())
                out.swap(*spare);
            else out=QImage(size,QImage::Format_RGB32);
            if (out.isNull()) return {};
            // Legacy sws_scale processes one slice per call. Independent
            // even-height bands share read-only YUV planes, never a scaler.
            // Bilinear chroma reconstruction also needs the adjacent rows.
            const int count=(size.height()%16==0 && size.height()>=1080) ? 8 : 1;
            const int rows=size.height()/count;
            const bool filterSeams=count>1 && flags==SWS_BILINEAR && format!=AV_PIX_FMT_YUV420P;
            constexpr int overlap=8;
            if (packedFormat!=format || packedFull!=fullRange) {
                packedFormat=AV_PIX_FMT_NONE;
                const int* matrix=sws_getCoefficients(SWS_CS_ITU709);
                for (int i=0;i<count+int(filterSeams);++i) {
                    auto& band=bands[i];
                    const int height=i==count ? overlap : rows;
                    band=sws_getCachedContext(band,f->width,height,format,f->width,height,
                                              AV_PIX_FMT_RGB32,flags,nullptr,nullptr,nullptr);
                    if (!band || sws_setColorspaceDetails(band,matrix,fullRange,matrix,1,0,1<<16,1<<16)<0) return {};
                }
                packedFormat=format;
                packedFull=fullRange;
            }
            static QThreadPool pool;
            QSemaphore done;
            std::atomic_bool failed{};
            uint8_t* pixels=out.bits();
            const int stride[4]={int(out.bytesPerLine())};
            auto convertRows=[&](int i,int y,int height,uint8_t* dest) {
                const uint8_t* inputPlanes[4]={f->data[0]+y*f->linesize[0],
                    f->data[1]+y/2*f->linesize[1],
                    f->data[2]?f->data[2]+y/2*f->linesize[2]:nullptr};
                uint8_t* outputPlanes[4]={dest};
                return sws_scale(bands[i],inputPlanes,f->linesize,0,height,outputPlanes,stride)==height;
            };
            auto convertBand=[&](int i) {
                if (!convertRows(i,i*rows,rows,pixels+i*rows*stride[0])) failed=true;
            };
            for (int i=1;i<count;++i)
                pool.start([&,i]{convertBand(i);done.release();});
            convertBand(0);
            if (count>1) done.acquire(count-1);
            if (failed) return {};
            if (filterSeams) {
                // Reconstruct the four boundary rows with a real chroma
                // neighbour on both sides, after producers have joined.
                if (seam.isNull()) seam=QImage(f->width,overlap,QImage::Format_RGB32);
                if (seam.isNull()) return {};
                for (int i=1;i<count;++i) {
                    const int y=i*rows;
                    if (!convertRows(count,y-overlap/2,overlap,seam.bits())) return {};
                    std::memcpy(pixels+(y-2)*stride[0],seam.constScanLine(2),4*stride[0]);
                }
            }
            return out;
        }
        QImage out(size,QImage::Format_RGB888);
        if (out.isNull()) return {};
        if (!scaler || scaledSize!=size || scaledFormat!=format || scaledFull!=fullRange) {
            scaledFormat=AV_PIX_FMT_NONE;
            scaler=sws_getCachedContext(scaler,f->width,f->height,format,
                size.width(),size.height(),AV_PIX_FMT_RGB24,flags,nullptr,nullptr,nullptr);
            const int* matrix=sws_getCoefficients(SWS_CS_ITU709);
            if (!scaler || sws_setColorspaceDetails(scaler,matrix,fullRange,
                             matrix,1,0,1<<16,1<<16)<0) return {};
            scaledSize=size;
            scaledFormat=format;
            scaledFull=fullRange;
        }
        uint8_t* planes[4]={out.bits()};
        const int stride[4]={int(out.bytesPerLine())};
        if (sws_scale(scaler,f->data,f->linesize,0,f->height,planes,stride)!=out.height()) return {};
        return out;
    }
};

MonitorReader::MonitorReader(Mode mode)
    :mode_(mode),device_(mode==Mode::ReadAhead ? nullptr : std::make_unique<Device>()) {}
MonitorReader::~MonitorReader()=default;
void MonitorReader::prepareReverseSeek(const std::filesystem::path& file,Rational rate,int frame,
                                       const std::function<bool()>& obsolete,
                                       const std::shared_ptr<History>& history) {
    if (mode_!=Mode::Interactive || frame<=0 || obsolete()) return;
    if (history && history->lookup(frame)) return;
    // The other monitor may have used the reader after our last still.
    // Do not evict or re-order either entry during speculative work.
    const auto matches=[&](const auto& p){return p && p->path==file && p->rate==rate;};
    auto* reader=matches(current_)?current_.get():matches(previous_)?previous_.get():nullptr;
    // A history hit can leave both interactive slots on other files.
    // Playback publishes the seek reader once. Only the serial interactive
    // worker may consume it, and history stays alive throughout this call.
    if (!reader && history) {
        std::lock_guard lock(history->mutex);
        if (matches(history->seekReader)) reader=history->seekReader.get();
    }
    if (!reader) return;
    auto& r=*reader;
    if (!r.stream || r.transfer || r.codec->codec_id!=AV_CODEC_ID_H264 ||
        std::max(r.decodedSize.width(),r.decodedSize.height())<3840) return;
    const int reorder=2*r.codec->has_b_frames+2;
    const int index=av_index_search_timestamp(r.stream,r.pts(std::max(0,frame-reorder)),
                                               AVSEEK_FLAG_BACKWARD);
    const auto* key=index<0?nullptr:avformat_index_get_entry(r.stream,index);
    if (!key || key->timestamp==AV_NOPTS_VALUE) return;
    const auto first=av_rescale_q(key->timestamp,r.stream->time_base,{int(rate.den),int(rate.num)});
    const int span=int(std::llround(rate.toDouble()));
    if (history && r.threadedSeek) {
        // The exact release uses this same decoder and its recent frames.
        // Start at the cached draft, keeping the normal reference policy.
        r.read(frame,obsolete);
        return;
    }
    // The two-second bound only applies to speculative prefix reads.
    // Even a close keyframe can require draining the frame-thread queue.
    if (first<0 || span<=0 || frame-first<2*span || span<=reorder) return;
    const int prefix=int(first)+span;
    // Keep all pictures while moving towards the prefix. Release may
    // interrupt at any packet, including a non-reference frame.
    // Reordered MP4 can have a negative first DTS. The initial -1
    // sentinel does not mean the decoder has reached that keyframe.
    if (r.last==-1 || r.last<key->timestamp || r.last>r.pts(frame))
        r.read(prefix,obsolete,true);
}

QImage MonitorReader::source(const std::filesystem::path& file,Rational fps,int frame,int limit,
                             const std::function<bool()>& obsolete,QSize required,const std::shared_ptr<History>& history) {
    if (file.empty() || frame<0 || obsolete() || (mode_==Mode::Playback && (limit<=0 || limit>960))) return {};
    // A validated native AVC history entry needs neither a fresh demuxer
    // nor an avcodec_open2. Convert in parallel before any cold GOP work.
    if (history && !limit && mode_==Mode::Interactive) {
        if (auto saved=history->lookup(frame)) {
            const QSize size(saved->width,saved->height);
            if (required.isValid() && size!=required) return {};
            Reader unpack;
            unpack.decodedSize=size;
            if (auto result=unpack.convert(saved.get(),0,&spare_);!result.isNull()) return result;
        }
    }
    auto matches=[&](const auto& r){return r && r->path==file && r->rate==fps;};
    if (history && mode_==Mode::Interactive && !matches(current_) && !matches(previous_)) {
        std::unique_ptr<Reader> ready;
        {
            std::lock_guard lock(history->mutex);
            if (matches(history->seekReader)) ready=std::move(history->seekReader);
        }
        if (ready) previous_=std::move(ready);
    }
    if (!matches(current_) && !matches(previous_) && incoming_.valid() &&
        (incomingPath_==file || incoming_.wait_for(std::chrono::seconds(0))==std::future_status::ready)) {
        auto ready=incoming_.get();
        if (matches(ready)) previous_=std::move(ready);
    }
    if (!matches(current_)) {
        if (!matches(previous_)) {
            previous_=std::make_unique<Reader>();
            if (!previous_->open(file,fps,device_.get(),mode_==Mode::Playback,mode_==Mode::Native)) {
                if (previous_->transfer) {
                    previous_=std::make_unique<Reader>();
                    if (!previous_->open(file,fps,nullptr)) previous_->stream=nullptr;
                } else previous_->stream=nullptr;
            }
        }
        current_.swap(previous_);
    }
    auto& reader=*current_;
    if (!reader.stream) return {};
    const auto* p=reader.stream->codecpar;
    if (required.isValid() && required!=QSize(p->width,p->height)) return {};
    if (limit>0) {
        if (const auto* image=reader.drafts.object(frame);
            image && std::max(image->width(),image->height())==limit) return *image;
    } else {
        for (const auto& [n,image]:reader.full)
            if (frame==n && !image.isNull()) return image;
    }
    auto* f=reader.read(frame,obsolete);
    if (obsolete()) return {};
    auto* spare=(mode_==Mode::Native || (history && !limit && reader.threadedSeek)) ? &spare_ : nullptr;
    auto image=reader.convert(f,limit,spare);
    if (history && reader.longAvc && !limit && !image.isNull() && f && f->format==AV_PIX_FMT_CUDA) {
        history->remember(frame,reader.transfer);
        if (frame>=12 && !history->preparing.exchange(true)) {
            QThreadPool::globalInstance()->start([weak=std::weak_ptr(history),file,fps] {
                try {
                    if (weak.expired()) return;
                    auto seek=std::make_unique<Reader>();
                    if (!seek->open(file,fps,nullptr)) return;
                    if (auto shared=weak.lock()) {
                        std::lock_guard lock(shared->mutex);
                        shared->seekReader=std::move(seek);
                    }
                } catch (...) { /* Optional pre-open. Cold seek remains available. */ }
            },-1);
        }
    }
    if (image.isNull() && reader.transfer && !obsolete()) {
        current_=std::make_unique<Reader>();
        if (!current_->open(file,fps,nullptr)) {current_->stream=nullptr;return {};}
        image=current_->convert(current_->read(frame,obsolete),limit,spare);
    }
    if (mode_==Mode::Interactive && limit>0 && !image.isNull())
        current_->drafts.insert(frame,new QImage(image),int((image.sizeInBytes()+1023)/1024));
    if (!limit && !image.isNull() && mode_!=Mode::Native) {
        // Convert once on the reader thread and retain the display-ready
        // exact still. RGB32 preserves each RGB888 component losslessly.
        if (mode_==Mode::Interactive && !required.isValid() &&
            std::max(image.width(),image.height())>=3840)
            image=image.convertToFormat(QImage::Format_RGB32);
        current_->full[current_->writeSlot]={frame,image};
        current_->writeSlot^=1;
    }
    return image;
}

QImage MonitorReader::program(const Sequence& seq,const MediaInputs& paths,int frame,int limit,
                              const std::function<bool()>& obsolete, bool includeCaptions) {
    if (!seq.adjustments.empty() || !seq.nested.empty()) return {};
    const Clip* base=nullptr;
    for (const auto& track:seq.videoTracks) {
        if (track.hidden) continue;
        for (const auto& c:track.clips) {
            if (!c.enabled || frame<c.timeline.begin || frame>=c.timeline.end) continue;
            if (base) return {}; // layered composition stays on the graph
            base=&c;
        }
    }
    if (!base) return {};
    auto fetch=[&](const Clip& c)->QImage {
        const auto it=paths.find(c.assetVersionId);
        Transform plain;
        plain.transition=c.transform.transition;
        if (it==paths.end() || it->second.kind!="video" ||
            c.speed || c.transform!=plain) return {};
        const double start=ticksToProjectFrameDouble(c.sourceStart.pts,c.sourceStart.timeBase,seq.frameRate);
        if (std::abs(start-std::round(start))>1.e-6) return {};
        const auto slot=std::llround(start)+frame-c.timeline.begin;
        if (slot<0 || slot>INT_MAX) return {};
        if (const auto& proxy=it->second.proxy) {
            if (proxy->rate!=seq.frameRate || proxy->count<=slot || obsolete()) return {};
            auto image=proxyFrame(QString::fromStdString(pathToUtf8(proxy->file)),int(slot),proxy->count);
            if (image.isNull() || std::abs(double(image.width())*seq.height/seq.width-image.height())>1.0)
                return {}; // differing geometry must use the compositor
            if (limit>0 && std::max(image.width(),image.height())>limit)
                image=image.scaled(limit,limit,Qt::KeepAspectRatio,Qt::FastTransformation);
            return image;
        }
        // With no composition, the monitor can fit a native smaller frame
        // directly. Avoid enlarging it to the project raster only to shrink
        // it again for display. Exact stills and export retain their raster.
        const bool direct=mode_==Mode::Native && seq.captions.empty() &&
                          base->transform.transition.id.empty();
        const QSize raster(seq.width,seq.height);
        auto result=source(it->second.path,seq.frameRate,int(slot),limit,obsolete,direct ? QSize{} : raster);
        if (direct && !result.isNull() && result.size()!=raster &&
            (result.width()>seq.width || result.height()>seq.height ||
             int64_t(result.width())*seq.height!=int64_t(result.height())*seq.width)) return {};
        return result;
    };
    auto image=fetch(*base);
    if (image.isNull()) return {};
    const auto& fx=base->transform.transition;
    const auto begin=base->timeline.end-fx.frames;
    // Start one independent demux/decode job before the incoming GOP.
    // The regular fetch still validates the clip, rate, PTS and dimensions.
    // Its first read can reuse the target in the decoder's recent frames.
    if (mode_==Mode::Native && !incoming_.valid() && begin-frame<=48 && begin-frame>8) {
        for (const auto& track:seq.videoTracks) {
            if (track.trackId!=base->trackId) continue;
            for (const auto& c:track.clips) {
                if (!c.enabled || c.timeline.begin!=base->timeline.end || c.speed ||
                    (!fx.id.empty() && c.clipId!=fx.incoming)) continue;
                const auto it=paths.find(c.assetVersionId);
                if (it==paths.end() || it->second.proxy || it->second.kind!="video" ||
                    (current_ && it->second.path==current_->path)) continue;
                const double pos=ticksToProjectFrameDouble(c.sourceStart.pts,c.sourceStart.timeBase,seq.frameRate)-fx.frames;
                if (pos<0 || pos>INT_MAX || std::abs(pos-std::round(pos))>1.e-6) continue;
                incomingPath_=it->second.path;
                incoming_=std::async(std::launch::async,[file=incomingPath_,fps=seq.frameRate,n=int(std::round(pos))] {
                    Device device;
                    auto next=std::make_unique<Reader>();
                    if (!next->open(file,fps,&device,false,true) || !next->read(n,[]{return false;}))
                        next.reset();
                    return next;
                });
                break;
            }
            break;
        }
    }
    if (!fx.id.empty() && frame>=begin) {
        const auto* incoming=findClip(seq,fx.incoming);
        if (fx.type!="dissolve" || fx.still || !incoming || !incoming->enabled ||
            incoming->trackId!=base->trackId || incoming->timeline.begin!=base->timeline.end) return {};
        auto top=fetch(*incoming);
        if (top.isNull()) return {};
        if (image.size()!=top.size()) {
            if (image.width()>top.width()) image=image.scaled(top.size(),Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
            else top=top.scaled(image.size(),Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
        }
        QPainter painter(&image);
        painter.setOpacity(double(frame-begin)/std::max(1.,fx.frames-1.));
        painter.drawImage(0,0,top);
    }
    if (includeCaptions && !seq.captions.empty() && !overlayMonitorCaptions(image,seq.captions,frame)) return {};
    return image;
}
}
