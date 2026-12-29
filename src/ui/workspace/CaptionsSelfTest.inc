if (arguments.contains("--self-test-cut4-caption-presets")) {
    backend.setSettingsFileForTest(QDir(layoutOut).filePath("captions.ini"));
    const auto input=QStringLiteral(R"([
        {"id":"a","begin":20,"end":40,"text":"双语","color":"#FF2233"},
        {"id":"e","begin":24,"end":55,"language":"en","text":"English","y":72},
        {"id":"n","begin":26,"end":41,"role":"name","text":"人名","align":"left","x":8},
        {"id":"b","begin":55,"end":75,"text":"同文","color":"#AA2233"}
    ])");
    if (!backend.saveCaptions(input,backend.revision()) || !capture("cue-bilingual.png")) return 818;
    auto ui=engine.newQObject(dlg);
    ui.property("editCue").callWithInstance(ui,{0});
    settle();
    auto preset=ui.property("presets").property(0u);
    if (preset.property("name").toString()!="字幕验收") return 819;
    auto readDraft=[&]{return QJsonArray::fromVariantList(ui.property("rows").toVariant().toList());};
    auto before=readDraft();
    if (before.size()!=4) return 820;
    ui.property("jump").callWithInstance(ui,{3,true});
    ui.property("applyStyle").callWithInstance(ui,{preset.property("values")});
    for (int index:{0,3}) {
        auto row=before.at(index).toObject();
        row.insert("color","#FFFFFF");
        before.replace(index,row);
    }
    if (readDraft()!=before) return 821;
    ui.property("update").callWithInstance(ui,{QStringLiteral("font"),QStringLiteral("Manduo-Missing-Font-CUT4")});
    if (!ui.property("warning").toString().contains("字体未安装") || !capture("cue-missing-font.png")) return 822;
    QMetaObject::invokeMethod(dlg,"close");
    return 0;
}
if (arguments.contains("--self-test-cut4-captions")) {
    backend.setSettingsFileForTest(QDir(layoutOut).filePath("captions.ini"));
    auto* timeline=lookup(root,"timeline");
    if (!timeline) return 801;
    timeline->setProperty("pixelsPerFrame",4.);
    timeline->setProperty("scrollX",0.);
    timeline->setProperty("snapEnabled",false);
    const auto input=QStringLiteral(R"([
        {"id":"a","begin":20,"end":40,"text":"同文"},
        {"id":"b","begin":55,"end":75,"text":"同文"},
        {"id":"h","begin":34,"end":43,"text":"隐藏\n两行\n\n\n末行","visible":false},
        {"id":"e","begin":24,"end":55,"language":"en","text":"English"},
        {"id":"n","begin":26,"end":41,"role":"name","text":"人名","align":"left","x":8}
    ])");
    if (!backend.saveCaptions(input,backend.revision()) || !capture("cue-lanes.png")) return 802;
    auto cue=[&](const QString& id) {
        for (const auto& row:QJsonDocument::fromJson(backend.captionData().toUtf8()).array())
            if (row.toObject()["id"]==id) return row.toObject();
        return QJsonObject{};
    };
    auto span=[&](const QString& id,int a,int b) {
        const auto c=cue(id);
        return c["begin"].toInt(-1)==a && c["end"].toInt(-1)==b;
    };
    auto first=[&]{return lookup(root,"timelineCue.a");};
    auto* second=lookup(root,"timelineCue.b");
    auto* hidden=lookup(root,"timelineCue.h");
    if (!first() || !second || !hidden || first()->y()==hidden->y()) return 803;
    const auto base=backend.revision();
    const auto raw=backend.captionData();
    if (!drag(first(),-12,second->x()+second->width()-first()->x()+12) ||
        !capture("cue-box.png") || backend.revision()!=base) return 804;
    if (!drag(first(),30,70) || backend.revision()!=base+1 || !span("a",30,50) || !span("b",65,85) ||
        !span("e",24,55) || !span("h",34,43) || !span("n",26,41)) {
        std::cerr<<"cue move "<<backend.statusText().toStdString()<<" "<<backend.captionData().toStdString()<<std::endl;
        return 805;
    }
    if (!backend.undo() || backend.captionData()!=raw) return 806;
    settle();
    if (!drag(first(),2,18) || !span("a",24,40) || !span("b",55,75)) return 807;
    if (!drag(first(),61,1) || !span("a",24,25)) return 808;
    if (!backend.undo() || !backend.undo()) return 809;
    settle();
    const auto reloaded=backend.revision();
    if (!drag(first(),25,-75) || backend.revision()!=reloaded || backend.captionData()!=raw) return 810;
    timeline->setProperty("snapEnabled",true);
    backend.setPlayhead(48);
    if (!drag(first(),77,105) || !span("a",20,48) || !backend.undo()) return 811;
    for (const auto& format:QStringList{"srt","vtt"}) {
        const auto path=QDir(layoutOut).filePath("roundtrip."+format);
        if (!backend.exportCaptions(raw,format,path)) return 812;
        const auto imported=QJsonDocument::fromJson(backend.importCaptions(path).toUtf8()).array();
        if (imported.size()!=4 || imported[2].toObject()["text"].toString()!="隐藏\n两行\n\n\n末行" ||
            imported[2].toObject()["begin"].toInt()!=34 || imported[2].toObject()["end"].toInt()!=43) return 813;
    }
    if (!QMetaObject::invokeMethod(dlg,"editCue",Q_ARG(QVariant,QVariant(0))) ||
        !capture("cue-styles.png")) return 814;
    auto* name=lookup(root,"captionPresetName");
    if (!name) return 815;
    name->setProperty("text","字幕验收");
    if (!QMetaObject::invokeMethod(dlg,"rememberStyle") ||
        !backend.layoutValue("captionPresets","").toString().contains("字幕验收")) return 816;
    QMetaObject::invokeMethod(dlg,"close");
    if (backend.revision()!=reloaded+2 || backend.captionData()!=raw) return 817;
    std::cout<<"PASS cue drag, box, boundaries, overlap, undo, snap, SRT/VTT, preset"<<std::endl;
    return 0;
}
