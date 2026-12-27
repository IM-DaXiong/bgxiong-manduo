                    {
                        // Only an intact group may slide. Neither a clipped subset nor
                        // the four points straddling a seam form a new group.
                        auto point=[](int f,int a=-1,int d=-1) {
                            QJsonObject k{{"frame",f},{"gainDb",a<0?0.:-6.}};
                            if (a>=0) k["propCurves"]=QJsonObject{{"volume",QJsonObject{
                                {"gainRangeBegin",a},{"gainRangeEnd",d}}}};
                            return k;
                        };
                        auto loadPoints=[&](QJsonArray points) {
                            backend.selectClip(id);
                            auto t=clip()["transform"].toObject();
                            t["keys"]=points;
                            return backend.setVisual(QJsonDocument(t).toJson(),false);
                        };
                        auto groups=[&] {
                            QList<int> result;
                            const auto points=backend.timelineGainKeys(id,backend.revision(),"read",-1,0,0)["points"].toList();
                            for (const auto& p:points) if (p.toMap().value("group").toBool())
                                result.append(p.toMap().value("source").toInt());
                            return result;
                        };
                        auto rejectSlide=[&](int b,int at) {
                            const auto before=clip();
                            const auto rev=backend.revision();
                            return !backend.timelineGainKeys(id,rev,"moveGroup",b,at,3)["ok"].toBool() &&
                                backend.revision()==rev && clip()==before;
                        };
                        const QJsonArray manual{point(12),QJsonObject{{"frame",18},{"gainDb",-6.}},
                                                QJsonObject{{"frame",90},{"gainDb",-6.}},point(96)};
                        if (!loadPoints(manual) || groups()!=QList<int>{18}) return failed(670);
                        auto expected=keys();
                        for (int i=0;i<4;++i) {
                            auto k=expected.at(i).toObject();
                            k["frame"]=k["frame"].toInt()+7;
                            expected[i]=k;
                        }
                        const auto oldRevision=backend.revision();
                        if (!backend.timelineGainKeys(id,oldRevision,"moveGroup",18,54,7)["ok"].toBool() ||
                            keys()!=expected || groups()!=QList<int>{25} ||
                            backend.timelineGainKeys(id,oldRevision,"moveGroup",25,61,3)["ok"].toBool() ||
                            keys()!=expected) return failed(671);

                        const QJsonArray firstDip{point(12),point(18,12,96),point(90,12,96),point(96)};
                        auto paired=firstDip;
                        for (auto p:{point(108),point(114,108,192),point(186,108,192),point(192)}) paired.append(p);
                        if (!loadPoints(paired) || groups()!=QList<int>{18,114} || !rejectSlide(96,102)) return failed(672);
                        const auto adjacent=keys();
                        for (const int offset:{0,4}) {
                            const int sign=offset?-1:1;
                            if (!backend.timelineGainKeys(id,backend.revision(),"moveGroup",offset?114:18,
                                offset?150:54,sign*80)["ok"].toBool()) return failed(673);
                            const auto moved=keys();
                            if (moved.size()!=8) return failed(674);
                            for (int i=0;i<8;++i) {
                                if (i<offset || i>=offset+4) {
                                    if (moved.at(i)!=adjacent.at(i)) return failed(675);
                                } else if (moved.at(i).toObject()["frame"].toInt()!=
                                           adjacent.at(i).toObject()["frame"].toInt()+sign*11) return failed(676);
                            }
                            if (!backend.undo() || keys()!=adjacent) return failed(677);
                        }
                        auto shared=firstDip;
                        for (auto p:{point(114,96,192),point(186,96,192),point(192)}) shared.append(p);
                        if (!loadPoints(shared) || !groups().isEmpty() || !rejectSlide(18,54) ||
                            !rejectSlide(114,150)) return failed(678);
                        auto extra=firstDip;
                        extra.insert(1,point(15));
                        if (!loadPoints(extra) || !groups().isEmpty() || !rejectSlide(18,54)) return failed(679);

                        if (!loadPoints(firstDip) || groups()!=QList<int>{18}) return failed(680);
                        const auto normal=clip();
                        if (!backend.setSpeedCurve(id,R"({"keys":[{"source":0,"speed":2},{"source":240,"speed":2}]})",false) ||
                            !backend.timelineGainKeys(id,backend.revision(),"moveGroup",18,27,7)["ok"].toBool())
                            return failed(683);
                        const auto fastKeys=keys();
                        for (int i=0;i<4;++i)
                            if (fastKeys[i].toObject()["frame"].toInt()!=firstDip.at(i).toObject()["frame"].toInt()+14)
                                return failed(684);
                        if (!backend.undo() || !backend.undo() || clip()!=normal ||
                            !backend.setSpeedCurve(id,R"({"keys":[{"source":0,"speed":1},{"source":240,"speed":2}]})",false) ||
                            !rejectSlide(18,42) || !backend.undo() || clip()!=normal) return failed(685);
                        if (!backend.setSpeedCurve(id,R"({"keys":[{"source":0,"speed":1},{"source":60,"speed":1,"holdFrames":12},{"source":240,"speed":1}]})",false) ||
                            !rejectSlide(18,42) || !backend.undo() || clip()!=normal) return failed(686);
                        std::cout<<"PASS 2x timing and speed ramp / hold protection"<<std::endl;
                        backend.selectClip(id);
                        if (!backend.trimSelected(16,216,id)) return failed(681);
                        settle();
                        if (!groups().isEmpty() || !rejectSlide(18,38) || !backend.undo() ||
                            !backend.setTrackLocked("A1",true) || !rejectSlide(18,54)) return failed(682);
                        std::cout<<"PASS manual slides, neighbouring limits, shared edges, extra points, trim, stale revision and lock"<<std::endl;
                    }
