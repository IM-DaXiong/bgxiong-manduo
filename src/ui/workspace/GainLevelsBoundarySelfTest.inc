                    {
                        if (!backend.undo() || !matches(0.)) return failed(1250);
                        const auto originalRows=tracks("audioTracks");
                        const auto selectLevels=[&](int end,int lastRow) {
                            return backend.timelineGainSelection(backend.revision(),6,end,0,lastRow)
                                .value("groups").toList();
                        };
                        const auto levels=[&](const QVariantList& groups,double db,bool preview=false,int rev=-1) {
                            return backend.timelineGainKeys(id,rev<0?backend.revision():rev,
                                preview?"previewLevels":"moveLevels",24,36,db,QString(),groups);
                        };
                        const auto refused=[&](const QVariantList& groups,double db,int rev=-1) {
                            const auto before=backend.sequenceJson();
                            return !levels(groups,db,false,rev).value("ok").toBool() && backend.sequenceJson()==before;
                        };
                        const auto pair=selectLevels(204,1);
                        if (pair.size()!=2 || !refused(pair,0.) || !refused(pair,2.,backend.revision()-1) ||
                            !refused({pair.first(),pair.first()},2.) || !refused({pair.first()},2.)) return failed(1251);
                        for (const auto lane:{"A1","A2"}) {
                            if (!backend.setTrackLocked(lane,true) || !refused(pair,2.) || !backend.undo())
                                return failed(1252);
                        }
                        // The key's automation gain and the clip's static gain have
                        // separate domains. Test both ends of the shared key range.
                        if (!backend.setTimelineGain(id,-4.,backend.revision()) ||
                            !backend.setTimelineGain(targetId,3.5,backend.revision())) return failed(1253);
                        const auto baseA=clip(),baseB=target();
                        for (const double request:{120.,-120.}) {
                            // A2 starts at -1 and limits the boost. A1 starts at
                            // -5.2 and limits the cut. Neither is clamped alone.
                            const double wanted=request>0 ? 25. : -90.8;
                            const auto rev=backend.revision();
                            if (!backend.beginTimelineGesture()) return failed(1254);
                            const auto draft=levels(pair,request,true);
                            backend.cancelGainMarquee();
                            backend.endTimelineGesture();
                            const auto views=draft.value("views").toMap();
                            const auto seen=[&](const QString& cid,double expected) {
                                const auto points=views.value(cid).toMap().value("view").toMap().value("points").toList();
                                if (points.size()!=4) return false;
                                for (int i=0;i<4;++i) {
                                    const double level=i==1 || i==2 ? expected : 0.;
                                    if (std::abs(points.at(i).toMap().value("db",999.).toDouble()-level)>1e-7) return false;
                                }
                                return true;
                            };
                            if (std::abs(draft.value("delta",999.).toDouble()-wanted)>1e-7 ||
                                !seen(id,-5.2+wanted) || !seen(targetId,-1.+wanted) ||
                                backend.revision()!=rev || clip()!=baseA || target()!=baseB) return failed(1255);
                            const auto savedLevels=levels(pair,request);
                            if (!savedLevels.value("ok").toBool() || backend.revision()!=rev+1 ||
                                std::abs(savedLevels.value("delta",999.).toDouble()-wanted)>1e-7 ||
                                !checkedTrack(baseA,clip(),wanted) || !checkedTrack(baseB,target(),wanted) ||
                                tracks("videoTracks")!=video) return failed(1256);
                            if (!refused(pair,request) || !backend.undo() || clip()!=baseA || target()!=baseB)
                                return failed(1257);
                        }
                        if (!backend.undo() || !backend.undo() || !matches(0.)) return failed(1258);

                        // Three untagged manual groups. The first has a sloping
                        // middle and the third is only partly inside the marquee.
                        manduo::Transform manual;
                        for (const int a:{12,84,156}) {
                            for (const int f:{a,a+12,a+36,a+60}) {
                                manduo::MotionKey k;
                                k.frame=f;
                                if (f==a+12 || f==a+36) k.gainDb=a==12 ? (f==a+12?-8.:-6.) : -7.;
                                k.x=f*.25;
                                k.curve="custom";
                                k.outHandle={3.,.45};
                                k.inHandle={-2.,-.1};
                                manual.keys.push_back(k);
                            }
                        }
                        backend.selectClip(id);
                        if (!backend.setVisual(QString::fromStdString(manduo::toJson(manual).dump()),false))
                            return failed(1259);
                        const auto unmarked=clip();
                        const auto sameClip=selectLevels(172,0);
                        if (sameClip.size()!=2 || !refused(sameClip,0.) || clip()!=unmarked) return failed(1260);
                        // +7 straddles unity in the first group and flattens
                        // the second. Both must still be selectable for +3.
                        for (const double delta:{7.,3.}) {
                            const auto rev=backend.revision();
                            if (!levels(selectLevels(172,0),delta).value("ok").toBool() ||
                                backend.revision()!=rev+1 || selectLevels(172,0).size()!=2 ||
                                selectLevels(225,0).size()!=3 || target()!=initialTarget) return failed(1261);
                            auto actual=nlohmann::json::parse(QJsonDocument(clip()["transform"].toObject())
                                .toJson().toStdString()).get<manduo::Transform>();
                            if (actual.keys.size()!=manual.keys.size()) return failed(1262);
                            for (const int i:{1,2,5,6}) {
                                auto& key=actual.keys[i];
                                const auto v=key.propCurves.find("volume");
                                if (v==key.propCurves.end() || v->second.gainRangeBegin!=(i<4?12:84) ||
                                    v->second.gainRangeEnd!=(i<4?72:144) || !v->second.curve.empty() ||
                                    key.gainDb!=manual.keys[i].gainDb+(delta==7.?7.:10.)) return failed(1263);
                                key.propCurves.erase(v);
                                key.gainDb=manual.keys[i].gainDb;
                            }
                            if (actual!=manual) return failed(1264);
                        }
                        if (!backend.undo() || !backend.undo() || clip()!=unmarked || !backend.undo() ||
                            tracks("audioTracks")!=originalRows || !matches(0.)) return failed(1265);
                        backend.selectClip(id);
                        backend.setPlayhead(72);
                        settle();
                        std::cout<<"PASS shared gain limits, locked and stale edits, manual dips through unity and undo"<<std::endl;
                    }
                    {
                        // Leave the pressed track and drift sideways after a
                        // vertical start. Release must not become a transfer.
                        const auto rev=backend.revision();
                        if (!selectWave(id,6,targetId,204) || !press(id,0) ||
                            !adjust(4,-6.8,{})) return failed(1291);
                        auto* lower=lookup(root,"timelineClip."+targetId);
                        if (!lower) return failed(1292);
                        destination={start.x()+120.,lower->mapToScene({0,lower->height()/2}).y()};
                        mouse(QEvent::MouseMove,destination);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label || !label->property("text").toString().contains("-90.8 dB") ||
                            !displayed(-90.8) || !matches(0.)) return failed(1293);
                        mouse(QEvent::MouseButtonRelease,destination);
                        if (backend.revision()!=rev+1 || !matches(-90.8) || !backend.undo() ||
                            !matches(0.)) return failed(1294);
                        // Two clips on the same track and another clip on
                        // the other track. Grab the rightmost group.
                        if (!backend.dropOnTimeline(asset,264,"A1")) return failed(1295);
                        auto other=[&]{return tracks("audioTracks").first().toObject()["clips"].toArray().last().toObject();};
                        const auto otherId=other()["clipId"].toString();
                        if (otherId==id || !addGroup(otherId,12,gain,1.) ||
                            !backend.setTimelineGain(otherId,-3.,backend.revision())) return failed(1296);
                        backend.selectClip(targetId);
                        backend.setPlayhead(72);
                        timeline->setProperty("scrollX",0.);
                        settle();
                        const auto before=other();
                        const auto original=tracks("audioTracks");
                        const auto rev3=backend.revision();
                        if (!selectWave(targetId,6,otherId,204) || !press(otherId,0)) return failed(1297);
                        destination=start-QPointF(0.,4.);
                        mouse(QEvent::MouseMove,destination);
                        label=lookup(root,"timelineGainReading");
                        if (!label || !label->property("text").toString().contains("+4.2 dB") ||
                            !label->property("text").toString().contains(QStringLiteral("3 组")) ||
                            tracks("audioTracks")!=original || !displayed(4.2) ||
                            !capture("levels-three.png")) return failed(1298);
                        mouse(QEvent::MouseButtonRelease,destination);
                        if (backend.revision()!=rev3+1 || !matches(4.2) || !checkedTrack(before,other(),4.2) ||
                            !backend.undo() || tracks("audioTracks")!=original) return failed(1299);
                        std::cout<<"PASS vertical lock across rows, three clips in two tracks, static gain and undo"<<std::endl;
                    }
