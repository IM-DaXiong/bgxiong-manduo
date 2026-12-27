                    {
                        // Three independent ranges and a loose point in a gap.
                        // Only the first two are selected. Grab the second one.
                        manduo::Transform fixture;
                        auto dip=[&](int a,int b,int c,int d,double db,double bend) {
                            for (const int f:{a,b,c,d}) {
                                manduo::MotionKey key;
                                key.frame=f;
                                auto& v=key.propCurves["volume"];
                                v.curve="linear";
                                if (f==b || f==c) {
                                    key.gainDb=db;
                                    v.gainRangeBegin=a;
                                    v.gainRangeEnd=d;
                                }
                                if (f==a || f==c) {
                                    v.curve="custom";
                                    v.outHandle={double(f==a?b-a:d-c)/3.,std::max(0.,f==a?bend:-bend)};
                                } else v.inHandle={-double(f==b?b-a:d-c)/3.,std::min(0.,f==b?bend:-bend)};
                                fixture.keys.push_back(key);
                            }
                        };
                        dip(12,18,36,48,-8.,.7);
                        dip(73,79,85,97,-5.,-.5);
                        fixture.keys.push_back(manduo::MotionKey{159});
                        dip(192,198,204,216,-3.,.3);
                        backend.selectClip(id);
                        if (!backend.setVisual(QString::fromStdString(manduo::toJson(fixture).dump()),false))
                            return failed(1020);
                        auto curveOf=[](const QJsonObject& item) {
                            const auto bytes=QJsonDocument(item["transform"].toObject()).toJson();
                            return nlohmann::json::parse(bytes.toStdString()).get<manduo::Transform>();
                        };
                        const auto sourceStart=clip(),targetStart=target();
                        const auto videoStart=tracks("videoTracks");
                        const QVariantList selected{18,79};
                        auto batch=[&](const QString& action,const QString& dest,int dx,const QVariantList& groups,int rev=-1) {
                            return backend.timelineGainKeys(id,rev<0?backend.revision():rev,action,79,82,dx,dest,groups);
                        };
                        auto rejected=[&](const QString& action,const QString& dest,int dx,const QVariantList& groups,int rev=-1) {
                            const auto before=backend.sequenceJson();
                            return !batch(action,dest,dx,groups,rev)["ok"].toBool() && before==backend.sequenceJson();
                        };
                        auto marked=[](const QVariantMap& draft) {
                            QList<int> result;
                            for (const auto& p:draft.value("points").toList()) if (p.toMap().value("copied").toBool())
                                result.append(p.toMap().value("source").toInt());
                            return result;
                        };
                        // Invalid group lists must never fall back to moving one group.
                        for (const auto& invalid:{QVariantList{79},QVariantList{79,18},QVariantList{79,79},
                                 QVariantList{18,198},QVariantList{19,79},QVariantList{18.25,79}})
                            if (!rejected("moveGroup",id,6,invalid)) return failed(1021);
                        if (!rejected("moveGroup",id,6,selected,backend.revision()-1) ||
                            !rejected("moveGroup",id,-13,selected) || !rejected("moveGroup",id,95,selected) ||
                            !rejected("copyGroup",id,95,selected) || !rejected("copyGroup",id,60,selected))
                            return failed(1022);
                        // A move may land over the old position of another selected
                        // group. A copy at +90 must not highlight the point at 159.
                        for (const bool duplicate:{false,true}) {
                            const int dx=duplicate?90:60;
                            const auto rev=backend.revision();
                            if (!backend.beginTimelineGesture()) return failed(1023);
                            const auto draft=batch(duplicate?"previewCopy":"previewGroup",id,dx,selected);
                            const auto conflict=batch(duplicate?"previewCopy":"previewGroup",id,95,selected);
                            backend.endTimelineGesture();
                            QList<int> expected;
                            for (int i=0;i<8;++i) expected.append(int(fixture.keys[i].frame)+dx);
                            if (marked(draft)!=expected || !marked(conflict).isEmpty() ||
                                backend.revision()!=rev || clip()!=sourceStart) return failed(1024);
                            if (!batch(duplicate?"copyGroup":"moveGroup",id,dx,selected)["ok"].toBool() ||
                                backend.revision()!=rev+1 || target()!=targetStart) return failed(1025);
                            const auto result=curveOf(clip());
                            if (result.keys.size()!=(duplicate?21:13)) return failed(1026);
                            for (const auto& k:fixture.keys)
                                if ((duplicate || k.frame>=159) && std::find(result.keys.begin(),result.keys.end(),k)==result.keys.end())
                                    return failed(1027);
                            for (int i=0;i<8;++i) {
                                const auto& key=fixture.keys[i];
                                if (std::none_of(result.keys.begin(),result.keys.end(),[&](const auto& k) {
                                    return k.frame==key.frame+dx && k.gainDb==key.gainDb;
                                })) return failed(1028);
                            }
                            for (int i=24;i<=194;++i) {
                                const auto t=i*.5;
                                if (std::abs(manduo::motionAt(result,t+dx).gainDb-
                                             manduo::motionAt(fixture,t).gainDb)>1e-6) return failed(1029);
                            }
                            if (!backend.undo() || clip()!=sourceStart) return failed(1030);
                        }
                        if (!batch("moveGroup",id,6,QVariantList{18,79,198})["ok"].toBool()) return failed(1031);
                        const auto three=curveOf(clip());
                        if (three.keys.size()!=fixture.keys.size()) return failed(1032);
                        for (size_t j=0;j<three.keys.size();++j) {
                            const auto f=fixture.keys[j].frame;
                            if (three.keys[j].frame!=f+(f==159?0:6)) return failed(1033);
                        }
                        if (!backend.undo() || clip()!=sourceStart) return failed(1046);
                        // One frame between D and the next A. Neither of the
                        // target's level guards can take an arriving frame.
                        auto adjacent=fixture;
                        for (int i=4;i<8;++i) {
                            auto& k=adjacent.keys[i];
                            k.frame-=24;
                            auto& v=k.propCurves["volume"];
                            if (v.gainRangeBegin>=0) {
                                v.gainRangeBegin-=24;
                                v.gainRangeEnd-=24;
                            }
                        }
                        backend.selectClip(id);
                        if (!backend.setVisual(QString::fromStdString(manduo::toJson(adjacent).dump()),false) ||
                            !backend.setTimelineGain(targetId,-6,backend.revision())) return failed(1047);
                        for (const auto action:{"moveGroup","copyGroup"}) {
                            if (!backend.timelineGainKeys(id,backend.revision(),action,55,58,0,targetId,
                                                          QVariantList{18,55})["ok"].toBool()) return failed(1048);
                            const auto curve=curveOf(target());
                            if (curve.keys.size()!=10 || curve.keys[4].frame!=48 || curve.keys[5].frame!=49)
                                return failed(1049);
                            for (int i=0;i<240;++i) {
                                const auto expected=i<12 || i>73 ? -6. : manduo::motionAt(adjacent,i).gainDb;
                                if (std::abs(manduo::motionAt(curve,i).gainDb-6.-expected)>1e-6) return failed(1050);
                            }
                            if (!backend.undo()) return failed(1051);
                        }
                        if (!backend.undo() || !backend.undo() || clip()!=sourceStart || target()!=targetStart)
                            return failed(1052);
                        std::cout<<"PASS one-frame spacing with different base gains"<<std::endl;
                        if (!backend.setTimelineGain(id,-2,backend.revision()) ||
                            !backend.setTimelineGain(targetId,-6,backend.revision()) ||
                            !backend.trimSelected(6,234,targetId)) return failed(1034);

                        // At half speed, each dip can fit separately but their
                        // 61-frame start-to-start spacing cannot be represented.
                        if (!backend.setSpeedCurve(targetId,
                                R"({"keys":[{"source":6,"speed":0.5},{"source":234,"speed":0.5}]})",false) ||
                            !rejected("moveGroup",targetId,12,selected) || !rejected("copyGroup",targetId,12,selected) ||
                            !backend.undo()) return failed(1035);
                        if (!backend.setSpeedCurve(targetId,
                                R"({"keys":[{"source":6,"speed":2},{"source":234,"speed":2}]})",false))
                            return failed(1036);
                        for (const auto lane:{"A1","A2"})
                            if (!backend.setTrackLocked(lane,true) || !rejected("moveGroup",targetId,12,selected) ||
                                !backend.setTrackLocked(lane,false)) return failed(1037);
                        // Just the second group hits an existing point. Nothing
                        // from the first group may be saved on either clip.
                        if (!backend.timelineGainKeys(targetId,backend.revision(),"add",-1,97,0)["ok"].toBool() ||
                            !rejected("moveGroup",targetId,12,selected) || !rejected("copyGroup",targetId,12,selected) ||
                            !backend.undo()) return failed(1038);
                        const auto sourceBase=clip(),targetBase=target();
                        auto remaining=fixture;
                        remaining.keys.erase(remaining.keys.begin(),remaining.keys.begin()+8);
                        for (const bool duplicate:{true,false}) {
                            const auto rev=backend.revision();
                            if (!backend.beginTimelineGesture()) return failed(1039);
                            const auto draft=batch(duplicate?"previewCopy":"previewGroup",targetId,12,selected);
                            backend.endTimelineGesture();
                            if (marked(draft)!=QList<int>{42,54,90,114,164,176,188,212} ||
                                (!duplicate && draft["sourceView"].toMap().value("points").toList().size()!=5) ||
                                clip()!=sourceBase || target()!=targetBase || backend.revision()!=rev) return failed(1040);
                            if (!batch(duplicate?"copyGroup":"moveGroup",targetId,12,selected)["ok"].toBool() ||
                                backend.revision()!=rev+1 || tracks("videoTracks")!=videoStart) return failed(1041);
                            const auto movedSource=clip(),movedTarget=target();
                            if ((duplicate?movedSource!=sourceBase:curveOf(movedSource)!=remaining) ||
                                movedSource["audio"]!=sourceBase["audio"] || movedTarget["audio"]!=targetBase["audio"] ||
                                movedTarget["speed"]!=targetBase["speed"]) return failed(1042);
                            const auto result=curveOf(movedTarget);
                            if (result.keys.size()!=12) return failed(1043);
                            for (int f=6;f<234;++f) {
                                const double t=(f-18)*.5;
                                const double db=(t>=12 && t<=48) || (t>=73 && t<=97)
                                    ? -2.+manduo::motionAt(fixture,t).gainDb : -6.;
                                if (std::abs(-6.+manduo::motionAt(result,f).gainDb-db)>1e-6)
                                    return failed(1044);
                            }
                            if (!backend.undo() || clip()!=sourceBase || target()!=targetBase ||
                                !backend.redo() || clip()!=movedSource || target()!=movedTarget ||
                                !backend.undo() || clip()!=sourceBase || target()!=targetBase) return failed(1045);
                        }
                        std::cout<<"PASS batch self-overlap, collisions, spacing, 3 groups, trim, 2x, guards and rollback"<<std::endl;
                    }
