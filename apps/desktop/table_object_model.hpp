#pragma once
#include "quesail/table_design.hpp"
#include <QAbstractTableModel>

QString tableFieldListText(const QStringList& fields, quesail::DatabaseKind driver);

class TableObjectModel final:public QAbstractTableModel {
public:
    quesail::TableObjectKind kind;
    quesail::DatabaseKind driver;
    QVector<quesail::TableObject> objects;
    bool allowConstraintEdits = true;
    bool isTablespaceColumn(int index) const {
        return kind == quesail::TableObjectKind::Index && index == 8 && quesail::supportsIndexTablespace(driver);
    }
    TableObjectModel(quesail::TableObjectKind k,quesail::DatabaseKind d,QObject* p=nullptr):QAbstractTableModel(p),kind(k),driver(d){}
    int rowCount(const QModelIndex& p={})const override{return p.isValid()?0:objects.size();}
    int columnCount(const QModelIndex& p={})const override;
    QVariant data(const QModelIndex&,int role)const override;
    QVariant headerData(int,Qt::Orientation,int)const override;
    Qt::ItemFlags flags(const QModelIndex&)const override;
    bool setData(const QModelIndex&,const QVariant&,int role=Qt::EditRole)override;
    void resetObjects(const QVector<quesail::TableObject>&);
    void append(const quesail::TableObject&);
    void remove(int);
    QStringList choices(int column)const;
};
