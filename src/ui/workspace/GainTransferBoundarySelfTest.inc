                    {
                        // A hand-drawn quartet with unequal outer gains. A-B inherits
                        // clip-wide handles, B-C uses legacy easing, C-D uses volume
                        // with the right key's fallback in-handle. Only audio travels.
                        manduo::Transform manual;
                        for (const auto [frame,db]:std::map<int,double>{{12,-1},{24,-8},{48,-12},{72,-2}}) {
                            manduo::MotionKey k;
                            k.frame=frame;
                            k.gainDb=db;
                            k.x=17;
                            k.scale=1.5;
                            k.propCurves["opacity"].curve="hold";
                            manual.keys.push_back(k);
                        }
                        manual.keys[0].curve="custom";
                        manual.keys[0].outHandle={4,.7};
                        manual.keys[1].inHandle={-4,0};
                        manual.keys[1].easing="smooth";
                        auto& exitCurve=manual.keys[2].propCurves["volume"];
                        exitCurve.curve="custom";
                        exitCurve.outHandle={8,0};
                        manual.keys[3].inHandle={-8,-.8};
                        backend.selectClip(id);
                        if (!backend.setVisual(QString::fromStdString(manduo::toJson(manual).dump()),false) ||
                            !backend.setTimelineGain(id,-2,backend.revision()) ||
                            !backend.dropOnTimeline(asset,264,"A1")) return failed(820);
                        auto lastAudio=[&](int lane) {
                            return tracks("audioTracks").at(lane).toObject()["clips"].toArray().last().toObject();
                        };
                        const auto otherId=lastAudio(0)["clipId"].toString();
                        if (otherId==id || !backend.trimSelected(276,480,otherId) ||
                            !backend.setTimelineGain(otherId,-6,backend.revision())) return failed(821);
                        const auto sourceBefore=clip();
                        const auto videoBefore=tracks("videoTracks");
                        const auto audioBefore=tracks("audioTracks").at(1);
                        auto transfer=[&](const QString& dest,int dx,int revision) {
                            return backend.timelineGainKeys(id,revision,"copyGroup",24,36,dx,dest)["ok"].toBool();
                        };
                        auto reject=[&](const QString& dest,int dx,int rev=-1) {
                            const auto before=backend.sequenceJson();
                            return !transfer(dest,dx,rev<0?backend.revision():rev) && before==backend.sequenceJson();
                        };
                        auto curveOf=[](const QJsonObject& item) {
                            const auto bytes=QJsonDocument(item["transform"].toObject()).toJson();
                            return nlohmann::json::parse(bytes.toStdString()).get<manduo::Transform>();
                        };
                        if (!reject("missing",288) || !reject(videoId,0) || !reject(otherId,263) ||
                            !reject(otherId,408) || !reject(otherId,288,backend.revision()-1)) return failed(822);

                        // The grab moves from timeline frame 36 to 324. A lands at
                        // timeline frame 300, 24 after the trimmed target's start.
                        for (const int rate:{1,2}) {
                            if (rate==2 && !backend.setSpeedCurve(otherId,
                                R"({"keys":[{"source":12,"speed":2},{"source":216,"speed":2}]})",false)) return failed(823);
                            const auto before=lastAudio(0);
                            const auto rev=backend.revision();
                            if (!backend.beginTimelineGesture()) return failed(824);
                            const auto draft=backend.timelineGainKeys(id,rev,"previewCopy",24,36,288,otherId);
                            backend.endTimelineGesture();
                            QList<int> frames;
                            for (const auto& p:draft["points"].toList())
                                if (p.toMap().value("copied").toBool()) frames.append(p.toMap().value("source").toInt());
                            const int a=12+24*rate;
                            if (frames!=QList<int>{a,a+12*rate,a+36*rate,a+60*rate} ||
                                lastAudio(0)!=before || backend.revision()!=rev) return failed(825);
                            if (!transfer(otherId,288,rev) || backend.revision()!=rev+1 ||
                                clip()!=sourceBefore || tracks("videoTracks")!=videoBefore ||
                                tracks("audioTracks").at(1)!=audioBefore) return failed(826);
                            auto after=lastAudio(0);
                            const auto copied=curveOf(after);
                            after["transform"]=before["transform"];
                            if (after!=before || copied.keys.size()!=6) return failed(827);
                            for (const auto& k:copied.keys)
                                if (k.x!=0 || k.scale!=1 || k.propCurves.contains("opacity")) return failed(828);
                            for (int i=-48;i<=144;++i) {
                                const double t=i*.5;
                                if ((t<0 && t>-1) || (t>60 && t<61)) continue;
                                const auto expected=t<0 || t>60 ? -6. : -2.+manduo::motionAt(manual,12+t).gainDb;
                                const auto actual=-6.+manduo::motionAt(copied,a+t*rate).gainDb;
                                if (std::abs(actual-expected)>1e-6) {
                                    std::cerr<<"transfer rate="<<rate<<" t="<<t<<" dB="<<actual<<" vs "<<expected<<std::endl;
                                    return failed(829);
                                }
                            }
                            if (!reject(otherId,288) || !reject(otherId,289)) return failed(830);
                            if (rate==1) {
                                if (!transfer(otherId,360,backend.revision())) return failed(831);
                                const auto pair=curveOf(lastAudio(0));
                                if (pair.keys.size()!=12 || !std::equal(copied.keys.begin(),copied.keys.end(),pair.keys.begin()) ||
                                    !backend.undo() || curveOf(lastAudio(0))!=copied) return failed(832);
                            }
                            if (!backend.undo() || lastAudio(0)!=before || (rate==2 && !backend.undo())) return failed(833);
                        }
                        // Conversely, a 2x source shortens all three target spans.
                        if (!backend.setSpeedCurve(id,
                            R"({"keys":[{"source":0,"speed":2},{"source":240,"speed":2}]})",false) ||
                            !backend.timelineGainKeys(id,backend.revision(),"copyGroup",24,18,294,otherId)["ok"].toBool())
                            return failed(838);
                        const auto half=curveOf(lastAudio(0));
                        for (int t=0;t<=60;++t)
                            if (std::abs(manduo::motionAt(half,36+t*.5).gainDb-4.-
                                         manduo::motionAt(manual,12+t).gainDb)>1e-6) return failed(839);
                        if (!backend.undo() || !backend.undo() || clip()!=sourceBefore) return failed(840);

                        // A guard would strand an unmarked manual group to its
                        // right. Do not silently leave that group uneditable.
                        auto neighbour=manual;
                        for (auto& k:neighbour.keys) k.frame+=102;
                        backend.selectClip(otherId);
                        if (!backend.setVisual(QString::fromStdString(manduo::toJson(neighbour).dump()),false) ||
                            !reject(otherId,288) || !backend.undo()) return failed(841);
                        if (!backend.setTimelineGain(otherId,-48,backend.revision()) ||
                            !reject(otherId,288) || !backend.undo()) return failed(834);
                        for (const auto speedJson:{
                            R"({"keys":[{"source":12,"speed":1},{"source":216,"speed":2}]})",
                            R"({"keys":[{"source":12,"speed":1},{"source":72,"speed":1,"holdFrames":8},{"source":216,"speed":1}]})"})
                            if (!backend.setSpeedCurve(otherId,speedJson,false) ||
                                !reject(otherId,288) || !backend.undo()) return failed(835);
                        // The same placement succeeds once the destination is unlocked.
                        if (!backend.dropOnTimeline(asset,264,"A2")) return failed(836);
                        const auto lockedId=lastAudio(1)["clipId"].toString();
                        if (!backend.setTrackLocked("A2",true) || !reject(lockedId,288) ||
                            !backend.setTrackLocked("A2",false) || !transfer(lockedId,288,backend.revision()) ||
                            !backend.undo() || !backend.setTrackLocked("A1",true) || !reject(lockedId,288))
                            return failed(837);
                        std::cout<<"PASS transfer trim, 2x speed, total dB, guards, manual handles, groups, overlap, stale and locks"<<std::endl;
                    }
