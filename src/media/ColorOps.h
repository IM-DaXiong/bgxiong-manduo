#pragma once
#include "domain/Model.h"
#include "project/Cube.h"
#include <QImage>
namespace manduo::media {
// SDR Rec.709 display-referred RGB, straight alpha, normalized channel values.
void keyChroma(QImage& image,const VisualEffects& f);
void gradeImage(QImage& image,const Transform& t,const project::Cube& cube);
void compositeImage(QImage& base,const QImage& top,const std::string& mode);
}
