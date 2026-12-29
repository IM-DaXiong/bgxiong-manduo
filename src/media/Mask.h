#pragma once
#include "domain/VisualEffects.h"
#include <QImage>
namespace manduo::media {
FxPoints maskAt(const VisualEffects& f,double frame);
bool applyMask(QImage& image,const VisualEffects& f,double frame);
}
