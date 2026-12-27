                    {
                        auto loadCopyKeys=[&](QJsonArray points) {
                            backend.selectClip(id);
                            auto t=clip()["transform"].toObject();
                            t["keys"]=points;
                            return backend.setVisual(QJsonDocument(t).toJson(),false);
                        };
                        auto copyGroups=[&] {
                            QList<int> result;
                            const auto points=backend.timelineGainKeys(id,backend.revision(),"read",-1,0,0)["points"].toList();
                            for (const auto& p:points) if (p.toMap().value("group").toBool())
                                result.append(p.toMap().value("source").toInt());
                            return result;
                        };
                        auto refused=[&](int b,int at,int dx,int expectedRev=-1) {
                            const auto before=clip();
                            const auto rev=backend.revision();
                            return !backend.timelineGainKeys(id,expectedRev<0?rev:expectedRev,"copyGroup",b,at,dx)["ok"].toBool()
                                && backend.revision()==rev && clip()==before;
                        };
                        // A stand-alone manual quartet may have both a sloping middle
                        // and unequal outer gains. Inserting to its left must not
                        // invalidate it or convert its original points to tagged keys.
                        const QJsonArray manual{QJsonObject{{"frame",100},{"gainDb",0.}},
                            QJsonObject{{"frame",106},{"gainDb",-6.}},QJsonObject{{"frame",130},{"gainDb",-9.}},
                            QJsonObject{{"frame",136},{"gainDb",-1.5}}};
                        if (!loadCopyKeys(manual) || !refused(106,118,-101)) return failed(740);
                        const auto originalKeys=keys();
                        const auto oldRev=backend.revision();
                        if (!backend.timelineGainKeys(id,oldRev,"copyGroup",106,118,-96)["ok"].toBool() ||
                            backend.revision()!=oldRev+1 || copyGroups()!=QList<int>{10,106} ||
                            !refused(106,118,60,oldRev)) return failed(741);
                        const auto twins=keys();
                        if (twins.size()!=8) return failed(742);
                        for (int i=0;i<4;++i) {
                            const auto k=twins.at(i).toObject();
                            if (twins.at(i+4)!=originalKeys.at(i) ||
                                k["frame"].toInt()!=manual.at(i).toObject()["frame"].toInt()-96 ||
                                k["gainDb"]!=originalKeys.at(i).toObject()["gainDb"]) return failed(743);
                            if (i==1 || i==2) {
                                const auto v=k["propCurves"].toObject()["volume"].toObject();
                                if (v["gainRangeBegin"].toInt()!=4 || v["gainRangeEnd"].toInt()!=40) return failed(744);
                            }
                        }
                        for (int b:{10,106}) {
                            auto wanted=twins;
                            for (int i:{1,2}) {
                                const int j=i+(b==10?0:4);
                                auto k=wanted.at(j).toObject();
                                k["gainDb"]=k["gainDb"].toDouble()+2;
                                wanted[j]=k;
                            }
                            if (!backend.timelineGainKeys(id,backend.revision(),"moveSegment",b,b+12,2)["ok"].toBool()
                                || keys()!=wanted || !backend.undo() || keys()!=twins) return failed(745);
                        }

                        auto dip=[](int a,int d) {
                            QJsonArray points;
                            for (int f:{a,a+6,d-6,d}) {
                                QJsonObject k{{"frame",f},{"gainDb",f==a || f==d?0.:-6.}};
                                if (f!=a && f!=d) k["propCurves"]=QJsonObject{{"volume",QJsonObject{
                                    {"gainRangeBegin",a},{"gainRangeEnd",d}}}};
                                points.append(k);
                            }
                            return points;
                        };
                        auto pair=dip(12,48);
                        const auto neighbour=dip(72,156);
                        for (const auto& k:neighbour) pair.append(k);
                        if (!loadCopyKeys(pair) || copyGroups()!=QList<int>{18,78}) return failed(746);
                        // Zero, self-overlap, touching either group, intervening
                        // keys, an empty stretch inside a group, and beyond the clip.
                        for (int dx:{0,6,36,46,76,144,192})
                            if (!refused(18,30,dx)) return failed(747);
                        const auto beforeJump=keys();
                        if (!backend.timelineGainKeys(id,backend.revision(),"copyGroup",18,30,156)["ok"].toBool() ||
                            copyGroups()!=QList<int>{18,78,174}) return failed(748);
                        auto jumped=keys();
                        if (jumped.size()!=12) return failed(749);
                        for (int i=3;i>=0;--i) {
                            auto k=beforeJump.at(i).toObject();
                            k["frame"]=k["frame"].toInt()+156;
                            if (i==1 || i==2) {
                                auto props=k["propCurves"].toObject(),v=props["volume"].toObject();
                                v["gainRangeBegin"]=168;
                                v["gainRangeEnd"]=204;
                                props["volume"]=v;
                                k["propCurves"]=props;
                            }
                            if (jumped.takeAt(8+i).toObject()!=k) return failed(750);
                        }
                        if (jumped!=beforeJump || !backend.undo() || keys()!=beforeJump) return failed(751);
                        if (!loadCopyKeys(dip(12,48))) return failed(752);
                        const auto normalClip=clip();
                        if (!backend.setSpeedCurve(id,R"({"keys":[{"source":0,"speed":2},{"source":240,"speed":2}]})",false)
                            || !backend.timelineGainKeys(id,backend.revision(),"copyGroup",18,15,36)["ok"].toBool()
                            || copyGroups()!=QList<int>{18,90} || !backend.undo() || !backend.undo() ||
                            clip()!=normalClip) return failed(753);
                        backend.selectClip(id);
                        if (!backend.setSpeedCurve(id,R"({"keys":[{"source":0,"speed":1},{"source":240,"speed":2}]})",false)
                            || !refused(18,28,68) || !backend.undo() || clip()!=normalClip ||
                            !backend.setTrackLocked("A1",true) || !refused(18,30,72)) return failed(754);
                        std::cout<<"PASS manual copy independence, collision checks, jump, speed, stale and lock"<<std::endl;
                    }
