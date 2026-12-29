if (arguments.contains("--self-test-cut4-sound-wave")) {
    const QDir test(layoutOut);
    backend.setSettingsFileForTest(test.filePath("sound.ini"));
    if (!backend.openProject(test.filePath("sound-review"))) return 949;
    const auto sequence=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    if (sequence["sequenceId"].toString()!="seq-3") return 950;
    const auto speech=sequence["audioTracks"].toArray().first().toObject()["clips"].toArray().first().toObject()["clipId"].toString();
    auto strip=[&](int offset,int width) {
        return QImage(QUrl(backend.clipPreviewUrl(speech,width,64,false,offset,250)).toLocalFile());
    };
    const auto full=strip(0,250),tile=strip(93,71);
    if (full.isNull() || tile.isNull() || full.copy(93,0,71,64)!=tile || !full.save(test.filePath("hold-wave.png"))) return 951;
    for (int x=0;x<250;++x)
        if ((full.pixelColor(x,32).alpha()>0)!=(x<100 || x>=150)) return 952;
    backend.selectAsset("video");
    backend.activateMonitor("source");
    backend.setSourcePlayhead(0);
    backend.togglePlay();
    const auto status=backend.statusText();
    backend.pause();
    if (!status.contains("音流")) return 953;
    return 0;
}
if (arguments.contains("--self-test-cut4-sound-review") || arguments.contains("--self-test-cut4-sound-reopen")) {
    const QDir test(layoutOut);
    backend.setSettingsFileForTest(test.filePath("sound.ini"));
    if (!backend.openProject(test.filePath("sound-review"))) return 930;
    const bool reopen=arguments.contains("--self-test-cut4-sound-reopen");
    const auto copy=QStringLiteral("seq-3");
    backend.selectAsset("two");
    if (!reopen && !backend.chooseAudioRoute(true,"two",backend.revision(),1,"right")) return 931;
    auto right=[&] {
        for (const auto& item:backend.audioChoices(true)["choices"].toList()) {
            const auto m=item.toMap();
            if (m["selected"].toBool()) return m["ordinal"].toInt()==1 && m["channel"].toString()=="right";
        }
        return false;
    };
    if (!right()) return 932;
    auto waveformReady=[&] {
        const auto wave=backend.sourceFrame();
        if (wave.width()!=816 || wave.height()<12) return false;
        const auto bg=wave.pixelColor(0,0);
        const auto row=wave.height()/2+4;
        return wave.pixelColor(wave.width()/8,row)==bg && wave.pixelColor(wave.width()/2,row)!=bg;
    };
    if (!waitUntil(backend,waveformReady,10000) || !backend.sourceFrame().save(test.filePath(reopen?"wave-again.png":"wave.png")))
        return 933;
    const auto read=[&]{return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
    if (reopen) {
        if (read()["sequenceId"].toString()!=copy || std::abs(read()["masterGainDb"].toDouble()+6)>.5 ||
            !backend.sequenceJson().contains("\"duck\"")) return 934;
        return 0;
    }
    backend.selectAsset("video");
    for (const QString& side:QStringList{"right","left"}) {
        if (!backend.chooseAudioRoute(true,"video",backend.revision(),1,side) || backend.proxyState()!="original") return 935;
        backend.proxyAction("build");
        if (!waitUntil(backend,[&]{return backend.proxyState()=="proxy";},15000)) return 936;
    }
    if (backend.proxyJobs().size()!=2) return 937;
    const auto original=backend.captionData();
    const int rev=backend.revision();
    auto ui=engine.newQObject(dlg);
    ui.property("editCue").callWithInstance(ui,{0});
    settle();
    if (!ui.property("ownsDraft").toBool() ||
        !backend.sequenceAction("switch",{{"childId",copy}})) return 938;
    settle();
    if (ui.property("ownsDraft").toBool() || backend.saveCaptions(original,rev,"seq-1") ||
        backend.revision()!=rev || read()["sequenceId"].toString()!=copy) return 939;
    QMetaObject::invokeMethod(dlg,"close");
    settle();
    for (const auto& format:QStringList{"srt","vtt"}) {
        const auto path=test.filePath("rate50."+format);
        if (!backend.exportCaptions(backend.captionData(),format,path)) return 940;
        const auto arr=QJsonDocument::fromJson(backend.importCaptions(path).toUtf8()).array();
        if (arr.size()!=1 || arr.first().toObject()["begin"].toInt()!=50 || arr.first().toObject()["end"].toInt()!=100 ||
            arr.first().toObject()["text"].toString()!="alpha\nbeta") return 941;
    }
    const auto lanes=read()["audioTracks"].toArray();
    if (lanes.size()<2) return 942;
    const auto speech=lanes.at(0).toObject()["trackId"].toString();
    const auto music=lanes.at(1).toObject()["clips"].toArray().first().toObject()["clipId"].toString();
    backend.selectClip(music);
    auto* dialog=win->findChild<QObject*>("duckDialog");
    if (!dialog || !QMetaObject::invokeMethod(dialog,"open")) return 943;
    settle();
    dialog->setProperty("speech",speech);
    if (!click(lookup(root,"duckPreview"))) return 944;
    if (!waitUntil(backend,[&]{return !dialog->property("busy").toBool();},10000)) return 945;
    if (!capture("duck50.png") || !click(lookup(root,"duckApply")) || backend.revision()!=rev+1) return 946;
    if (!click(lookup(root,"openMixer"))) return 947;
    auto* master=lookup(root,"mixGain-master");
    if (!master || !lookup(root,"mixGain-"+speech) ||
        !drag(master,7.+(master->width()-14)*.80,7.+(master->width()-14)*.75) ||
        backend.revision()!=rev+2 || std::abs(read()["masterGainDb"].toDouble()+6)>.5 || !capture("mixer50.png")) return 948;
    return 0;
}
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
