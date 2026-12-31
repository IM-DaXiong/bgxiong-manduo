#include "PythonRunStore.h"
#include "project/Sha256.h"
#ifdef MANDUO_CAPTIONS
#include <QImage>
#include <QPainter>
#include <QBuffer>
#endif

namespace manduo::program::python {
Json reviewSheet(Catalog& c,Json& sheets,const std::string& op,const Json& args,const Handler& call) {
#if defined(MANDUO_CAPTIONS) && defined(MANDUO_HAS_MEDIA)
    const bool detail=op=="python.review.frame";
    const auto ref=detail?args.at("sheetRef").get<std::string>():randomId();
    Json items=Json::array();
    unsigned start=0;
    if(detail){
        require(sheets.contains(ref) && args.at("index").is_number_unsigned(),"INVALID_CELL");
        auto index=std::to_string(args.at("index").get<unsigned>());
        require(sheets.at(ref).contains(index),"INVALID_CELL");
        items.push_back(sheets.at(ref).at(index).at("item"));start=std::stoul(index);
    } else {
        items=args.at("items");
        require(items.is_array() && items.size()<=4096,"LIMIT_EXCEEDED");
    }
    auto cursor=[&](unsigned i){return project::sha256Bytes(c.revision+requestDigest(items)+":"+std::to_string(i));};
    if(!detail && args.contains("cursor")){
        start=12;while(start<items.size() && args.at("cursor")!=cursor(start))start+=12;
        require(start<items.size(),"INVALID_CURSOR");
    }
    const size_t count=detail?1:std::min<size_t>(12,items.size()-start);
    Json result={{"sheetRef",ref},{"catalogRev",c.revision},{"cells",Json::array()},{"total",items.size()}};
    QImage collage(960,200*int((count+2)/3),QImage::Format_RGB32);
    collage.fill(Qt::black);
    if(!detail && start+count<items.size())result["nextCursor"]=cursor(unsigned(start+count));
    if(count==0)return result;
    QPainter paint(&collage);
    paint.setPen(Qt::white);
    for(unsigned i=0;i<count;i++){
        const auto& item=items.at(detail?0:start+i);
        const unsigned index=start+i;
        const int x=320*(i%3),y=200*(i/3);
        Json cell={{"index",index},{"available",false}};
        const size_t pos=c.media->size();
        try {
            require(item.is_object() && item.contains("frame") && item.at("frame").is_number_integer() && item.at("frame")>=0,"INVALID_FRAME");
            const bool source=item.contains("assetVersionId");
            const std::string name=source?"manduo_read_source_frames":"manduo_review_program_frames";
            const auto field=source?"assetVersionId":"sequenceId";
            require(item.contains(field) && item.at(field).is_string(),"INVALID_TARGET");
            Json q={{field,item.at(field)},{"frames",Json::array({item.at("frame")})},{"format","png"},{"returnInline",true},
                {"maxDimension",detail?1920:320}};
            auto row=call({{"type","call"},{"op",name},{"args",q}});
            require(row.contains("artifacts") && !row.at("artifacts").empty() && c.media->size()>pos,"FRAME_UNAVAILABLE");
            const auto& a=row.at("artifacts").at(0);
            require(a.at("frame")==item.at("frame"),"FRAME_OUT_OF_RANGE");
            if(item.contains("expectedRevision"))require(row.contains("revision") && row.at("revision")==item.at("expectedRevision"),"REVISION_STALE");
            const auto bytes=QByteArray::fromBase64(QByteArray::fromStdString(c.media->at(pos).at("data").get<std::string>()));
            auto image=QImage::fromData(bytes);
            require(!image.isNull(),"FRAME_UNAVAILABLE");
            cell.update({{"available",true},{"frame",item.at("frame")},{field,item.at(field)},{"artifact",a},
                         {"sha256",project::sha256Bytes(bytes.toStdString())}});
            for(auto key:{"source","revision","cacheKey"})if(row.contains(key))cell[key]=row.at(key);
            if(detail) {
                auto& before=sheets.at(ref).at(std::to_string(index)).at("cell");
                require(before.at("available")==true && before.value("revision",0)==cell.value("revision",0),"REVISION_STALE");
                return cell;
            }
            image=image.scaled(320,180,Qt::KeepAspectRatio,Qt::SmoothTransformation);
            paint.drawImage(x+(320-image.width())/2,y+(180-image.height())/2,image);
        } catch(const Error& e) {
            if(detail)throw;
            cell["code"]=e.what();
        }
        while(c.media->size()>pos)c.media->erase(c.media->end()-1);
        paint.drawText(x+8,y+196,QString::number(index)+(cell.at("available")==true?"":" -"));
        sheets[ref][std::to_string(index)]={{"item",item},{"cell",cell}};
        result["cells"].push_back(std::move(cell));
    }
    paint.end();
    QBuffer jpeg;
    require(jpeg.open(QIODevice::WriteOnly) && collage.save(&jpeg,"JPG",85),"SHEET_INVALID");
    c.media->push_back({{"type","image"},{"mimeType","image/jpeg"},{"data",jpeg.data().toBase64().toStdString()}});
    return result;
#else
    throw Error("OPERATION_UNAVAILABLE");
#endif
}
}
