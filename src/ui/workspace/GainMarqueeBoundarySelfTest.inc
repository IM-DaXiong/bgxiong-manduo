                    {
                        if (!backend.undo() || !backend.undo() || !matches(0)) return failed(1150);
                        const auto originalRows=tracks("audioTracks");
                        const auto selectPair=[&] {
                            return backend.timelineGainSelection(backend.revision(),6,84,0,1).value("groups").toList();
                        };
                        const auto chosen=selectPair();
                        const auto contains=[](const QVariantList& list,const QString& cid,int inner) {
                            return std::any_of(list.begin(),list.end(),[&](const QVariant& entry) {
                                const auto group=entry.toMap();
                                return group.value("id").toString()==cid && group.value("inner").toInt()==inner;
                            });
                        };
                        if (chosen.size()!=2 || !contains(chosen,id,24) || !contains(chosen,targetId,30) ||
                            backend.timelineGainSelection(backend.revision(),6,77,0,1).value("groups").toList().size()>1)
                            return failed(1151);
                        const auto transfer=[&](const QString& action,int dx,const QVariantList& selection,int rev=-1) {
                            return backend.timelineGainKeys(id,rev<0?backend.revision():rev,action,24,36,dx,targetId,selection);
                        };
                        const auto rejected=[&](const QVariantList& selection,int dx,int rev=-1) {
                            const auto before=backend.sequenceJson();
                            for (const auto action:{"moveGroup","copyGroup"})
                                if (transfer(action,dx,selection,rev).value("ok").toBool() ||
                                    backend.sequenceJson()!=before) return false;
                            return true;
                        };
                        // An empty secondary destination cannot degrade to one successful drop.
                        if (!rejected(chosen,96) || !backend.dropOnTimeline(asset,0,"A3")) return failed(1152);
                        const auto third=[&] {
                            return tracks("audioTracks").at(2).toObject()["clips"].toArray().at(0).toObject();
                        };
                        const auto thirdId=third()["clipId"].toString();
                        if (thirdId.isEmpty() || !rejected(chosen,96,backend.revision()-1) ||
                            !rejected({chosen.first(),chosen.first()},96) || !rejected(chosen,162)) return failed(1153);
                        for (const auto lane:{"A1","A2","A3"}) {
                            if (!backend.setTrackLocked(lane,true) || !rejected(chosen,96) || !backend.undo())
                                return failed(1154);
                        }
                        // Only the group bound for A3 hits this point.
                        if (!backend.timelineGainKeys(thirdId,backend.revision(),"add",-1,132,0).value("ok").toBool() ||
                            !rejected(chosen,96) || !backend.undo()) return failed(1155);
                        const auto base=tracks("audioTracks");
                        const auto marked=[](const QVariantMap& views,const QString& cid) {
                            QList<int> result;
                            const auto points=views.value(cid).toMap().value("view").toMap().value("points").toList();
                            for (const auto& p:points)
                                if (p.toMap().value("copied").toBool()) result.append(p.toMap().value("frame").toInt());
                            return result;
                        };
                        // Moving vertically must free A2 before A1 arrives. Copying
                        // keeps A2 in place and so requires an unoccupied time.
                        for (const bool duplicate:{false,true}) {
                            const int dx=duplicate?96:0;
                            const int rev=backend.revision();
                            if (!backend.beginTimelineGesture()) return failed(1156);
                            const auto draft=transfer(duplicate?"previewCopy":"previewGroup",dx,chosen);
                            const auto views=draft.value("views").toMap();
                            backend.cancelGainMarquee();
                            backend.endTimelineGesture();
                            if (!draft.value("copyError").toString().isEmpty() || draft.value("offset",-1).toDouble()!=dx ||
                                marked(views,targetId)!=QList<int>{12+dx,24+dx,48+dx,72+dx} ||
                                marked(views,thirdId)!=QList<int>{18+dx,30+dx,54+dx,78+dx} ||
                                backend.revision()!=rev || tracks("audioTracks")!=base) return failed(1157);
                            if (!transfer(duplicate?"copyGroup":"moveGroup",dx,chosen).value("ok").toBool() ||
                                backend.revision()!=rev+1 || tracks("videoTracks")!=video) return failed(1158);
                            if (clip()!=(duplicate?initial:emptySource) || keys(target()).size()!=(duplicate?8:4) ||
                                (duplicate && !checkGroup(target(),0,18,2,gain2,-1.)) ||
                                !checkGroup(target(),duplicate?1:0,12+dx,2,gain,1.) ||
                                keys(third()).size()!=4 || !checkGroup(third(),0,18+dx,2,gain2,-1.)) return failed(1159);
                            const auto applied=tracks("audioTracks");
                            if (!backend.undo() || tracks("audioTracks")!=base || !backend.redo() ||
                                tracks("audioTracks")!=applied || !backend.undo() || tracks("audioTracks")!=base)
                                return failed(1160);
                        }
                        // A2's departing dip lies under the incoming group's right
                        // guard. The guard must sample A2 after the old dip is lifted.
                        if (!backend.setTimelineGain(targetId,-2,backend.revision()) ||
                            !backend.setTimelineGain(thirdId,-6,backend.revision()) ||
                            !transfer("moveGroup",0,chosen).value("ok").toBool()) return failed(1161);
                        const auto curveOf=[](const QJsonObject& item) {
                            const auto bytes=QJsonDocument(item["transform"].toObject()).toJson();
                            return nlohmann::json::parse(bytes.toStdString()).get<manduo::Transform>();
                        };
                        const auto beforeA=curveOf(initial),beforeB=curveOf(initialTarget);
                        const auto nowB=curveOf(target()),nowC=curveOf(third());
                        for (int f=0;f<240;++f) {
                            const double b=f>=12 && f<=72?manduo::motionAt(beforeA,f).gainDb:-2.;
                            const double c=f>=18 && f<=78?manduo::motionAt(beforeB,f).gainDb-2.:-6.;
                            if (std::abs(manduo::motionAt(nowB,f).gainDb-2.-b)>1e-6 ||
                                std::abs(manduo::motionAt(nowC,f).gainDb-6.-c)>1e-6) return failed(1162);
                        }
                        if (!backend.undo() || !backend.undo() || !backend.undo() || tracks("audioTracks")!=base)
                            return failed(1163);
                        // Align both B frames to 24. Anchor identity includes clip ID.
                        if (!backend.timelineGainKeys(targetId,backend.revision(),"moveGroup",30,42,-6)
                                .value("ok").toBool()) return failed(1164);
                        const auto aligned=selectPair();
                        if (aligned.size()!=2 || !contains(aligned,id,24) || !contains(aligned,targetId,24) ||
                            !transfer("moveGroup",0,aligned).value("ok").toBool() || clip()!=emptySource ||
                            !checkGroup(target(),0,12,2,gain,1.) || !checkGroup(third(),0,12,2,gain2,-1.))
                            return failed(1165);
                        if (!backend.undo() || !backend.undo() || !backend.undo() ||
                            tracks("audioTracks")!=originalRows || !matches(0)) return failed(1166);
                        backend.selectClip(id);
                        backend.setPlayhead(72);
                        settle();
                        std::cout<<"PASS three-row shift and copy, shared B frames, locks, collision, guards and undo"<<std::endl;
                    }
                    // Frame 24 is now present on two clips of A1 separated by
                    // a gap. A diagonal marquee additionally includes A2.
                    {
                        if (!backend.dropOnTimeline(asset,264,"A1")) return failed(1180);
                        auto other=[&]{return tracks("audioTracks").first().toObject()["clips"].toArray().last().toObject();};
                        const auto otherId=other()["clipId"].toString();
                        if (otherId==id || !addGroup(otherId,12,2,-7.,-1.)) return failed(1181);
                        const auto original=tracks("audioTracks");
                        for (const bool copyAll:{false,true}) {
                            const auto from=copyAll?targetId:id;
                            backend.selectClip(from);
                            timeline->setProperty("scrollX",0.);
                            settle();
                            const auto rev=backend.revision();
                            if (!selectWave(from,6,otherId,84)) return failed(1182);
                            for (const auto& cid:{id,targetId,otherId}) {
                                for (int k=0;k<4;++k) {
                                    auto* key=grip(cid,k);
                                    if (!key || key->property("highlighted").toBool()!=(copyAll || cid!=targetId))
                                        return failed(1183);
                                }
                            }
                            if (copyAll && !capture("marquee-three.png")) return failed(1184);
                            if (!press(otherId,0,copyAll)) return failed(1185);
                            destination=start+QPointF(144.,0.);
                            mouse(QEvent::MouseMove,destination,copyAll);
                            const auto label=lookup(root,"timelineGainReading");
                            if (!label || !label->property("text").toString().contains(copyAll?
                                    QStringLiteral("3 组"):QStringLiteral("2 组")) ||
                                backend.revision()!=rev || tracks("audioTracks")!=original) return failed(1186);
                            if (copyAll && !capture("marquee-three-copy.png")) return failed(1187);
                            mouse(QEvent::MouseButtonRelease,destination,copyAll);
                            settle();
                            if (backend.revision()!=rev+1 || tracks("videoTracks")!=video ||
                                !checkGroup(clip(),copyAll?1:0,84,2,gain,1.) ||
                                !checkGroup(other(),copyAll?1:0,84,2,-7.,-1.) ||
                                keys(clip()).size()!=(copyAll?8:4) || keys(other()).size()!=(copyAll?8:4) ||
                                (copyAll ? !checkGroup(target(),1,90,2,gain2,-1.) ||
                                    !checkGroup(target(),0,18,2,gain2,-1.) || !checkGroup(clip(),0,12,2,gain,1.) ||
                                    !checkGroup(other(),0,12,2,-7.,-1.) : target()!=initialTarget)) return failed(1188);
                            if (!backend.undo() || tracks("audioTracks")!=original) return failed(1189);
                        }
                        std::cout<<"PASS mouse selection over a gap, 2 clips same lane, 3 clips across lanes and Alt copy"<<std::endl;
                    }
