// Included inside the isolated panels/gestures test. Exercise the real controls and wheel handlers.
if (arguments.contains("--self-test-filter-zoom")) {
    auto* bin=lookup(root,"mediaBin");
    auto* split=lookup(root,"binSplit");
    auto* bar=lookup(bin,"binFilterBar");
    auto* timeline=lookup(root,"timeline");
    if (!bin || !split || !bar || !timeline) return 930;
    // Supplement the supplied video with a still and one second of silent mono PCM.
    const auto still=tmp.filePath("test.png");
    QImage picture(160,90,QImage::Format_RGB32);
    picture.fill(Qt::darkCyan);
    QFile wav(tmp.filePath("test.wav"));
    const QByteArray header=QByteArray::fromHex(
        "524946462477010057415645666d7420100000000100010080bb000000770100020010006461746100770100");
    if (!picture.save(still) || !wav.open(QIODevice::WriteOnly) ||
        wav.write(header)!=44 || wav.write(QByteArray(96000,0))!=96000) return 931;
    wav.close();
    if (!backend.importFiles({still,wav.fileName()})) return 932;
    settle();
    const int revision=backend.revision();
    const QStringList names{"binTabCurrent","binTabHistory","binFilterAll","binFilterVideo",
                            "binFilterAudio","binFilterImage"};
    const QStringList labels{"当前素材","历史版本","全部","视频","音频","图片"};
    const QStringList icons{"binCurrent","binHistory","binAll","binVideo","binAudio","binImage"};
    const QStringList values{"current","history","","video","audio","image"};
    int scope=0,kind=2;
    for (int width:{150,300,520}) {
        split->setProperty("ratio",(width+3.)/split->width());
        settle();
        qInfo()<<"filter layout"<<bin->width()<<bar->property("iconScopes")<<bar->property("iconTypes");
        if (bin->width()!=width) return 933;
        QVector<QQuickItem*> buttons;
        qreal right=0;
        for (int i=0;i<names.size();++i) {
            auto* button=lookup(bar,names[i]);
            const bool icon=width==150 || (width==300 && i>=2);
            if (!button || button->property("text").toString()!=labels[i] ||
                button->property("compact").toBool()!=icon ||
                button->property("checked").toBool()!=(i==scope || i==kind)) return 934;
            const auto bounds=button->mapRectToItem(bin,button->boundingRect());
            if (bounds.left()<right || bounds.right()>width ||
                bounds.top()!=bar->mapToItem(bin,QPointF()).y() || bounds.height()!=bar->height()) return 935;
            right=bounds.right();
            auto* content=button->property("contentItem").value<QQuickItem*>();
            if (!content) return 936;
            int visible=0;
            for (auto* child:content->childItems()) {
                if (!child->isVisible()) continue;
                ++visible;
                if (child->property(icon?"kind":"text").toString()!=(icon?icons[i]:labels[i]) ||
                    !button->boundingRect().contains(child->mapRectToItem(button,child->boundingRect()))) return 937;
            }
            if (visible!=1) return 938;
            buttons.append(button);
        }
        // Leave a type selected across changes in panel width. Scope and type are independent.
        for (int index:{1,0,4,5,2,3}) {
            if (!click(buttons[index])) return 939;
            if (index<2) scope=index; else kind=index;
            if (bin->property("scope").toString()!=values[scope] ||
                bin->property("mediaFilter").toString()!=values[kind]) return 940;
            for (int j=0;j<buttons.size();++j)
                if (buttons[j]->property("checked").toBool()!=(j==scope || j==kind)) return 941;
            const auto model=bin->property("hits");
            const auto hits=(model.metaType()==QMetaType::fromType<QJSValue>() ?
                model.value<QJSValue>().toVariant() : model).toList();
            const int count=scope==1?0:(kind==2?3:1);
            qInfo()<<"filter click"<<names[index]<<"hits"<<hits.size();
            if (hits.size()!=count || (count==1 && hits.first().toMap()["mediaKind"].toString()!=values[kind]))
                return 942;
        }
        if (!capture(QString("filters-%1.png").arg(width))) return 943;
    }
    auto* video=lookup(timeline,"timelineTrack.V1");
    auto* audio=lookup(timeline,"timelineTrack.A1");
    if (!video || !audio) return 944;
    for (int height:{60,22,46}) {
        QMetaObject::invokeMethod(timeline,"resizeTrack",Q_ARG(QVariant,QString("V1")),Q_ARG(QVariant,height));
        settle();
        if (video->property("mediaHeight").toInt()!=height) return 948;
    }
    timeline->setProperty("pixelsPerFrame",.8);
    timeline->setProperty("scrollX",20.);
    settle();
    auto wheel=[&](QQuickItem* row,Qt::KeyboardModifiers modifiers,int direction,bool horizontal=false) {
        const auto pos=row->mapToScene({timeline->property("nameWidth").toReal()+80,row->height()/2});
        const auto x=timeline->mapFromScene(pos).x()-timeline->property("nameWidth").toReal();
        auto scale=[&]{return timeline->property("pixelsPerFrame").toReal();};
        auto offset=[&]{return timeline->property("scrollX").toReal();};
        const auto frame=(x+offset())/scale(),before=scale();
        const auto v=video->property("preferred").toReal(),a=audio->property("preferred").toReal();
        QWheelEvent event(pos,win->mapToGlobal(pos),{},horizontal ? QPoint(120*direction,0) : QPoint(0,120*direction),Qt::NoButton,
                          modifiers,Qt::NoScrollPhase,false);
        QCoreApplication::sendEvent(win,&event);
        settle();
        const auto dv=video->property("preferred").toReal()-v,da=audio->property("preferred").toReal()-a;
        const auto drift=std::abs(x+offset()-scale()*frame);
        qInfo()<<"wheel"<<row->objectName()<<modifiers<<direction<<before<<scale()<<"drift"<<drift<<"heights"<<dv<<da;
        if (modifiers==Qt::ShiftModifier)
            return scale()==before && drift<.01 && dv==(row==video?4*direction:0) && da==(row==audio?4*direction:0);
        return (scale()-before)*direction>0 && drift<.01 && dv==0 && da==0;
    };
    for (auto* row:{video,audio})
        for (auto modifier:{Qt::AltModifier,Qt::NoModifier,Qt::ShiftModifier})
            if (!wheel(row,modifier,1) || !wheel(row,modifier,-1)) return 945;
    for (auto* row:{video,audio})
        if (!wheel(row,Qt::AltModifier,1,true) || !wheel(row,Qt::AltModifier,-1,true)) return 947;
    return backend.revision()==revision && capture("filter-zoom.png") ? 0 : 946;
}
