#pragma once
#include <QFileDevice>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QVector>
#include <functional>
#include <stdexcept>

namespace navidog::ui {
struct PdfOutlineEntry { QString title; int page; bool group = true; };
// Incremental outlines for our own QPdfWriter output only. Existing objects,
// page streams, links and fonts remain byte-for-byte intact. No external PDFs.
inline void appendPdfOutlines(QFileDevice& file,const QVector<PdfOutlineEntry>& entries) {
    if (entries.isEmpty()) return;
    const auto error=[] { throw std::runtime_error("无法读取生成的 PDF 页面索引，未发布不完整文档"); };
    const auto size=file.size();
    if (!file.seek(qMax<qint64>(0,size-262144))) error();
    const auto tail=QString::fromLatin1(file.readAll());
    const auto start=QRegularExpression("startxref\\s+(\\d+)\\s+%%EOF\\s*$").match(tail);
    if (!start.hasMatch()) error();
    const auto previous=start.captured(1).toLongLong();
    if (!file.seek(previous) || file.readLine().trimmed()!="xref") error();
    const auto range=file.readLine().simplified().split(' ');
    if (range.size()!=2 || range[0]!="0") error();
    const int count=range[1].toInt();
    if (count<1 || count>2000000) error();
    QVector<qint64> offsets(count);
    for (int i=0;i<count;++i) {
        const auto line=file.readLine(128);
        if (line.size()<18) error();
        offsets[i]=line.left(10).toLongLong();
    }
    if (file.readLine().trimmed()!="trailer") error();
    const auto trailer=QString::fromLatin1(file.read(65536));
    const auto root=QRegularExpression("/Root\\s+(\\d+)\\s+0\\s+R").match(trailer);
    if (!root.hasMatch()) error();
    const auto object=[&](int id) {
        if (id<=0 || id>=offsets.size() || !file.seek(offsets[id])) { error(); return QString{}; }
        const auto bytes=file.read(65536);
        const auto end=bytes.indexOf("endobj");
        if (end<0 || !bytes.startsWith(QByteArray::number(id)+" 0 obj")) { error(); return QString{}; }
        return QString::fromLatin1(bytes.left(end));
    };
    const auto catalog=object(root.captured(1).toInt());
    const auto pagesRoot=QRegularExpression("/Pages\\s+(\\d+)\\s+0\\s+R").match(catalog);
    if (!pagesRoot.hasMatch()) error();
    QVector<int> pages;
    QSet<int> visited;
    std::function<void(int,int)> visit=[&](int id,int depth) {
        if (depth>64 || visited.contains(id)) error();
        visited.insert(id);
        const auto value=object(id);
        if (QRegularExpression("/Type\\s*/Page\\b").match(value).hasMatch()) { pages.push_back(id); return; }
        const auto kids=QRegularExpression("/Kids\\s*\\[([^]]*)\\]",QRegularExpression::DotMatchesEverythingOption).match(value);
        if (!kids.hasMatch()) error();
        auto refs=QRegularExpression("(\\d+)\\s+0\\s+R").globalMatch(kids.captured(1));
        while(refs.hasNext()) visit(refs.next().captured(1).toInt(),depth+1);
    };
    visit(pagesRoot.captured(1).toInt(),0);
    const int n=entries.size(),outline=count,newRoot=count+n+1;
    QVector<QVector<int>> children(n+1);
    QVector<int> parent(n,n),prev(n,-1),next(n,-1);
    int group=-1;
    for (int i=0;i<n;++i) {
        if(entries[i].page<1 || entries[i].page>pages.size()) error();
        if(entries[i].group) group=i;
        else if(group>=0) parent[i]=group;
        auto& siblings=children[parent[i]];
        if(!siblings.isEmpty()) {prev[i]=siblings.back();next[siblings.back()]=i;}
        siblings.push_back(i);
    }
    if(!file.seek(size)) error();
    QVector<qint64> added;
    const auto put=[&](const QByteArray& bytes) {if(file.write(bytes)!=bytes.size()) error();};
    const auto emitObject=[&](int id,const QByteArray& value) {
        added.push_back(file.pos());put(QByteArray::number(id)+" 0 obj\n"+value+"\nendobj\n");
    };
    const auto ref=[](int id) {return QByteArray::number(id)+" 0 R";};
    const auto node=[&](int i) {return outline+1+i;};
    emitObject(outline,"<< /Type /Outlines /First "+ref(node(children[n].front()))+" /Last "+ref(node(children[n].back()))+" /Count "+QByteArray::number(n)+" >>");
    for(int i=0;i<n;++i) {
        QByteArray title("FEFF");
        for(auto ch:entries[i].title) title+=QByteArray::number(ch.unicode(),16).rightJustified(4,'0');
        QByteArray value="<< /Title <"+title+"> /Parent "+ref(parent[i]==n?outline:node(parent[i]));
        value+=" /Dest ["+ref(pages[entries[i].page-1])+" /Fit]";
        if(prev[i]>=0) value+=" /Prev "+ref(node(prev[i]));
        if(next[i]>=0) value+=" /Next "+ref(node(next[i]));
        if(!children[i].isEmpty()) value+=" /First "+ref(node(children[i].front()))+" /Last "+ref(node(children[i].back()))+" /Count "+QByteArray::number(children[i].size());
        emitObject(node(i),value+" >>");
    }
    const auto begin=catalog.indexOf("<<"),end=catalog.lastIndexOf(">>");
    if(begin<0 || end<begin || catalog.contains("/Outlines")) error();
    auto dictionary=catalog.mid(begin,end-begin);
    dictionary.remove(QRegularExpression("/PageMode\\s*/[A-Za-z]+"));
    emitObject(newRoot,dictionary.toLatin1()+" /Outlines "+ref(outline)+" /PageMode /UseOutlines >>");
    const auto xref=file.pos();
    put("xref\n0 1\n0000000000 65535 f \n"+QByteArray::number(count)+" "+QByteArray::number(added.size())+"\n");
    for(auto offset:added) put(QByteArray::number(offset).rightJustified(10,'0')+" 00000 n \n");
    QByteArray info;
    const auto originalInfo=QRegularExpression("/Info\\s+(\\d+)\\s+0\\s+R").match(trailer);
    if(originalInfo.hasMatch()) info=" /Info "+ref(originalInfo.captured(1).toInt());
    put("trailer\n<< /Size "+QByteArray::number(newRoot+1)+" /Root "+ref(newRoot)+info+" /Prev "+QByteArray::number(previous)+" >>\nstartxref\n"+QByteArray::number(xref)+"\n%%EOF\n");
}
}
