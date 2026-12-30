#pragma once
#include <QQuickImageProvider>
#include <QQuickWindow>
#include <QSGTexture>
#if __has_include(<rhi/qrhi.h>) && QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
#include <rhi/qrhi.h>
#include <memory>
#include <vector>

// One factory owns one immutable picture. Only the scene graph thread touches
// the pool. A texture cannot be reused while another node still displays it.
namespace manduo::monitor {
class Texture final : public QSGTexture {
    using Surface=std::unique_ptr<QRhiTexture>;
    struct Pool {
        QRhi* device{};
        std::vector<Surface> spare;
    };
    static std::shared_ptr<Pool> pool(QRhi* rhi) {
        static thread_local std::weak_ptr<Pool> last;
        if (auto p=last.lock();p && p->device==rhi) return p;
        auto p=std::make_shared<Pool>();
        p->device=rhi;
        last=p;
        rhi->addCleanupCallback([p](QRhi*) {
            p->device=nullptr;
            p->spare.clear();
        });
        return p;
    }
    std::shared_ptr<Pool> pool_;
    Surface surface_;
    QImage upload_;
public:
    Texture(QRhi* rhi,const QImage& frame):pool_(pool(rhi)),upload_(frame) {
        auto& spare=pool_->spare;
        // Do not immediately update a texture just retired by the CPU:
        // it may still be in flight on the graphics queue.
        for (auto it=spare.begin();spare.end()-it>1;++it) {
            if ((*it)->pixelSize()!=frame.size()) continue;
            surface_=std::move(*it);
            spare.erase(it);
            break;
        }
        if (!surface_) {
            surface_.reset(rhi->newTexture(QRhiTexture::BGRA8,frame.size()));
            if (surface_ && !surface_->create()) surface_.reset();
        }
    }
    ~Texture() override {
        if (surface_ && pool_->device) {
            auto& spare=pool_->spare;
            if (spare.size()>=3) spare.erase(spare.begin());
            spare.push_back(std::move(surface_));
        }
    }
    QRhiTexture* rhiTexture() const override {return surface_.get();}
    qint64 comparisonKey() const override {return qint64(quintptr(this));}
    QSize textureSize() const override {return surface_->pixelSize();}
    bool hasAlphaChannel() const override {return false;}
    bool hasMipmaps() const override {return false;}
    void commitTextureOperations(QRhi*,QRhiResourceUpdateBatch* batch) override {
        if (upload_.isNull()) return;
        batch->uploadTexture(surface_.get(),upload_);
        upload_={};
    }
};

class Factory final : public QQuickTextureFactory {
    QImage frame_;
public:
    explicit Factory(QImage frame):frame_(std::move(frame)) {}
    QSize textureSize() const override {return frame_.size();}
    int textureByteCount() const override {return int(frame_.sizeInBytes());}
    QImage image() const override {return frame_;}
    QSGTexture* createTexture(QQuickWindow* window) const override {
        auto* rhi=window->rhi();
        if (rhi && rhi->isTextureFormatSupported(QRhiTexture::BGRA8)) {
            auto texture=std::make_unique<Texture>(rhi,frame_);
            if (texture->rhiTexture()) return texture.release();
        }
        return window->createTextureFromImage(frame_);
    }
};
}
#define MANDUO_MONITOR_RHI 1
#endif
