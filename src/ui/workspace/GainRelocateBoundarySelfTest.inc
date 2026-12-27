                    {
                        auto curveOf=[](const QJsonObject& item) {
                            const auto bytes=QJsonDocument(item["transform"].toObject()).toJson();
                            return nlohmann::json::parse(bytes.toStdString()).get<manduo::Transform>();
                        };
                        auto relocate=[&](const QString& from,const QString& to,int dx,int rev=-1) {
                            return backend.timelineGainKeys(from,rev<0?backend.revision():rev,
                                "moveGroup",96,108,dx,to)["ok"].toBool();
                        };
                        auto refused=[&](const QString& from,const QString& to,int dx,int rev=-1) {
                            const auto before=backend.sequenceJson();
                            return !relocate(from,to,dx,rev) && backend.sequenceJson()==before;
                        };
                        auto groupFrames=[&](const QString& which) {
                            QList<int> frames;
                            const auto points=backend.timelineGainKeys(which,backend.revision(),"read",-1,0,0)["points"].toList();
                            for (const auto& p:points) if (p.toMap().value("group").toBool())
                                frames.append(p.toMap().value("source").toInt());
                            return frames;
                        };
                        const auto beforeVideo=tracks("videoTracks");
                        const auto beforeSource=clip();
                        const auto originalCurve=curveOf(beforeSource);
                        if (originalCurve.keys.size()!=4 || !curveOf(target()).keys.empty() ||
                            !backend.setTimelineGain(targetId,-6,backend.revision())) return failed(920);
                        const auto bareTarget=target();
                        auto shared=originalCurve;
                        shared.keys[1].x=17;
                        shared.keys[1].propCurves["position"].curve="easeIn";
                        backend.selectClip(id);
                        if (!backend.setVisual(QString::fromStdString(manduo::toJson(shared).dump()),false) ||
                            !refused(id,targetId,0) || !backend.undo() || clip()!=beforeSource)
                            return failed(942);
                        for (const auto lane:{"A1","A2"})
                            if (!backend.setTrackLocked(lane,true) || !refused(id,targetId,0) ||
                                !backend.setTrackLocked(lane,false)) return failed(924);

                        // Moving a prior Alt copy back out must leave the two
                        // neighbouring protection keys and the target's -6 dB.
                        if (!backend.timelineGainKeys(id,backend.revision(),"copyGroup",96,108,0,targetId)["ok"].toBool())
                            return failed(921);
                        const auto guardedTarget=target();
                        auto guards=curveOf(guardedTarget);
                        if (guards.keys.size()!=6 || guards.keys.front().frame!=83 || guards.keys.back().frame!=145)
                            return failed(922);
                        guards.keys.erase(guards.keys.begin()+1,guards.keys.end()-1);
                        if (!refused(targetId,id,0) || !refused(targetId,id,60) ||
                            !refused(targetId,id,96) || !refused(targetId,"missing",72) ||
                            !refused(targetId,id,72,backend.revision()-1)) return failed(923);
                        const auto rev=backend.revision();
                        if (!backend.beginTimelineGesture()) return failed(925);
                        const auto draft=backend.timelineGainKeys(targetId,rev,"previewGroup",96,108,72,id);
                        backend.endTimelineGesture();
                        const auto remaining=draft["sourceView"].toMap().value("points").toList();
                        if (remaining.size()!=2 || remaining.first().toMap().value("source").toInt()!=83 ||
                            remaining.last().toMap().value("source").toInt()!=145 || draft["points"].toList().size()!=8 ||
                            backend.revision()!=rev || clip()!=beforeSource || target()!=guardedTarget) return failed(926);
                        if (!relocate(targetId,id,72) || backend.revision()!=rev+1) return failed(927);
                        const auto joined=clip(),restored=target();
                        const auto pair=curveOf(joined);
                        if (pair.keys.size()!=8 || !std::equal(originalCurve.keys.begin(),originalCurve.keys.end(),pair.keys.begin()) ||
                            curveOf(restored)!=guards || restored["audio"]!=bareTarget["audio"] ||
                            groupFrames(id)!=QList<int>{96,168} || !groupFrames(targetId).isEmpty() ||
                            tracks("videoTracks")!=beforeVideo) return failed(928);
                        for (int i=0;i<480;++i) {
                            const double t=i*.5;
                            const auto expected=manduo::motionAt(originalCurve,t>=156?t-72:t).gainDb;
                            if (std::abs(manduo::motionAt(pair,t).gainDb-expected)>1e-6 ||
                                manduo::motionAt(guards,t).gainDb!=0.) return failed(929);
                        }
                        if (!backend.undo() || clip()!=beforeSource || target()!=guardedTarget ||
                            !backend.redo() || clip()!=joined || target()!=restored) return failed(930);
                        // Move just the first of the neighbouring groups into
                        // the gap between those same guards. No new guards needed.
                        if (!relocate(id,targetId,0) || curveOf(target()).keys.size()!=6) return failed(931);
                        const auto kept=curveOf(clip());
                        if (kept.keys.size()!=4 || !std::equal(kept.keys.begin(),kept.keys.end(),pair.keys.begin()+4) ||
                            groupFrames(id)!=QList<int>{168} || groupFrames(targetId)!=QList<int>{96} ||
                            !backend.undo() || !backend.undo() || !backend.undo() ||
                            clip()!=beforeSource || target()!=bareTarget) return failed(932);

                        // A and D also terminate existing exterior curves. They
                        // must continue to do so after the dip itself is removed.
                        auto shaped=originalCurve;
                        manduo::MotionKey edge;
                        edge.frame=12;
                        edge.gainDb=-4;
                        edge.propCurves["volume"].curve="easeIn";
                        shaped.keys.insert(shaped.keys.begin(),edge);
                        shaped.keys.back().gainDb=1.5;
                        shaped.keys.back().propCurves["volume"].curve="easeOut";
                        edge.frame=204;
                        edge.gainDb=-5;
                        shaped.keys.push_back(edge);
                        edge.frame=228;
                        edge.gainDb=-1.5;
                        shaped.keys.push_back(edge);
                        backend.selectClip(id);
                        if (!backend.setVisual(QString::fromStdString(manduo::toJson(shaped).dump()),false) ||
                            !relocate(id,targetId,0)) return failed(933);
                        const auto exterior=curveOf(clip());
                        if (exterior.keys.size()!=5 || !groupFrames(id).isEmpty()) return failed(934);
                        for (int i=0;i<480;++i) {
                            const double t=i*.5;
                            const double expected=t>=84 && t<=144 ? 1.5*(t-84)/60 : manduo::motionAt(shaped,t).gainDb;
                            if (std::abs(manduo::motionAt(exterior,t).gainDb-expected)>1e-6) return failed(935);
                        }
                        if (!backend.undo() || curveOf(clip())!=shaped || !backend.undo() ||
                            clip()!=beforeSource || target()!=bareTarget) return failed(936);

                        // An ordinary four-point clip returns to its own base
                        // gain. The new target may have a different time grid.
                        if (!backend.setTimelineGain(id,-3,backend.revision()) ||
                            !backend.setSpeedCurve(targetId,
                                R"({"keys":[{"source":0,"speed":2},{"source":240,"speed":2}]})",false))
                            return failed(937);
                        const auto fastBefore=target(),sourceWithGain=clip();
                        if (!refused(id,targetId,0) || !relocate(id,targetId,-72) ||
                            !curveOf(clip()).keys.empty() || clip()["audio"]!=sourceWithGain["audio"] ||
                            target()["audio"]!=fastBefore["audio"] || target()["speed"]!=fastBefore["speed"])
                            return failed(938);
                        const auto fastCurve=curveOf(target());
                        if (fastCurve.keys.size()!=6 || groupFrames(targetId)!=QList<int>{48}) return failed(939);
                        for (int i=0;i<=120;++i)
                            if (std::abs(manduo::motionAt(fastCurve,24+i).gainDb-3.-
                                         manduo::motionAt(originalCurve,84+.5*i).gainDb)>1e-6) return failed(940);
                        if (!backend.undo() || target()!=fastBefore || clip()!=sourceWithGain ||
                            !backend.setTimelineGain(targetId,-48,backend.revision()) ||
                            !refused(id,targetId,-72)) return failed(941);
                        std::cout<<"PASS relocation guard restoration, exterior curves, adjacent groups, 2x, stale and locks"<<std::endl;
                    }
