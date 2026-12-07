#include "navidog/kwdb.hpp"
#include "navidog/questdb.hpp"
#include "navidog/tdengine.hpp"
#include "navidog/analytical_jdbc.hpp"
#include "navidog/olap_workbench.hpp"
#include "navidog/tablespaces.hpp"
#include "table_pane.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/metadata_cache.hpp"
#include "editor.hpp"
#include "sql_outline.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include <QTableView>
#include <QHeaderView>
#include <QVBoxLayout>
#include <utility>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QApplication>
#include <QJsonArray>
#include <QFormLayout>
#include <QCheckBox>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTabBar>
#include <QTimer>
#include <QRegularExpression>
#include <QItemSelectionModel>
#include <algorithm>
namespace {
QString draftTriggerTarget(const navidog::ConnectionProfile& profile, navidog::CatalogNode node, bool existing) {
    if (node.object.isEmpty()) node.object = "new_table";
    if (profile.driver == navidog::DatabaseKind::SQLite)
        return navidog::quoteIdentifier(node.object, profile.driver);
    if (profile.driver == navidog::DatabaseKind::Dameng && !existing)
        node.schema.clear();
    return navidog::tableQualifiedName(profile, node);
}

QString moveTriggerTarget(const QString& text, const QString& from, const QString& to,
                          navidog::DatabaseKind driver) {
    const auto bytes = text.toUtf8();
    const auto previous = from.toUtf8();
    if (bytes.size() > 256 * 1024 || previous.isEmpty()) return text;
    const auto tokens = navidog::sql::lex(bytes.toStdString(), navidog::scriptDialect(driver)).tokens;
    bool trigger = false;
    const auto clause = driver == navidog::DatabaseKind::Firebird ? "FOR" : "ON";
    for (size_t i = 0; i < tokens.size(); ++i) {
        const auto token = tokens[i];
        if (token.kind != navidog::sql::TokenKind::Word) continue;
        const auto word = bytes.mid(token.begin, token.end - token.begin).toUpper();
        if (word == "TRIGGER") trigger = true;
        if (!trigger || word != clause) continue;
        while (++i < tokens.size() && tokens[i].kind == navidog::sql::TokenKind::Comment) {}
        if (i == tokens.size()) break;
        const auto begin = qsizetype(tokens[i].begin);
        const auto end = begin + previous.size();
        auto next = i;
        while (next < tokens.size() && qsizetype(tokens[next].end) < end) ++next;
        if (next == tokens.size() || qsizetype(tokens[next].end) != end ||
            bytes.mid(begin, previous.size()) != previous ||
            (next + 1 < tokens.size() && bytes.at(tokens[next + 1].begin) == '.'))
            break;
        auto updated = bytes;
        updated.replace(begin, previous.size(), to.toUtf8());
        return QString::fromUtf8(updated);
    }
    return text;
}

bool supportsScale(navidog::DatabaseKind driver, const QString& type) {
    static const QRegularExpression decimals(
        R"(^\s*(?:DEC(?:IMAL)?|NUMERIC|NUMBER|FIXED|BIGNUMERIC|SMALLDECIMAL|DECIMALV[23])\b)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression mysqlFloating(
        R"(^\s*(?:FLOAT|DOUBLE|REAL)\b)", QRegularExpression::CaseInsensitiveOption);
    return decimals.match(type).hasMatch() ||
        (navidog::isMySqlFamily(driver) && mysqlFloating.match(type).hasMatch());
}

class FieldDelegate final : public QStyledItemDelegate {
    std::function<QComboBox*(QWidget*)> collationPicker_;

public:
    navidog::DatabaseKind kind;
    FieldDelegate(navidog::DatabaseKind k, QObject* parent,
                  std::function<QComboBox*(QWidget*)> collationPicker)
        : QStyledItemDelegate(parent), collationPicker_(std::move(collationPicker)), kind(k) {}
    QWidget* createEditor(QWidget* p,const QStyleOptionViewItem&,const QModelIndex& index)const override {
        if (index.column()==9 && collationPicker_) return collationPicker_(p);
        if (index.column()==5 && kind==navidog::DatabaseKind::ManticoreSearch) {
            auto* properties=new navidog::ui::Select(p);
            properties->addItem("默认",QString{});
            const auto type=index.siblingAtColumn(1).data(Qt::EditRole).toString().toUpper();
            if (type=="TEXT" || type=="STRING") {
                properties->addItem("全文索引","indexed");
                properties->addItem("仅存储原文","stored");
                properties->addItem("全文索引与原文","indexed stored");
                properties->addItem("全文索引与字符串属性","indexed attribute");
            } else if (type=="JSON") {
                properties->addItem("开启二级索引","secondary_index='1'");
            }
            if (type!="UUID") properties->addItem("列式存储","engine='columnar'");
            return properties;
        }
        if (index.column()==5 && kind==navidog::DatabaseKind::CnosDb) {
            auto* category=new navidog::ui::Select(p);
            category->addItems({"FIELD","TAG"});
            return category;
        }
        if (index.column()==9 && kind==navidog::DatabaseKind::CnosDb) {
            auto* codecs=new navidog::ui::Select(p);
            codecs->setEditable(true);
            codecs->addItems({"DEFAULT","NULL","DELTA","GORILLA","QUANTILE","BITPACK","RLE","GZIP","LZ4","SNAPPY","ZSTD"});
            return codecs;
        }
        if (index.column()==5 && kind==navidog::DatabaseKind::IoTDb) {
            auto* category=new navidog::ui::Select(p);
            category->addItems({"FIELD","TAG","ATTRIBUTE","TIME"});
            return category;
        }
        if(index.column()==10){auto* modes=new navidog::ui::Select(p);modes->setEditable(true);modes->addItems({"","VIRTUAL","STORED","ALWAYS","BY DEFAULT"});return modes;}
        if(index.column()!=1)return new navidog::ui::TextInput(p);
        auto* types=new navidog::ui::Select(p);types->setEditable(true);
        using K=navidog::DatabaseKind;QStringList options;
        if(kind==K::SQLite)options=QStringList{"INTEGER","TEXT","REAL","BLOB","NUMERIC"};
        else if(kind==K::CnosDb)options=QStringList{"BIGINT","BIGINT UNSIGNED","DOUBLE","STRING","BOOLEAN"};
        else if(kind==K::IoTDb)options=QStringList{"TIMESTAMP","STRING","TEXT","BOOLEAN","INT32","INT64","FLOAT","DOUBLE","DATE","BLOB","OBJECT"};
        else if(kind==K::Tdengine)options=QStringList{"TIMESTAMP","BOOL","TINYINT","SMALLINT","INT","BIGINT",
            "BIGINT UNSIGNED","FLOAT","DOUBLE","VARCHAR(255)","NCHAR(64)","VARBINARY(255)","DECIMAL(18, 4)","JSON"};
        else if(kind==K::QuestDb)options=QStringList{"TIMESTAMP","TIMESTAMP_NS","SYMBOL","VARCHAR","STRING",
            "INT","LONG","DOUBLE","FLOAT","BOOLEAN","DATE","UUID","IPV4","LONG256","BINARY","GEOHASH(8C)","DECIMAL(18,2)"};
        else if(kind==K::Access)options=QStringList{"TEXT(255)","MEMO","LONG","SHORT","BYTE","COUNTER","YESNO","CURRENCY","DECIMAL(18,2)","SINGLE","DOUBLE","DATETIME","GUID","OLE"};
        else if(navidog::hasOlapWorkbench(kind))options= QStringList{"BIGINT","INT","LARGEINT","VARCHAR(255)","STRING","BOOLEAN","DOUBLE","DECIMAL(18,2)","DATE","DATETIME"};
        else if(kind==K::Databend)options= QStringList{"BIGINT","STRING","INT","BOOLEAN","DOUBLE","DECIMAL(18,2)","DATE","TIMESTAMP","VARIANT","BINARY"};
        else if(kind==K::ClickHouse)options= QStringList{"UInt64","Int64","String","Float64","Date","DateTime","Bool","UUID","Decimal(18,2)","Array(String)"};
        else if(kind==K::SapHana)options= QStringList{"INTEGER","BIGINT","NVARCHAR(255)","DECIMAL(18,2)","DOUBLE","BOOLEAN","DATE","TIME","TIMESTAMP","VARBINARY(255)","CLOB","NCLOB","BLOB"};
        else if(kind==K::SpannerPostgres)options=QStringList{"bigint","text","varchar(255)","bytea","boolean","numeric","real","double precision","date","timestamptz","uuid","jsonb","text[]"};
        else if(kind==K::Spanner)options=QStringList{"INT64","STRING(MAX)","BYTES(MAX)","BOOL","NUMERIC","FLOAT64","FLOAT32","DATE","TIMESTAMP","UUID","JSON","ARRAY<STRING(MAX)>","ARRAY<FLOAT64>"};
        else if(kind==K::BigQuery)options=QStringList{"STRING","INT64","FLOAT64","NUMERIC","BIGNUMERIC","BOOL","BYTES","DATE","TIME","DATETIME","TIMESTAMP","JSON","GEOGRAPHY","ARRAY<STRING>","ARRAY<FLOAT64>"};
        else if(kind==K::ManticoreSearch)options=QStringList{"TEXT","STRING","INT","BIGINT","FLOAT","BOOL","JSON","MULTI","MULTI64","TIMESTAMP","UUID"};
        else if(kind==K::Ignite3 || kind==K::Ignite2) {
            options=QStringList{"INTEGER","BIGINT","SMALLINT","TINYINT","VARCHAR(255)","VARBINARY(255)","BOOLEAN","DECIMAL(18,2)","REAL","DOUBLE","UUID","DATE","TIME","TIMESTAMP"};
            if (kind==K::Ignite3) options<<"TIMESTAMP WITH LOCAL TIME ZONE";
        }
        else if(navidog::usesOracleSql(kind) || kind==K::YashanDb)options=QStringList{"NUMBER","NUMBER(18,2)","VARCHAR2(255)","DATE","TIMESTAMP","CLOB","BLOB"};
        else if(kind==K::Dameng)options=QStringList{"INT","BIGINT","SMALLINT","TINYINT","BIT","DECIMAL(18,2)","NUMBER","FLOAT","DOUBLE","VARCHAR(255)","CHAR(1)","DATE","TIME","TIMESTAMP","DATETIME","VARBINARY(255)","CLOB","BLOB"};
        else if(kind==K::SQLServer)options=QStringList{"INT","BIGINT","NVARCHAR(255)","VARCHAR(255)","DECIMAL(18,2)","BIT","DATETIME2","VARBINARY(MAX)"};
        else if(usesTranswarpWarehouse(kind))options=QStringList{"INT","BIGINT","STRING","VARCHAR(255)","DECIMAL(18,2)","BOOLEAN","DATE","TIMESTAMP","BINARY"};
        else if(isInterSystems(kind))options=QStringList{"INTEGER","BIGINT","VARCHAR","NVARCHAR","DECIMAL","DOUBLE","DATE","TIME","TIMESTAMP","BIT","VARBINARY"};
        else if(isStreamingSql(kind))options=QStringList{"smallint","integer","bigint","varchar","text","numeric","boolean","date","timestamp","timestamptz","jsonb","bytea","integer[]"};
        else if(navidog::usesNativePostgres(kind))options=QStringList{"integer","bigint","varchar(255)","text","numeric(18,2)","boolean","timestamp","date","jsonb","uuid","bytea"};
        else options=QStringList{"INT","BIGINT","VARCHAR(255)","TEXT","DECIMAL(18,2)","TINYINT","DATETIME","TIMESTAMP","DATE","JSON","BLOB"};
        types->addItems(options);return types;
    }
    void setEditorData(QWidget* editor,const QModelIndex& index)const override {
        if(auto* combo=qobject_cast<QComboBox*>(editor)) {
            if (index.column()==5 && kind==navidog::DatabaseKind::ManticoreSearch)
                combo->setCurrentIndex(qMax(0,combo->findData(index.data(Qt::EditRole).toString())));
            else combo->setCurrentText(index.data(Qt::EditRole).toString());
        }
        else QStyledItemDelegate::setEditorData(editor,index);
    }
    void setModelData(QWidget* editor,QAbstractItemModel* model,const QModelIndex& index)const override {
        if(auto* combo=qobject_cast<QComboBox*>(editor)) {
            const auto value=index.column()==5 && kind==navidog::DatabaseKind::ManticoreSearch
                ? combo->currentData() : QVariant(combo->currentText());
            model->setData(index,value,Qt::EditRole);
        }
        else QStyledItemDelegate::setModelData(editor,model,index);
    }
};
}
QVariant TableColumnModel::data(const QModelIndex& i,int role)const {
    if(!i.isValid() || i.row()>=columns.size())return {};const auto& c=columns[i.row()];
    if (driver_==navidog::DatabaseKind::Tdengine && (i.column()==2 || i.column()==3)) {
        if (role==Qt::CheckStateRole) return (i.column()==2 ? navidog::tdengineTag(c) : c.primaryKey>1)
            ? Qt::Checked : Qt::Unchecked;
        return {};
    }
    if (driver_==navidog::DatabaseKind::QuestDb && (i.column()==2 || i.column()==3)) {
        if (role == Qt::CheckStateRole)
            return (i.column()==2 ? navidog::questDbDesignated(c) : navidog::questDbDedupKey(c))
                ? Qt::Checked : Qt::Unchecked;
        if (role == Qt::ToolTipRole)
            return i.column()==2 ? QString("表的指定时间戳，用于按时间分区") : QString("WAL 新写入记录的去重键");
        return {};
    }
    if (role == Qt::DecorationRole && i.column() == 0 && c.primaryKey > 0)
        return navidog::ui::quickActionIcon(navidog::ui::QuickActionIcon::Key, false);
    if(role==Qt::ToolTipRole){
        if(!c.protectedReason.isEmpty())return c.protectedReason;
        if(i.column()==3)return c.primaryKey>0 ? QString("主键字段，顺序 %1。右键可调整顺序。").arg(c.primaryKey)
                                                : QString("将此字段追加到主键");
        return {};
    }
    if(role==Qt::CheckStateRole){if(i.column()==2)return c.nullable?Qt::Unchecked:Qt::Checked;if(i.column()==3)return c.primaryKey?Qt::Checked:Qt::Unchecked;if(i.column()==7)return c.autoIncrement?Qt::Checked:Qt::Unchecked;}
    if(role!=Qt::DisplayRole && role!=Qt::EditRole)return {};
    switch(i.column()){case 0:return c.name;case 1:{if(role==Qt::EditRole)return c.type;auto type=c.type;type.remove(QRegularExpression("\\(\\s*(?:[0-9]+|MAX)(?:\\s*,\\s*[0-9]+)?\\s*\\)",QRegularExpression::CaseInsensitiveOption));return type;}case 3:return c.primaryKey>0?QVariant(c.primaryKey):QVariant{};case 4:return c.defaultExpression;case 5:return driver_==navidog::DatabaseKind::IoTDb || c.protectedReason.isEmpty()?c.attributes:c.protectedReason;case 6:return c.comment;case 8:return c.generatedExpression;case 9:return c.collation;case 10:return c.generation;case 11:case 12:{auto match=QRegularExpression("\\(\\s*([0-9]+|MAX)(?:\\s*,\\s*([0-9]+))?\\s*\\)",QRegularExpression::CaseInsensitiveOption).match(c.type);return match.hasMatch()?match.captured(i.column()==11?1:2):QString{};}default:return {};}
}
QVariant TableColumnModel::headerData(int s,Qt::Orientation orientation,int role)const {if(role!=Qt::DisplayRole)return {};if(orientation==Qt::Vertical)return s+1;if((driver_==navidog::DatabaseKind::IoTDb || driver_==navidog::DatabaseKind::CnosDb) && s==5)return "字段类别";if(driver_==navidog::DatabaseKind::CnosDb && s==9)return "编码";if(driver_==navidog::DatabaseKind::Tdengine && s==2)return "标签";if(driver_==navidog::DatabaseKind::Tdengine && s==3)return "组合键";if(driver_==navidog::DatabaseKind::QuestDb && s==2)return "指定时间戳";if(driver_==navidog::DatabaseKind::QuestDb && s==3)return "去重键";return QStringList{"名称","类型","不是 Null","主键","默认值表达式","其他属性","注释","自增 / 标识","生成表达式","排序规则","生成模式","长度","小数点"}.value(s);}
Qt::ItemFlags TableColumnModel::flags(const QModelIndex& i)const {auto f=QAbstractTableModel::flags(i);if(!i.isValid())return f;
    if (i.column()==12 && !supportsScale(driver_, columns[i.row()].type)) return f & ~Qt::ItemIsEnabled;
    if (navidog::isGenericJdbc(driver_)) {
        const auto& field=columns[i.row()];
        if (field.primaryKey || field.autoIncrement || !field.protectedReason.isEmpty()) return f;
        if (i.column()==2) return f|Qt::ItemIsUserCheckable;
        if (i.column()==0 || i.column()==4 ||
            (field.originalName.isEmpty() && (i.column()==1 || i.column()==11 || i.column()==12)))
            return f|Qt::ItemIsEditable;
        return f;
    }
    if (driver_==navidog::DatabaseKind::CnosDb) {
        const auto& field=columns[i.row()];
        if (field.attributes=="TIME") return f;
        const bool draft=field.originalName.isEmpty();
        if (i.column()==0 || (i.column()==9 && field.attributes!="TAG") ||
            (draft && (i.column()==5 || (i.column()==1 && field.attributes!="TAG")))) return f|Qt::ItemIsEditable;
        return f;
    }
    if (driver_==navidog::DatabaseKind::IoTDb) {
        const auto& field=columns[i.row()];
        const bool draft=field.originalName.isEmpty();
        if (i.column()==6 || (i.column()==0 && (draft || field.attributes!="TIME")) ||
            (i.column()==1 && (draft || field.attributes=="FIELD")) || (i.column()==5 && draft))
            return f|Qt::ItemIsEditable;
        return f;
    }
    if (driver_==navidog::DatabaseKind::Tdengine) {
        const auto& field=columns[i.row()];
        if ((i.column()==2 && !field.primaryKey && field.originalName.isEmpty()) ||
            (i.column()==3 && i.row()==1 && field.originalName.isEmpty() &&
             columns.front().originalName.isEmpty() && !navidog::tdengineTag(field))) return f|Qt::ItemIsUserCheckable;
        if ((i.column()==0 || i.column()==1) && (!field.primaryKey || field.originalName.isEmpty()))
            return f|Qt::ItemIsEditable;
        return f;
    }
    if (driver_==navidog::DatabaseKind::QuestDb) {
        const auto& field = columns[i.row()];
        const bool existing = std::any_of(columns.cbegin(), columns.cend(),
            [](const auto& column) { return !column.originalName.isEmpty(); });
        const bool canDesignate = !existing &&
            (field.type.compare("TIMESTAMP", Qt::CaseInsensitive)==0 ||
             field.type.compare("TIMESTAMP_NS", Qt::CaseInsensitive)==0);
        if (i.column()==3 || (i.column()==2 && canDesignate)) return f | Qt::ItemIsUserCheckable;
        if (i.column()==0 || (i.column()==1 && (!existing || !navidog::questDbDesignated(field))))
            return f | Qt::ItemIsEditable;
        return f;
    }
if (driver_==navidog::DatabaseKind::Access && !columns[i.row()].originalName.isEmpty()) {
    const bool existingKey=std::any_of(columns.cbegin(),columns.cend(),[](const auto& column) {
        return column.primaryKey && column.attributes.contains("accessExistingPrimary");
    });
    return !existingKey && i.column()==3 ? f|Qt::ItemIsUserCheckable : f;
}if(driver_==navidog::DatabaseKind::ManticoreSearch) {
    const auto& column=columns[i.row()];
    if (!column.originalName.isEmpty())
        return column.protectedReason.isEmpty() && column.type=="INT" && i.column()==1 ? f|Qt::ItemIsEditable : f;
    const bool edit=i.column()==1 || (column.name!="id" && (i.column()==0 || i.column()==5));
    return edit ? f|Qt::ItemIsEditable : f;
}
    if (driver_==navidog::DatabaseKind::GBase8a && (i.column()==7 || i.column()==8 || i.column()==9))
        return f;
    if (driver_==navidog::DatabaseKind::Phoenix && (!columns[i.row()].originalName.isEmpty() ||
        i.column()==6 || i.column()==7 || i.column()==8 || i.column()==9)) return f;
    if (driver_==navidog::DatabaseKind::Ignite2 && !columns[i.row()].originalName.isEmpty()) return f;
    if(!columns[i.row()].protectedReason.isEmpty())return i.column()==6?f|Qt::ItemIsEditable:f;if(i.column()==2 || i.column()==3 || i.column()==7)return f|Qt::ItemIsUserCheckable;return i.column()==5?f:f|Qt::ItemIsEditable;}
bool TableColumnModel::setData(const QModelIndex& i,const QVariant& value,int role) {
    if(!i.isValid() || i.row()>=columns.size())return false;
    if (i.column()==12 && !supportsScale(driver_, columns[i.row()].type)) return false;
    if (navidog::isGenericJdbc(driver_) &&
        !(flags(i)&(role==Qt::CheckStateRole ? Qt::ItemIsUserCheckable : Qt::ItemIsEditable)))
        return false;
    if (driver_==navidog::DatabaseKind::CnosDb) {
        if (role!=Qt::EditRole || !(flags(i)&Qt::ItemIsEditable)) return false;
        auto& field=columns[i.row()];
        if (i.column()==0) field.name=value.toString();
        else if (i.column()==1) field.type=value.toString().toUpper();
        else if (i.column()==9) field.collation=value.toString().toUpper();
        else {
            field.attributes=value.toString();
            field.primaryKey=field.attributes=="TAG"?2:0;
            if (field.primaryKey) { field.type="STRING"; field.collation.clear(); }
        }
        emit dataChanged(index(i.row(),0),index(i.row(),9));
        return true;
    }
    if (driver_==navidog::DatabaseKind::IoTDb) {
        if (role!=Qt::EditRole || !(flags(i)&Qt::ItemIsEditable)) return false;
        auto& field=columns[i.row()];
        if (i.column()==0) field.name=value.toString();
        else if (i.column()==1) field.type=value.toString().toUpper();
        else if (i.column()==6) field.comment=value.toString();
        else if (i.column()==5) {
            field.attributes=value.toString();
            field.primaryKey=field.attributes=="TIME"?1:field.attributes=="TAG"?2:0;
            field.nullable=field.attributes!="TIME";
            if (field.attributes=="TIME") field.type="TIMESTAMP";
            if (field.attributes=="TAG" || field.attributes=="ATTRIBUTE") field.type="STRING";
        }
        emit dataChanged(index(i.row(),0),index(i.row(),6));
        return true;
    }
    if (driver_==navidog::DatabaseKind::Tdengine && role==Qt::CheckStateRole) {
        if (!(flags(i)&Qt::ItemIsUserCheckable)) return false;
        auto& field=columns[i.row()];
        if (i.column()==2) field.attributes=value.toInt()==Qt::Checked ? "TAG" : "";
        else {
            field.primaryKey=value.toInt()==Qt::Checked ? 2 : 0;
            field.nullable=!field.primaryKey;
        }
        emit dataChanged(index(i.row(),0),index(i.row(),3));
        return true;
    }
    if (driver_==navidog::DatabaseKind::QuestDb) {
        const auto allowed = flags(i);
        auto& field = columns[i.row()];
        if (role == Qt::CheckStateRole && (allowed & Qt::ItemIsUserCheckable)) {
            const bool checked = value.toInt()==Qt::Checked;
            if (i.column()==2 && checked)
                for (auto& other : columns)
                    if (&other != &field) navidog::setQuestDbColumnStorage(other, false, navidog::questDbDedupKey(other));
            navidog::setQuestDbColumnStorage(field, i.column()==2 ? checked : navidog::questDbDesignated(field),
                                            i.column()==3 ? checked : navidog::questDbDedupKey(field));
            emit dataChanged(index(0,2), index(columns.size()-1,3));
            return true;
        }
        if (role != Qt::EditRole || !(allowed & Qt::ItemIsEditable)) return false;
        if (i.column()==0) field.name = value.toString().trimmed();
        else {
            field.type = value.toString().trimmed();
            if (field.type.compare("TIMESTAMP", Qt::CaseInsensitive)!=0 &&
                field.type.compare("TIMESTAMP_NS", Qt::CaseInsensitive)!=0)
                navidog::setQuestDbColumnStorage(field, false, navidog::questDbDedupKey(field));
        }
        emit dataChanged(index(i.row(),0), index(i.row(),3));
        return true;
    }
    if (driver_==navidog::DatabaseKind::GBase8a && (i.column()==7 || i.column()==8 || i.column()==9)) return false;
    const bool accessPrimary=driver_==navidog::DatabaseKind::Access && i.column()==3 && (flags(i)&Qt::ItemIsUserCheckable);
    if (!columns[i.row()].protectedReason.isEmpty() && i.column()!=6 && !accessPrimary) return false;
    auto& c=columns[i.row()];
    if(role==Qt::CheckStateRole){bool yes=value.toInt()==Qt::Checked;if(i.column()==2){if(c.primaryKey && !yes && driver_!=navidog::DatabaseKind::Dremio)return false;c.nullable=!yes;}else if(i.column()==3){
        if(yes && !c.primaryKey) {
            int last = 0;
            for (const auto& column : columns) last = qMax(last, column.primaryKey);
            c.primaryKey = last + 1;
            if (driver_!=navidog::DatabaseKind::Dremio)
                c.nullable = driver_==navidog::DatabaseKind::Phoenix && std::any_of(columns.cbegin(),columns.cend(),
                    [](const auto& column){return !column.originalName.isEmpty();});
        } else if (!yes && c.primaryKey) {
            const auto removed = std::exchange(c.primaryKey, 0);
            for (auto& column : columns)
                if (column.primaryKey > removed) --column.primaryKey;
            emit dataChanged(index(0, 3), index(columns.size() - 1, 3));
        }
    }else if(i.column()==7){c.autoIncrement=yes;if(yes)c.nullable=false;}else return false;}
    else if(role==Qt::EditRole){if(i.column()==0)c.name=value.toString().trimmed();else if(i.column()==1){
        const auto type=value.toString().trimmed();
        if (driver_==navidog::DatabaseKind::ManticoreSearch && c.originalName.isEmpty() && c.type!=type) c.attributes.clear();
        c.type=type;
    }else if(i.column()==5 && driver_==navidog::DatabaseKind::ManticoreSearch && c.originalName.isEmpty())c.attributes=value.toString();
    else if(i.column()==4)c.defaultExpression=value.toString().trimmed();
    else if(i.column()==6)c.comment=value.toString();
    else if(i.column()==8)c.generatedExpression=value.toString().trimmed();
    else if(i.column()==9)c.collation=value.toString().trimmed();
    else if(i.column()==10)c.generation=value.toString().trimmed();
    else if(i.column()==11 || i.column()==12) {
        if(c.type.startsWith("ENUM",Qt::CaseInsensitive) || c.type.startsWith("SET(",Qt::CaseInsensitive))
            return false;
        static const QRegularExpression dimensions(R"(\(\s*([0-9]+|MAX)(?:\s*,\s*([0-9]+))?\s*\))",
                                                   QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression validLength(R"(^(?:[1-9][0-9]*|MAX)$)");
        static const QRegularExpression validScale(R"(^[0-9]+$)");
        const auto match=dimensions.match(c.type);
        const auto length=i.column()==11 ? value.toString().trimmed() : match.captured(1);
        auto scale=supportsScale(driver_,c.type) ? match.captured(2) : QString{};
        if (i.column()==12) scale=value.toString().trimmed();
        if ((!length.isEmpty() && !validLength.match(length).hasMatch()) ||
            (!scale.isEmpty() && !validScale.match(scale).hasMatch()))
            return false;
        const auto suffix=length.isEmpty() ? QString{} : "("+length+(scale.isEmpty() ? QString{} : ","+scale)+")";
        if(match.hasMatch()) c.type.replace(match.capturedStart(),match.capturedLength(),suffix);
        else c.type+=suffix;
    } else return false;}else return false;
    emit dataChanged(index(i.row(),0),index(i.row(),12));return true;
}
void TableColumnModel::resetColumns(QVector<navidog::TableColumn> values){beginResetModel();columns=std::move(values);endResetModel();}
void TableColumnModel::addColumn(navidog::DatabaseKind k){insertColumn(columns.size(),k);}
void TableColumnModel::insertColumn(int r,navidog::DatabaseKind k){if(columns.size()>=512)return;r=qBound(0,r,int(columns.size()));navidog::TableColumn c;int n=columns.size()+1;do{c.name="column_"+QString::number(n++);}while(std::any_of(columns.begin(),columns.end(),[&](auto a){return a.name==c.name;}));c.type=k==navidog::DatabaseKind::Spanner?"STRING(MAX)":k==navidog::DatabaseKind::BigQuery?"STRING":k==navidog::DatabaseKind::Access?"TEXT(255)":k==navidog::DatabaseKind::QuestDb?"VARCHAR":(k==navidog::DatabaseKind::IoTDb || k==navidog::DatabaseKind::CnosDb)?"STRING":navidog::usesOracleSql(k)?"VARCHAR2(255)":(k==navidog::DatabaseKind::SQLite || k==navidog::DatabaseKind::ManticoreSearch)?"TEXT":"VARCHAR(255)";if(k==navidog::DatabaseKind::CnosDb)c.attributes="FIELD";beginInsertRows({},r,r);columns.insert(r,c);endInsertRows();}
void TableColumnModel::removeColumn(int row) {
    if (row<0 || row>=columns.size() || !columns[row].protectedReason.isEmpty() ||
        (driver_==navidog::DatabaseKind::Access && !columns[row].originalName.isEmpty())) return;
    const int keyPosition = columns[row].primaryKey;
    beginRemoveRows({}, row, row);
    columns.removeAt(row);
    endRemoveRows();
    if (!keyPosition || columns.isEmpty()) return;
    for (auto& column : columns)
        if (column.primaryKey > keyPosition) --column.primaryKey;
    emit dataChanged(index(0, 3), index(columns.size() - 1, 3));
}
void TableColumnModel::moveColumn(int r,int delta){int dest=r+delta;if(r<0 || dest<0 || r>=columns.size() || dest>=columns.size())return;beginMoveRows({},r,r,{},delta>0?dest+1:dest);columns.move(r,dest);endMoveRows();}
int TableColumnModel::adjacentPrimaryKey(int row, int offset) const {
    if (row < 0 || row >= columns.size() || !columns[row].primaryKey) return -1;
    const int position = columns[row].primaryKey;
    int adjacent = -1;
    for (int i = 0; i < columns.size(); ++i) {
        const int candidate = columns[i].primaryKey;
        if (!candidate) continue;
        if (offset < 0 && candidate < position && (adjacent < 0 || candidate > columns[adjacent].primaryKey))
            adjacent = i;
        if (offset > 0 && candidate > position && (adjacent < 0 || candidate < columns[adjacent].primaryKey))
            adjacent = i;
    }
    return adjacent;
}

void TableColumnModel::movePrimaryKey(int row, int offset) {
    const int adjacent = adjacentPrimaryKey(row, offset);
    if (adjacent < 0) return;
    std::swap(columns[row].primaryKey, columns[adjacent].primaryKey);
    emit dataChanged(index(qMin(row, adjacent), 3), index(qMax(row, adjacent), 3));
}

namespace {
using O=navidog::TableObjectKind;using K=navidog::DatabaseKind;
class ReferenceSelect final : public navidog::ui::Select {
public:
    enum Mode { Single, Fields, IndexTerms, Expression };

    ReferenceSelect(Mode mode, K driver, QWidget* parent) : Select(parent), mode_(mode), driver_(driver) {
        setObjectName("tableReferenceSelect");
        setEditable(true);
        setInsertPolicy(QComboBox::NoInsert);
        if (mode_ == Single) enableTextFilter();
        if (mode_ == Fields || mode_ == IndexTerms)
            setToolTip("按顺序选择多个字段。再次选择同一字段可移除。");
        if (mode_ == Expression)
            setToolTip("可从下拉列表插入字段，并继续编辑表达式。");
        connect(lineEdit(), &QLineEdit::textEdited, this, [this](const QString& text) { value_ = text; });
        connect(this, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
            const auto choice = itemData(index).toString();
            if (mode_ == Single) {
                setValue(choice);
                return;
            }
            if (mode_ == Fields || mode_ == IndexTerms) {
                if (mode_==IndexTerms && driver_==K::ArgoDb) {
                    setValue(navidog::quoteIdentifier(choice,driver_));
                    return;
                }
                try {
                    auto fields = navidog::parseIdentifierList(value_);
                    if (!fields.removeOne(choice)) fields << choice;
                    setValue(mode_ == Fields ? tableFieldListText(fields, driver_)
                                             : navidog::formatIdentifierList(fields, driver_));
                    return;
                } catch (const std::exception&) {
                    if (mode_ == Fields) {
                        setValue(value_);
                        return;
                    }
                }
            }
            const auto separator = mode_ == IndexTerms ? ", " : " ";
            setValue(value_.isEmpty() ? navidog::quoteIdentifier(choice, driver_)
                                     : value_ + separator + navidog::quoteIdentifier(choice, driver_));
        });
    }

    void addChoices(QStringList choices, bool offerDefault = false) {
        choices.removeAll(QString{});
        choices.removeDuplicates();
        if (offerDefault && findData(QString{}) < 0) addItem("（默认）", QString{});
        for (const auto& choice : choices) {
            if (findData(choice) < 0) addItem(choice, choice);
        }
        setEditText(value_);
    }

    void setValue(const QString& value) {
        value_ = value;
        setEditText(value_);
    }
    const QString& value() const { return value_; }

private:
    Mode mode_;
    K driver_;
    QString value_;
};

class ObjectDelegate final : public QStyledItemDelegate {
public:
    using Populate = std::function<void(ReferenceSelect*, const QModelIndex&)>;
    ObjectDelegate(Populate populate, QObject* parent)
        : QStyledItemDelegate(parent), populate_(std::move(populate)) {}

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex& index) const override {
        const auto* model = static_cast<const TableObjectModel*>(index.model());
        const auto column = index.column();
        if ((model->kind == O::ForeignKey && ((column >= 1 && column <= 4) ||
             ((model->driver==K::Snowflake || model->driver==K::DatabricksSql) && column==10))) ||
            (model->kind == O::Index && (column == 1 || (column == 4 && model->driver!=K::ClickHouse))) ||
            model->isTablespaceColumn(column) ||
            (model->kind == O::Check && column == 1)) {
            const auto mode = model->isTablespaceColumn(column) ? ReferenceSelect::Single
                : model->kind == O::ForeignKey
                    ? (column == 1 || column == 4 ? ReferenceSelect::Fields : ReferenceSelect::Single)
                    : model->kind == O::Index && model->driver==K::Snowflake ? ReferenceSelect::Fields
                    : model->kind == O::Index && column == 1 && model->driver!=K::ClickHouse ? ReferenceSelect::IndexTerms : ReferenceSelect::Expression;
            auto* editor = new ReferenceSelect(mode, model->driver, parent);
            populate_(editor, index);
            connect(editor, QOverload<int>::of(&QComboBox::activated), this, [this, editor] {
                emit const_cast<ObjectDelegate*>(this)->commitData(editor);
            });
            return editor;
        }
        const auto choices = model->choices(column);
        if (choices.isEmpty()) return new navidog::ui::TextInput(parent);
        auto* combo = new navidog::ui::Select(parent);
        combo->setEditable(true);
        combo->addItems(choices);
        return combo;
    }
    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        if (auto* reference = dynamic_cast<ReferenceSelect*>(editor))
            reference->setValue(index.data(Qt::EditRole).toString());
        else if (auto* combo = qobject_cast<QComboBox*>(editor))
            combo->setCurrentText(index.data(Qt::EditRole).toString());
        else QStyledItemDelegate::setEditorData(editor, index);
    }
    void setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override {
        if (auto* reference = dynamic_cast<ReferenceSelect*>(editor))
            model->setData(index, reference->value());
        else if (auto* combo = qobject_cast<QComboBox*>(editor))
            model->setData(index, combo->currentText());
        else QStyledItemDelegate::setModelData(editor, model, index);
    }
private:
    Populate populate_;
};

// Keep item-based navigation while explicitly selecting rows from their headers and names.
QTableView* grid(QWidget* parent, const QString& name) {
    auto* view = new QTableView(parent);
    view->setObjectName(name);
    view->setAlternatingRowColors(true);
    view->setSelectionBehavior(QAbstractItemView::SelectItems);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->verticalHeader()->setDefaultSectionSize(29);
    view->verticalHeader()->setSectionsClickable(true);
    view->horizontalHeader()->setStretchLastSection(true);
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    const auto selectRow = [view](int row) {
        const auto index = view->model()->index(row, 0);
        if (index.isValid())
            view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    };
    QObject::connect(view->verticalHeader(), &QHeaderView::sectionClicked, view, selectRow);
    QObject::connect(view, &QTableView::clicked, view, [selectRow](const QModelIndex& index) {
        if (index.column() == 0) selectRow(index.row());
    });
    return view;
}
}
TablePane::TablePane(const navidog::ConnectionProfile& p,const navidog::CatalogNode& n,bool existing,QWidget* parent):WorkspacePane(parent),profile(p) {
    using Icon = navidog::ui::QuickActionIcon;
    using navidog::ui::quickActionIcon;
    namespace formStyle = navidog::ui::connectionForm;
    setObjectName("tableDesigner");kind=existing?navidog::WorkspaceTabKind::AlterTable:navidog::WorkspaceTabKind::CreateTable;profileId=p.id;database=n.database;baseline.node=n;baseline.exists=existing;
    setStyleSheet(R"(
        QWidget#tableDesignIdentity { background:#f8fafc; border-bottom:1px solid #dce6ef; }
        QLabel#tableDesignContext { background:#edf3f8; border:1px solid #d7e3ed; border-radius:6px;
                                   color:#496580; padding:5px 9px; }
        QTabWidget#tableDesignSections, QTabBar#tableDesignTabs, QWidget#tableOptionsPage { background:#f4f7fa; }
        QTabWidget#tableDesignSections::pane { border:0; border-top:1px solid #dce6ef; background:#ffffff; }
        QTabBar#tableDesignTabs::tab { background:transparent; border:0; border-bottom:2px solid transparent;
                                      padding:7px 12px 5px; min-width:0; color:#496580; }
        QTabBar#tableDesignTabs::tab:selected { background:#ffffff; border-color:#2473ad; color:#185683; }
        QTabBar#tableDesignTabs::tab:!selected:hover { background:#e7eff6; }
        QFrame#connectionSection { background:#ffffff; border:1px solid #d7e2eb; border-radius:9px; }
        QLabel#connectionSectionTitle, QLabel#tableNameLabel { font-weight:600; color:#263f58; }
        QWidget#tableOptionsPage QLineEdit { background:#fcfdff; border:1px solid #bccfdf;
                                           border-radius:6px; padding:5px 9px; min-height:22px; }
        QWidget#tableOptionsPage QLineEdit:focus { border-color:#2277ad; }
        QFrame#tableDesignFeedback { background:#edf4fa; border:1px solid #d6e3ee; border-radius:7px; }
        QLabel#tableDesignMessage { color:#3e5c76; }
        QFrame#tableDesignFeedback[level="warning"] { background:#fff8e5; border-color:#ecd79a; }
        QLabel#tableDesignMessage[level="warning"] { color:#815803; }
        QFrame#tableDesignFeedback[level="error"] { background:#fff2f0; border-color:#ebc2be; }
        QLabel#tableDesignMessage[level="error"] { color:#a33231; }
    )");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);auto* toolbar=new QWidget;toolbar->setObjectName("tableToolbar");auto* tools=new QHBoxLayout(toolbar);navidog::ui::compactToolbarRow(tools,4,4);
    save=new navidog::ui::Button("保存","saveTable");save->setProperty("primary",true);navidog::ui::setButtonIcon(save,navidog::ui::QuickActionIcon::Save,Qt::white);tools->addWidget(save);add=new navidog::ui::Button("添加字段","addColumn", navidog::ui::QuickActionIcon::Add);insert=new navidog::ui::Button("插入字段","insertColumn", navidog::ui::QuickActionIcon::Add);remove=new navidog::ui::Button("删除字段","removeColumn", navidog::ui::QuickActionIcon::Remove);up=new navidog::ui::Button("上移","moveColumnUp",navidog::ui::QuickActionIcon::Up);down=new navidog::ui::Button("下移","moveColumnDown",navidog::ui::QuickActionIcon::Down);for(auto* b:{add,insert,remove,up,down})tools->addWidget(b);
    reload=new navidog::ui::Button("重新读取","reloadTable", navidog::ui::QuickActionIcon::Refresh);reload->setVisible(existing);tools->addWidget(reload);stop=new navidog::ui::Button("停止","stopTable", navidog::ui::QuickActionIcon::Stop);stop->setEnabled(false);tools->addWidget(stop);tools->addStretch();layout->addWidget(toolbar);
    auto* tableIdentity = new QWidget;
    tableIdentity->setObjectName("tableDesignIdentity");
    auto* identityLayout = new QHBoxLayout(tableIdentity);
    identityLayout->setContentsMargins(14, 8, 14, 8);
    identityLayout->setSpacing(9);
    auto* tableIcon = new QLabel;
    tableIcon->setPixmap(quickActionIcon(existing ? Icon::EditTable : Icon::NewTable, false).pixmap(17, 17));
    identityLayout->addWidget(tableIcon);
    auto* tableNameLabel = new QLabel("表名");
    tableNameLabel->setObjectName("tableNameLabel");
    identityLayout->addWidget(tableNameLabel);
    name = new navidog::ui::TextInput;
    name->setObjectName("tableName");
    name->setPlaceholderText("输入表名");
    name->setText(n.object);
    name->setReadOnly(existing);
    name->setMaximumWidth(580);
    tableNameLabel->setBuddy(name);
    identityLayout->addWidget(name, 1);
    identityLayout->addStretch();
    if (p.driver==K::Dameng && !existing) {
        auto* schemaLabel = new QLabel("Schema");
        createSchema_ = new navidog::ui::ContextSelect;
        createSchema_->setObjectName("tableCreateSchema");
        createSchema_->setEditable(true);
        createSchema_->setInsertPolicy(QComboBox::NoInsert);
        createSchema_->setSearchPlaceholder("搜索 Schema");
        createSchema_->lineEdit()->setPlaceholderText("会话默认 Schema");
        createSchema_->setMaximumWidth(190);
        schemaLabel->setBuddy(createSchema_);
        identityLayout->addWidget(schemaLabel);
        identityLayout->addWidget(createSchema_);
    }
    QStringList scope{p.name, createSchema_ ? QString{} : n.schema.isEmpty() ? n.database : n.schema};
    scope.removeAll(QString{});
    if (!scope.isEmpty()) {
        const auto scopeText = scope.join(" / ");
        auto* context = new QLabel;
        context->setText(QFontMetrics(context->font()).elidedText(scopeText, Qt::ElideRight, 340));
        context->setToolTip(scopeText.toHtmlEscaped());
        context->setObjectName("tableDesignContext");
        context->setTextFormat(Qt::PlainText);
        context->setWordWrap(false);
        identityLayout->addWidget(context);
    }
    layout->addWidget(tableIdentity);

    sections = new QTabWidget;
    sections->setObjectName("tableDesignSections");
    sections->tabBar()->setObjectName("tableDesignTabs");
    sections->tabBar()->setDrawBase(false);
    sections->tabBar()->setExpanding(false);
    sections->setUsesScrollButtons(true);
    sections->setIconSize(QSize(16, 16));
    layout->addWidget(sections, 1);
    const auto supportedCollations = navidog::isMySqlFamily(p.driver) || navidog::usesPostgresCompatibleSql(p.driver) ||
        p.driver == K::SQLServer || p.driver == K::SQLite;
    const auto createPicker = [this](QWidget* parent, const QString& key, const QString& title) {
        auto* picker = new navidog::ui::ContextSelect(parent);
        picker->setEditable(true);
        picker->setInsertPolicy(QComboBox::NoInsert);
        picker->setSearchPlaceholder("搜索" + title);
        picker->lineEdit()->setReadOnly(true);
        picker->lineEdit()->setPlaceholderText("使用默认设置");
        picker->addItem(QString{});
        if (key == "rowFormat") {
            picker->addItems(profile.driver == K::OceanBase ? QStringList{"DYNAMIC", "COMPRESSED"}
                : QStringList{"DEFAULT", "DYNAMIC", "FIXED", "COMPRESSED", "REDUNDANT", "COMPACT"});
        } else if (profile.driver == K::SQLite && key == "columnCollation") {
            picker->addItems({"BINARY", "NOCASE", "RTRIM"});
        } else {
            picker->opening = [this, picker, key] {
                if (!referenceLoader_ || picker->property("loadingTableChoices").toBool()) return;
                auto scope = baseline.node;
                scope.kind = "tableChoice_" + key;
                if (key == "collation" && options.contains("charset"))
                    scope.key = options["charset"]->text();
                else
                    scope.key.clear();
                picker->setProperty("loadingTableChoices", true);
                referenceLoader_(picker, scope, [picker](const QStringList& values, const QString& error) {
                    picker->setProperty("loadingTableChoices", false);
                    picker->setToolTip(error.isEmpty() ? QString{} : "未能读取可用选项：" + error);
                    if (!error.isEmpty()) return;
                    const auto selected = picker->currentText();
                    const QSignalBlocker comboSignals(picker), inputSignals(picker->lineEdit());
                    picker->clear();
                    picker->addItem(QString{});
                    picker->addItems(values);
                    if (!selected.isEmpty() && picker->findText(selected) < 0) picker->addItem(selected);
                    picker->setCurrentIndex(picker->findText(selected));
                    picker->refreshDisplay();
                });
            };
        }
        return picker;
    };
    std::function<QComboBox*(QWidget*)> columnPicker;
    if (supportedCollations)
        columnPicker = [createPicker](QWidget* parent) { return createPicker(parent, "columnCollation", "排序规则"); };
    fields=grid(this,"tableFields");fields->setSelectionBehavior(QAbstractItemView::SelectItems);model=new TableColumnModel(p.driver,fields);fields->setModel(model);fields->setItemDelegate(new FieldDelegate(p.driver,fields,columnPicker));fields->setColumnWidth(0,170);fields->setColumnWidth(1,180);fields->setColumnWidth(2,85);fields->setColumnWidth(3,55);fields->setColumnWidth(4,180);fields->setColumnWidth(5,180);fields->setColumnWidth(6,220);fields->setColumnWidth(7,95);fields->setColumnWidth(8,230);fields->setColumnWidth(9,140);fields->setColumnHidden(6,p.driver==K::SQLite);fields->setColumnHidden(9,navidog::usesOracleSql(p.driver) || p.driver==K::YashanDb || p.driver==K::Firebird || p.driver==K::Db2);fieldPage_=new QWidget;auto* fieldLayout=new QVBoxLayout(fieldPage_);fieldLayout->setContentsMargins(0,0,0,0);fieldLayout->setSpacing(0);fieldLayout->addWidget(fields,1);
    auto* properties=new QWidget;properties->setObjectName("fieldProperties");auto* propertyGrid=new QGridLayout(properties);propertyGrid->setContentsMargins(14,12,14,12);propertyGrid->setHorizontalSpacing(12);propertyGrid->setVerticalSpacing(8);
    auto* defaultEdit=new navidog::ui::TextInput;
    defaultEdit->setObjectName("columnDefault");
    auto* collationPicker=supportedCollations ? createPicker(properties,"columnCollation","排序规则") : nullptr;
    auto* collationEdit = collationPicker ? collationPicker->lineEdit() : new navidog::ui::TextInput;
    collationEdit->setObjectName("columnCollation");
    if (collationPicker) collationPicker->setObjectName("columnCollationPicker");
    auto* generatedEdit = new ReferenceSelect(ReferenceSelect::Expression, p.driver, properties);
    generatedEdit->setObjectName("columnExpression");auto* identity=new navidog::ui::CheckBox("自增 / 标识");identity->setObjectName("columnIdentity");auto* generation=new navidog::ui::Select;generation->setObjectName("columnGenerationMode");generation->addItems({"","VIRTUAL","STORED","ALWAYS","BY DEFAULT"});
    installSqlTextAppearance(*defaultEdit);
    installSqlTextAppearance(*generatedEdit->lineEdit());
    propertyGrid->addWidget(new QLabel("默认值表达式"),0,0);propertyGrid->addWidget(defaultEdit,0,1);propertyGrid->addWidget(new QLabel("排序规则"),0,2);propertyGrid->addWidget(collationPicker ? static_cast<QWidget*>(collationPicker) : collationEdit,0,3);propertyGrid->addWidget(identity,0,4);propertyGrid->addWidget(new QLabel("生成表达式"),1,0);propertyGrid->addWidget(generatedEdit,1,1,1,3);propertyGrid->addWidget(generation,1,4);propertyGrid->setColumnStretch(1,1);propertyGrid->setColumnStretch(3,1);fieldLayout->addWidget(properties);sections->addTab(fieldPage_,"字段");
    sections->setTabIcon(sections->indexOf(fieldPage_), quickActionIcon(Icon::Columns, false));
    if (navidog::isGenericJdbc(p.driver)) {
        for (int column : {5,6,7,8,9,10}) fields->setColumnHidden(column,true);
        properties->hide();
        connect(fields->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this]{updateTools();});
    }
    if (p.driver == K::H2) {
        generation->clear();
        generation->addItems({"", "ALWAYS", "BY DEFAULT"});
    }
    if (p.driver==K::Ignite3 || p.driver==K::Ignite2) {
        for (const auto column:{5,6,7,8,9,10}) fields->hideColumn(column);
        for (const auto& position:QList<QPair<int,int>>{{0,2},{0,3},{0,4},{1,0},{1,1},{1,4}}) {
            if (const auto item=propertyGrid->itemAtPosition(position.first,position.second))
                if (auto* widget=item->widget()) widget->hide();
        }
    }
    if (isSpanner(p.driver)) {
        identity->hide();
        fields->setColumnHidden(6,true);
    }
    if (p.driver==K::BigQuery) {
        identity->hide();
        generation->hide();
        generatedEdit->hide();
        propertyGrid->itemAtPosition(1,0)->widget()->hide();
    }
    if (p.driver == K::DuckDb) {
        identity->hide();
        generation->hide();
    }
    if (p.driver == K::Dameng) {
        identity->setText("自增（IDENTITY）");
        propertyGrid->itemAtPosition(0, 2)->widget()->hide();
        propertyGrid->itemAtPosition(1, 0)->widget()->hide();
        collationEdit->hide();
        generatedEdit->hide();
        generation->hide();
    }
    for(int c=0;c<model->columnCount();++c)fields->setColumnHidden(c,!QVector<int>{0,1,2,3,6,11,12}.contains(c));fields->setColumnHidden(6,p.driver==K::SQLite);auto order=QVector<int>{0,1,11,12,2,3,6};for(int pos=0;pos<order.size();++pos)fields->horizontalHeader()->moveSection(fields->horizontalHeader()->visualIndex(order[pos]),pos);fields->setColumnWidth(0,180);fields->setColumnWidth(1,170);fields->setColumnWidth(11,90);fields->setColumnWidth(12,70);fields->setColumnWidth(2,85);fields->setColumnWidth(3,55);fields->setColumnWidth(6,250);fields->horizontalHeader()->setStretchLastSection(false);
    if (p.driver==K::Materialize) {
        fields->setColumnHidden(12,true);
        if (!existing) fields->setColumnHidden(4,false);
        properties->hide();
    }
    if (navidog::usesSparkObjectDialect(p.driver) || p.driver==K::Databend) fields->setColumnHidden(3,true);
    if (p.driver==K::Dremio) {
        fields->setColumnHidden(3,!existing);
        fields->horizontalHeader()->setSectionResizeMode(3,QHeaderView::ResizeToContents);
    }
    if (p.driver==K::Access) {
        fields->setColumnHidden(6,true);
        fields->setColumnHidden(11,true);
        fields->setColumnHidden(12,true);
        fields->setColumnHidden(4,false);
        properties->hide();
    }
    if (p.driver==K::KwDb && navidog::kwdbTimeSeries(n)) {
        for (const auto column:{3,6,7,8,9,10}) fields->setColumnHidden(column,true);
        fields->setColumnHidden(5,false);
        fields->setColumnWidth(5,140);
        properties->hide();
    }
    if (p.driver==K::CnosDb) {
        for (const auto column:{2,3,4,6,7,8,10,11,12}) fields->setColumnHidden(column,true);
        fields->setColumnHidden(5,false);
        fields->setColumnHidden(9,false);
        fields->setColumnWidth(5,120);
        fields->setColumnWidth(9,126);
        properties->hide();
    }
    if (p.driver==K::IoTDb) {
        for (const auto column:{2,3,4,7,8,9,10,11,12}) fields->setColumnHidden(column,true);
        fields->setColumnHidden(5,false);
        fields->setColumnWidth(5,125);
        properties->hide();
    }
    if (p.driver==K::Tdengine) {
        for (const auto column:{4,5,6,7,8,9,10,11,12}) fields->setColumnHidden(column,true);
        if (n.tableProperties.value("tdengineTableKind")!="SUPER_TABLE") fields->setColumnHidden(2,true);
        properties->hide();
    }
    if (p.driver==K::QuestDb) {
        for (const auto column : {6,11,12}) fields->setColumnHidden(column,true);
        fields->setColumnWidth(2,110);
        fields->setColumnWidth(3,88);
        properties->hide();
    }
    if (p.driver==K::ManticoreSearch) {
        for (const auto column : {2,3,6,11,12}) fields->setColumnHidden(column,true);
        fields->setColumnHidden(5,false);
        properties->hide();
    }
    auto sync=[this,properties,defaultEdit,collationEdit,collationPicker,generatedEdit,identity,generation]{int r=fields->currentIndex().row();bool valid=r>=0 && r<model->columns.size();properties->setEnabled(valid);if(!valid)return;auto c=model->columns[r];QSignalBlocker b1(defaultEdit),b2(collationEdit),b3(generatedEdit),b4(identity),b5(generation);defaultEdit->setText(c.defaultExpression);collationEdit->setText(c.collation);generatedEdit->setValue(c.generatedExpression);identity->setChecked(c.autoIncrement);generation->setCurrentText(c.generation);bool editable=c.protectedReason.isEmpty();defaultEdit->setEnabled(editable);if(collationPicker)collationPicker->setEnabled(editable);else collationEdit->setEnabled(editable);generatedEdit->setEnabled(editable);identity->setEnabled(editable);generation->setEnabled(editable);};
    connect(fields->selectionModel(),&QItemSelectionModel::currentRowChanged,this,sync);connect(model,&QAbstractItemModel::dataChanged,this,sync);connect(model,&QAbstractItemModel::modelReset,this,sync);
    auto editProperty=[this](int column,const QVariant& value,int role=Qt::EditRole){auto r=fields->currentIndex().row();if(r>=0)model->setData(model->index(r,column),value,role);};connect(defaultEdit,&QLineEdit::editingFinished,this,[=]{editProperty(4,defaultEdit->text());});if (collationPicker) connect(collationPicker, qOverload<int>(&QComboBox::activated), this,
        [=] { editProperty(9, collationPicker->currentText()); });
    else connect(collationEdit,&QLineEdit::editingFinished,this,[=]{editProperty(9,collationEdit->text());});
    connect(generatedEdit->lineEdit(), &QLineEdit::editingFinished, this, [=] {
        editProperty(8, generatedEdit->value());
    });
    connect(generatedEdit, QOverload<int>::of(&QComboBox::activated), this, [=] {
        editProperty(8, generatedEdit->value());
    });connect(identity,&QCheckBox::toggled,this,[=](bool checked){editProperty(7,checked?Qt::Checked:Qt::Unchecked,Qt::CheckStateRole);});connect(generation,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[=]{editProperty(10,generation->currentText());});sync();
    const auto fieldNames = [this] {
        QStringList names;
        for (const auto& field : model->columns) names << field.name;
        return names;
    };
    const auto refreshGeneratedChoices = [generatedEdit, fieldNames] {
        generatedEdit->clear();
        generatedEdit->addChoices(fieldNames());
    };
    connect(model, &QAbstractItemModel::dataChanged, this, refreshGeneratedChoices);
    connect(model, &QAbstractItemModel::modelReset, this, refreshGeneratedChoices);
    connect(model, &QAbstractItemModel::rowsInserted, this, refreshGeneratedChoices);
    connect(model, &QAbstractItemModel::rowsRemoved, this, refreshGeneratedChoices);

    const auto populateReference = [this, fieldNames](ReferenceSelect* editor, const QModelIndex& index) {
        const auto* objectModel = static_cast<const TableObjectModel*>(index.model());
        const auto column = index.column();
        if (objectModel->isTablespaceColumn(column)) {
            editor->setObjectName("indexTablespacePicker");
            editor->lineEdit()->setPlaceholderText("选择表空间");
            if (objectModel->objects[index.row()].originalName.isEmpty())
                editor->addChoices({}, true);
            if (referenceLoader_) {
                auto request = baseline.node;
                request.kind = "tablespaces";
                request.object.clear();
                referenceLoader_(editor, request, [editor](const QStringList& choices, const QString& error) {
                    editor->addChoices(choices);
                    if (!error.isEmpty()) editor->setToolTip("无法读取表空间列表，可输入名称");
                });
            }
            return;
        }
        if (objectModel->kind != O::ForeignKey || column == 1) {
            editor->addChoices(fieldNames());
            return;
        }

        const auto& object = objectModel->objects[index.row()];
        auto request = baseline.node;
        const bool mysql = navidog::isMySqlFamily(profile.driver) || navidog::hasOlapWorkbench(profile.driver);
        const bool sqlite = profile.driver == K::SQLite;
        const bool databaseScope=mysql || profile.driver==K::Teradata;
        const auto localScope = databaseScope ? request.database : request.schema;
        const bool catalogScoped=profile.driver==K::Snowflake || profile.driver==K::DatabricksSql;
        const auto database=request.database;
        if (catalogScoped && !object.referenceDatabase.isEmpty()) request.database=object.referenceDatabase;
        const bool sameDatabase=request.database==database;
        const auto targetScope = object.referenceSchema.isEmpty() && sameDatabase ? localScope : object.referenceSchema;
        const auto tableName = name->text().trimmed();
        const bool sameScope = (sameDatabase && targetScope == localScope) || sqlite;
        QStringList draftChoices;
        if (column==10 && catalogScoped) {
            request.kind="connection";
            draftChoices<<database;
        } else if (column == 2) {
            if (sqlite) {
                editor->addChoices({}, true);
                return;
            }
            request.kind = databaseScope || navidog::usesSchemaAtConnection(profile.driver) || profile.driver == K::DuckDb || usesTranswarpWarehouse(profile.driver)
                ? "connection" : "database";
            draftChoices << targetScope;
        } else if (column == 3) {
            request.kind = "tables";
            if (sameScope) draftChoices << tableName;
        } else {
            if (object.referenceTable.isEmpty()) {
                editor->lineEdit()->setPlaceholderText("请先选择引用表");
                return;
            }
            if (sameScope && object.referenceTable == tableName) {
                editor->addChoices(fieldNames());
                return;
            }
            request.kind = "columns";
            request.object = object.referenceTable;
            if (profile.driver==K::Access) {
                request.key.clear();
                request.tableProperties.clear();
            }
        }
        if (column==3 || column==4) {
            if (catalogScoped && targetScope.isEmpty()) {
                editor->lineEdit()->setPlaceholderText("请先选择引用 Schema");
                return;
            }
            if (databaseScope) {
                request.database=targetScope;
                request.schema.clear();
                request.key.clear();
            } else request.schema = targetScope;
        }
        editor->addChoices(draftChoices, column==2 || column==10);
        if (!referenceLoader_) return;
        editor->lineEdit()->setPlaceholderText("正在读取候选项…");
        referenceLoader_(editor, request, [editor](const QStringList& choices, const QString& error) {
            editor->addChoices(choices);
            editor->lineEdit()->setPlaceholderText(!error.isEmpty() ? "候选项读取失败，可手动输入"
                : editor->count() == 0 ? "没有可选项" : "从下拉列表选择");
            if (!error.isEmpty()) editor->setToolTip(error.toHtmlEscaped());
        });
    };
    for(auto type:{O::Index,O::ForeignKey,O::Trigger,O::Check}){auto* page=new QWidget;page->setProperty("objectKind",int(type));auto* pageLayout=new QVBoxLayout(page);pageLayout->setContentsMargins(0,0,0,0);pageLayout->setSpacing(0);auto* view=grid(page,"table_"+navidog::tableObjectKindKey(type));auto* m=new TableObjectModel(type,p.driver,view);view->setModel(m);view->setItemDelegate(new ObjectDelegate(populateReference, view));pageLayout->addWidget(view,1);objectModels[int(type)]=m;objectViews[int(type)]=view;view->setColumnWidth(0,200);for(int c=1;c<m->columnCount();++c)view->setColumnWidth(c,c==1?280:150);
        if (m->isTablespaceColumn(8)) {
            view->setColumnWidth(8, 170);
            view->horizontalHeader()->moveSection(view->horizontalHeader()->visualIndex(8), 3);
        }
        if (p.driver == K::Dameng && type == O::Index) {
            view->setColumnHidden(4, true);
            view->setColumnHidden(5, true);
            view->setColumnWidth(7, 95);
            view->horizontalHeader()->moveSection(view->horizontalHeader()->visualIndex(7), 3);
        }
        if (p.driver == K::Dameng && type == O::ForeignKey) {
            view->setColumnHidden(7, true);
            view->setColumnHidden(8, true);
        }
        if (p.driver==K::BigQuery) {
            if (type==O::ForeignKey)
                for (const auto column : {5,6,7,8,9}) view->setColumnHidden(column,true);
            if (type==O::Index)
                for (const auto column : {2,4,5}) view->setColumnHidden(column,true);
        }
        if (p.driver==K::Hive) {
            if (type==O::ForeignKey) {
                for (int column:{5,6,7,8,9}) view->setColumnHidden(column,true);
                auto* hint=new QLabel("Hive 使用外键描述引用关系。行数据由服务器的原生规则处理。",page);
                hint->setWordWrap(true);
                hint->setContentsMargins(12,6,12,6);
                pageLayout->insertWidget(0,hint);
            }
            if (type==O::Index)
                for (int column:{2,3,4,5,6,7,8}) view->setColumnHidden(column,true);
        }
        if (p.driver==K::DatabricksSql) {
            if (type==O::ForeignKey) {
                for (int column:{5,6,7,8,9}) view->setColumnHidden(column,true);
                view->horizontalHeader()->moveSection(view->horizontalHeader()->visualIndex(10),2);
                auto* hint=new QLabel("外键用于描述关系，Databricks 不会强制执行。",page);
                hint->setContentsMargins(12,6,12,6);
                pageLayout->insertWidget(0,hint);
            }
            if (type==O::Check) view->setColumnHidden(2,true);
        }
        if (usesTranswarpWarehouse(p.driver)) {
            if (type==O::ForeignKey)
                for (int column:{5,6,7,8,9}) view->setColumnHidden(column,true);
            if (type==O::Index) {
                for (int column:{2,3,4,5,6,7,8}) view->setColumnHidden(column,true);
                auto* hint=new QLabel(p.driver==K::ArgoDb
                    ? "非 Rowkey 的 Holodesk 表可为单个字段创建细粒度索引。"
                    : "Hyperbase 和 Hyperdrive 支持全局索引。字符串索引键可写为 字段名(段长度)。",page);
                hint->setWordWrap(true);
                hint->setContentsMargins(12,6,12,6);
                pageLayout->insertWidget(0,hint);
            }
        }
        if (p.driver==K::Snowflake) {
            if (type==O::Index)
                for (int column:{2,3,5,6}) view->setColumnHidden(column,true);
            if (type==O::ForeignKey)
                for (int column:{7,8,9}) view->setColumnHidden(column,true);
            if (type==O::ForeignKey)
                view->horizontalHeader()->moveSection(view->horizontalHeader()->visualIndex(10),2);
            if (type==O::Check) view->setColumnHidden(2,true);
        }
        if (type == O::ForeignKey) {
            if (p.driver==K::Cloudberry) {
                auto* hint=new QLabel("Cloudberry 将外键保存在系统目录中，仅作为关系声明。",page);
                hint->setWordWrap(true);
                hint->setContentsMargins(12,6,12,6);
                pageLayout->insertWidget(0,hint);
            }
            if (navidog::usesOracleSql(p.driver)) view->setColumnHidden(6, true);
            if (p.driver == K::Firebird || p.driver==K::Access) view->setColumnHidden(2, true);
            if (p.driver==K::Access) for (const auto column : {7,8,9}) view->setColumnHidden(column,true);
            if (p.driver == K::Firebird || p.driver == K::Db2) {
                view->setColumnHidden(7, true);
                view->setColumnHidden(8, true);
                view->setColumnHidden(9, true);
            }
        }
        if (type == O::Index && (p.driver==K::Db2 || p.driver==K::OceanBaseOracle)) {
            view->setColumnHidden(3, true);
            view->setColumnHidden(4, true);
            if (p.driver==K::OceanBaseOracle) view->setColumnHidden(5, true);
        }
        if (type == O::Trigger) {
            auto *editor = new SqlEditor;
            triggerSql = editor;
            editor->setObjectName("tableTriggerSql");
            editor->setDiagnosticContext(p.driver, navidog::metadataDatabase(p, n.database), n.schema, false,
                navidog::compilerServerVersions(p.driver, p.version, p.detectedVersion, p.serverVersion));
            editor->setPlaceholderText("选择触发器，在这里编辑完整 CREATE TRIGGER 定义");
            auto *outlineToggle = new navidog::ui::Button("结构导航", "toggleSqlOutline", navidog::ui::QuickActionIcon::Outline);
            auto *triggerArea = new QWidget;
            auto *triggerLayout = new QVBoxLayout(triggerArea);
            triggerLayout->setContentsMargins(0, 2, 0, 0);
            triggerLayout->setSpacing(0);
            triggerLayout->addWidget(outlineToggle, 0, Qt::AlignLeft);
            triggerLayout->addWidget(new SqlEditorArea(editor, outlineToggle, false), 1);
            auto *split = new QSplitter(Qt::Vertical);
            pageLayout->removeWidget(view);
            split->addWidget(view);
            split->addWidget(triggerArea);
            split->setSizes({180, 350});
            pageLayout->addWidget(split);
            connect(view->selectionModel(), &QItemSelectionModel::currentRowChanged,
                    this, [this] { syncTriggerEditor(); });
            connect(editor, &QPlainTextEdit::textChanged, this, [this, m, view] {
                const int row = view->currentIndex().row();
                if (row < 0 || row >= m->objects.size()) return;
                m->objects[row].sql = triggerSql->toPlainText();
                emit m->dataChanged(m->index(row, 1), m->index(row, 1));
            });
        }
        const auto icon = type == O::Index ? Icon::Key : type == O::ForeignKey ? Icon::Link
                          : type == O::Trigger ? Icon::Automation : Icon::Protection;
        const int tab = sections->addTab(page, quickActionIcon(icon, false),
            p.driver==K::Hive && type==O::Index ? QString("唯一约束") : navidog::tableObjectKindName(type));
        if (navidog::isGenericJdbc(p.driver)) sections->setTabVisible(tab,false);
        if ((p.driver==K::Hive || usesTranswarpWarehouse(p.driver)) && type==O::Trigger) sections->setTabVisible(tab,false);
        if (usesTranswarpWarehouse(p.driver) && type==O::Check) sections->setTabVisible(tab,false);
        if (p.driver==K::Impala || (p.driver==K::BigQuery && (type==O::Check || type==O::Trigger)) ||
            ((isSpanner(p.driver) || p.driver==K::SapHana) && type==O::Trigger))
            sections->setTabVisible(tab,false);
        if (p.driver==K::KwDb && (type==O::Trigger || navidog::kwdbTimeSeries(n))) sections->setTabVisible(tab,false);
        if (isInterSystems(p.driver)) {
            if (type==O::Check || type==O::Trigger) sections->setTabVisible(tab,false);
            if (type==O::Index) for (const auto column:{4,5,6}) view->hideColumn(column);
            if (type==O::ForeignKey) for (const auto column:{7,8}) view->hideColumn(column);
        }
        if (isStreamingSql(p.driver)) {
            if (type!=O::Index) sections->setTabVisible(tab,false);
            else for (const auto column : {2,4,5,6}) view->hideColumn(column);
        }
        if (p.driver==K::Ignite3 || p.driver==K::Ignite2) {
            if (type!=O::Index || !existing) sections->setTabVisible(tab,false);
            else for (const auto column:{2,4,5,6}) view->hideColumn(column);
        }
        if (p.driver==K::IoTDb || p.driver==K::CnosDb || (p.driver==K::Tdengine && (type!=O::Index || n.tableProperties.value("tdengineTableKind")!="SUPER_TABLE")) ||
            (p.driver==K::QuestDb && type!=O::Index)) sections->setTabVisible(tab,false);
        if (p.driver==K::QuestDb && type==O::Index)
            for (const auto column : {2,4,5,6}) view->setColumnHidden(column,true);
        if (p.driver==K::GBase8a && type!=O::Index) sections->setTabVisible(tab,false);
        if (p.driver==K::GBase8a && type==O::Index) for (const auto column:{2,4,5,6}) view->setColumnHidden(column,true);
        if (p.driver==K::Teradata) {
            if (type==O::Trigger) sections->setTabVisible(tab,false);
            if (type==O::Index) for (const auto column:{2,4,5,6}) view->setColumnHidden(column,true);
            if (type==O::ForeignKey) for (const auto column:{5,6,7,8}) view->setColumnHidden(column,true);
        }
        if ((p.driver==K::Exasol && type!=O::ForeignKey) ||
            (p.driver==K::Phoenix && type!=O::Index)) sections->setTabVisible(tab,false);
        if (p.driver==K::Phoenix && type==O::Index)
            for (const auto field:{2,4,6}) view->hideColumn(field);
        if (p.driver==K::Exasol && type==O::ForeignKey)
            for (const auto column:{5,6,7,8}) view->setColumnHidden(column,true);
        if (p.driver==K::Vertica) {
            if (type==O::Index || type==O::Trigger) sections->setTabVisible(tab,false);
            if (type==O::ForeignKey) for (const auto column:{5,6,7,8}) view->setColumnHidden(column,true);
        }
        if (navidog::hasOlapWorkbench(p.driver)) {
            if (type==O::Index) for (const auto column:{2,4,6}) view->setColumnHidden(column,true);
            else if (type==O::ForeignKey && navidog::isAnalyticalMySql(p.driver)) {
                for (const auto column:{5,6,7,8}) view->setColumnHidden(column,true);
                page->setToolTip("此约束供优化器使用，数据库不会检查外键数据。");
            } else sections->setTabVisible(tab,false);
        }
        if (p.driver==K::Databend) {
            if (type!=O::Index) sections->setTabVisible(tab,false);
            else for (const auto column:{2,3,4,5,6}) view->setColumnHidden(column,true);
        }
        if (p.driver==K::ClickHouse) {
            if (type==O::ForeignKey || type==O::Trigger) sections->setTabVisible(tab,false);
            if (type==O::Index) for (const auto column:{2,5,6}) view->setColumnHidden(column,true);
            if (type==O::Check) view->setColumnHidden(2,true);
        }
        if (p.driver==K::ManticoreSearch) sections->setTabVisible(tab,false);
        if (navidog::usesSparkObjectDialect(p.driver)) {
            if (type!=O::Check) sections->setTabVisible(tab,false);
            else view->setColumnHidden(2,true);
        }
        if (p.driver==K::DatabricksSql && (type==O::Index || type==O::Trigger ||
            (n.database=="hive_metastore" && type==O::ForeignKey))) sections->setTabVisible(tab,false);
        if ((p.driver == K::DuckDb || p.driver==K::Snowflake || navidog::hasJdbcTableObjects(p.driver) || navidog::isDistributedPostgres(p.driver)) && type == O::Trigger) sections->setTabVisible(tab, false);
        if (p.driver == K::TdSql && (type == O::Trigger || type == O::ForeignKey))
            sections->setTabVisible(tab,false);
        connect(view,&QWidget::customContextMenuRequested,this,[this,view](QPoint at){navidog::ui::ContextMenu menu;navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Add, add->text(),this,[this]{addItem();});navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Remove, remove->text(),this,[this]{removeItem();})->setEnabled(view->currentIndex().isValid());menu.execAt(view->viewport()->mapToGlobal(at),view);});
    }
    auto* settings = new QWidget;
    settings->setObjectName("tableOptionsPage");
    auto* settingsLayout = new QHBoxLayout(settings);
    settingsLayout->setContentsMargins(18, 18, 18, 18);
    auto* cards = new QWidget;
    cards->setMaximumWidth(680);
    auto* settingsColumn = new QVBoxLayout(cards);
    settingsColumn->setContentsMargins(0, 0, 0, 0);
    settingsColumn->setSpacing(12);
    settingsLayout->addWidget(cards, 1, Qt::AlignTop);
    settingsLayout->addStretch();
    auto option = [this](QFormLayout* form, const QString& key, const QString& label) {
        auto* input = new navidog::ui::TextInput;
        input->setObjectName("tableOption_" + key);
        input->setPlaceholderText("使用默认设置");
        options[key] = input;
        form->addRow(label, input);
    };
    const auto tablespaceOption = [this](QFormLayout* form) {
        auto* picker = tablespacePicker_ = new navidog::ui::ContextSelect;
        picker->setObjectName("tableTablespacePicker");
        picker->setEditable(true);
        picker->setInsertPolicy(QComboBox::NoInsert);
        picker->setSearchPlaceholder("搜索表空间");
        auto* input = picker->lineEdit();
        input->setObjectName("tableOption_tablespace");
        input->setPlaceholderText("使用数据库默认表空间");
        options["tablespace"] = input;
        form->addRow("表空间", picker);
        picker->opening = [this, picker] {
            if (!referenceLoader_ || navidog::tablespaceFamily(profile.driver) == navidog::TablespaceFamily::Unsupported ||
                picker->property("loadingTablespaceChoices").toBool())
                return;
            auto scope = baseline.node;
            scope.kind = "tablespaces";
            scope.name.clear();
            scope.object.clear();
            scope.key.clear();
            picker->setProperty("loadingTablespaceChoices", true);
            referenceLoader_(picker, scope, [picker](const QStringList& choices, const QString& error) {
                picker->setProperty("loadingTablespaceChoices", false);
                picker->setToolTip(error.isEmpty() ? QString{} : "未能读取表空间列表。可以输入已有表空间名称。");
                if (!error.isEmpty()) return;
                const auto current = picker->currentText();
                const QSignalBlocker comboSignal(picker);
                const QSignalBlocker inputSignal(picker->lineEdit());
                picker->clear();
                picker->addItems(choices);
                picker->setEditText(current);
                picker->refreshDisplay();
            });
        };
    };
    withoutRowid = new navidog::ui::CheckBox("WITHOUT ROWID", this);
    withoutRowid->setObjectName("tableWithoutRowid");
    strict = new navidog::ui::CheckBox("STRICT 类型检查", this);
    strict->setObjectName("tableStrict");
    if (p.driver==K::Tdengine || p.driver==K::IoTDb || p.driver==K::CnosDb || p.driver==K::KwDb) {
        // These engines have no generic engine, character set, or row-format options.
    } else if (p.driver==K::QuestDb) {
        auto* storage = formStyle::section(settingsColumn, "存储", "server");
        option(storage, "engine", "分区粒度");
        options.value("engine")->setPlaceholderText("NONE / HOUR / DAY / WEEK / MONTH / YEAR");
        options.value("engine")->setReadOnly(existing);
        option(storage, "rowFormat", "写入模式");
        options.value("rowFormat")->setPlaceholderText("WAL / BYPASS WAL");
        options.value("rowFormat")->setReadOnly(existing);
    } else if (p.driver==K::GBase8a) {
        tablespaceOption(formStyle::section(settingsColumn,"存储","server"));
    } else if (p.driver==K::SelectDb) {
        auto* storage=formStyle::section(settingsColumn,"存储","server");
        option(storage,"tablespace","Storage Vault");
        options.value("tablespace")->setReadOnly(existing);
        options.value("tablespace")->setPlaceholderText("使用数据库默认 Storage Vault");
    } else if (p.driver==K::ClickHouse) {
        auto* storage=formStyle::section(settingsColumn,"存储","server");
        option(storage,"engine","引擎");
        options.value("engine")->setPlaceholderText("MergeTree");
        options.value("engine")->setReadOnly(existing);
    } else if (navidog::isMySqlFamily(p.driver)) {
        auto* storage = formStyle::section(settingsColumn, "存储", "server");
        const auto addChoice = [&](QFormLayout* form, const QString& key, const QString& title) {
            auto* picker = createPicker(form->parentWidget(), key, title);
            picker->setObjectName("tablePicker_" + key);
            picker->lineEdit()->setObjectName("tableOption_" + key);
            options[key] = picker->lineEdit();
            form->addRow(title, picker);
            return picker;
        };
        addChoice(storage, "engine", "引擎");
        addChoice(storage, "rowFormat", "行格式");
        if (navidog::supportsTableTablespace(p.driver)) tablespaceOption(storage);
        auto* encoding = formStyle::section(settingsColumn, "字符集与排序", "globe");
        auto* charset = addChoice(encoding, "charset", "默认字符集");
        auto* collation = addChoice(encoding, "collation", "默认排序规则");
        connect(charset, qOverload<int>(&QComboBox::activated), this, [collation] {
            collation->setCurrentIndex(0);
            collation->setEditText({});
        });
        if (p.driver == K::TdSql || p.driver == K::GoldenDb) {
            const bool golden = p.driver == K::GoldenDb;
            auto* routing = formStyle::section(settingsColumn,"数据分布","database");
            placementMode_ = new navidog::ui::ContextSelect;
            placementMode_->setObjectName(golden ? "goldenDbTablePlacement" : "tdSqlTableLayout");
            placementMode_->addItem(golden ? "使用服务端默认分布" : "单表","single");
            placementMode_->addItem("哈希分表","hash");
            if (!golden) placementMode_->addItem("广播表","broadcast");
            placementKey_ = new navidog::ui::ContextSelect;
            placementKey_->setObjectName(golden ? "goldenDbTableShardKey" : "tdSqlTableShardKey");
            placementKey_->setEditable(true);
            placementKey_->setInsertPolicy(QComboBox::NoInsert);
            placementKey_->setSearchPlaceholder("搜索主键字段");
            placementKey_->lineEdit()->setPlaceholderText("选择分表键");
            placementKey_->setEnabled(false);
            placementKey_->opening = [this] {
                const auto current = placementKey_->currentText();
                const QSignalBlocker comboGuard(placementKey_);
                const QSignalBlocker entryGuard(placementKey_->lineEdit());
                placementKey_->clear();
                for (const auto& column : model->columns)
                    if (column.primaryKey && !column.nullable) placementKey_->addItem(column.name);
                placementKey_->setEditText(current);
                placementKey_->refreshDisplay();
            };
            routing->addRow("分布类型",placementMode_);
            routing->addRow("分表键",placementKey_);
            if (golden) {
                goldenDbGroups_ = new navidog::ui::TextInput;
                goldenDbGroups_->setObjectName("goldenDbTableGroups");
                goldenDbGroups_->setPlaceholderText("现有 DBGroup，例如 g1, g2");
                goldenDbGroups_->setEnabled(false);
                routing->addRow("分片组",goldenDbGroups_);
                connect(goldenDbGroups_,&QLineEdit::textChanged,this,[this] {
                    updateSql();
                    emit draftChanged();
                });
            }
            connect(placementMode_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this] {
                const auto hash = !baseline.exists && !profile.readOnly &&
                    placementMode_->currentData() == QString("hash");
                placementKey_->setEnabled(hash);
                if (goldenDbGroups_) goldenDbGroups_->setEnabled(hash);
                updateSql();
                emit draftChanged();
            });
            connect(placementKey_,&QComboBox::editTextChanged,this,[this] {
                updateSql();
                emit draftChanged();
            });
        }
    } else if (p.driver==K::ArgoDb) {
        auto* form=formStyle::section(settingsColumn,"ArgoDB 表存储","database");
        storageProvider_=new navidog::ui::ContextSelect;
        storageProvider_->setObjectName("argoTableStorage");
        storageProvider_->addItems({"HOLODESK","ORC","PARQUET","TEXTFILE"});
        form->addRow("存储格式",storageProvider_);
        auto* hint=new QLabel("Holodesk 使用选中的主键字段定义 Rowkey。新增记录的 Rowkey 冲突将报错。");
        hint->setWordWrap(true);
        form->addRow(hint);
        connect(storageProvider_,&QComboBox::currentTextChanged,this,[this] {
            setBusy(workspaceBusy_);
            updateSql();
            emit draftChanged();
        });
    } else if (p.driver==K::Inceptor) {
        auto* form=formStyle::section(settingsColumn,"Inceptor 表存储","database");
        storageProvider_=new navidog::ui::ContextSelect;
        storageProvider_->setObjectName("inceptorTableStorage");
        storageProvider_->addItems({"ORC","TORC","PARQUET","TEXTFILE","CSV"});
        form->addRow("存储格式",storageProvider_);
        inceptorBuckets_=new QSpinBox;
        inceptorBuckets_->setObjectName("inceptorTableBuckets");
        inceptorBuckets_->setRange(1,4096);
        inceptorBuckets_->setValue(4);
        inceptorBuckets_->setToolTip("TORC 使用选中的主键字段作为分桶键。");
        inceptorBuckets_->setEnabled(false);
        form->addRow("TORC 分桶数",inceptorBuckets_);
        connect(storageProvider_,&QComboBox::currentTextChanged,this,[this] {
            setBusy(workspaceBusy_);
            updateSql();
            emit draftChanged();
        });
        connect(inceptorBuckets_,qOverload<int>(&QSpinBox::valueChanged),this,[this] { updateSql(); emit draftChanged(); });
    } else if (p.driver==K::Hive || navidog::usesSparkObjectDialect(p.driver) || p.driver==K::Impala) {
        const bool spark=navidog::usesSparkObjectDialect(p.driver);
        const bool impala=p.driver==K::Impala;
        auto* form=formStyle::section(settingsColumn,spark ? "Spark 存储提供方" : impala ? "Impala 表存储" : "Hive 表存储","database");
        storageProvider_=new navidog::ui::ContextSelect;
        storageProvider_->setObjectName(spark ? "sparkStorageProvider" : impala ? "impalaTableStorage" : "hiveTableStorage");
        storageProvider_->addItems(spark ? QStringList{"PARQUET","ORC","CSV","JSON","AVRO","DELTA","ICEBERG"} :
            impala ? QStringList{"PARQUET","ORC","TEXTFILE","AVRO","KUDU","ICEBERG"} : QStringList{"ORC","PARQUET","TEXTFILE","AVRO"});
        storageWriteMode_=new navidog::ui::CheckBox(spark ? "启用 Delta 行跟踪" : impala ? "Iceberg 格式版本 2" : "完整 ACID 事务");
        storageWriteMode_->setToolTip(spark ? "Delta 3.2 或以上版本可以跟踪行标识和提交版本，用于数据页编辑。" :
            impala ? "Iceberg V2 表支持原生原子 MERGE。" : "托管 ORC 表支持在数据页一次提交多行修改。");
        form->addRow("存储格式",storageProvider_);
        form->addRow(storageWriteMode_);
        connect(storageProvider_,&QComboBox::currentTextChanged,this,[this,spark,impala] {
            const bool writable=storageProvider_->currentText()==(spark ? "DELTA" : impala ? "ICEBERG" : "ORC");
            if (!writable) storageWriteMode_->setChecked(false);
            storageWriteMode_->setEnabled(writable && !baseline.exists && !profile.readOnly);
            setBusy(workspaceBusy_);
            updateSql();
            emit draftChanged();
        });
        connect(storageWriteMode_,&QCheckBox::toggled,this,[this] {
            updateSql();
            emit draftChanged();
        });
    } else if (p.driver==K::DatabricksSql && n.database!="hive_metastore") {
        auto* form=formStyle::section(settingsColumn,"Delta 表事务","database");
        databricksCatalogCommits_=new QCheckBox("启用 Catalog commits");
        databricksCatalogCommits_->setToolTip("数据页编辑、批量导入和测试数据生成需要此表功能。");
        form->addRow(databricksCatalogCommits_);
        connect(databricksCatalogCommits_,&QCheckBox::toggled,this,[this] {
            updateSql();
            emit draftChanged();
        });
    } else if (p.driver==K::Snowflake) {
        auto* form=formStyle::section(settingsColumn,"表类型","database");
        snowflakeTableType_=new navidog::ui::ContextSelect;
        snowflakeTableType_->setObjectName("snowflakeTableType");
        snowflakeTableType_->addItem("普通表");
        snowflakeTableType_->addItem("混合表");
        snowflakeTableType_->setEnabled(!existing);
        form->addRow("类型",snowflakeTableType_);
        connect(snowflakeTableType_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this] {
            updateTools();
            updateSql();
            emit draftChanged();
        });
    } else if (p.driver==K::ManticoreSearch && !existing) {
        auto* storage=formStyle::section(settingsColumn,"实时表存储","server");
        option(storage,"engine","存储方式（rowwise / columnar）");
    } else if (p.driver==K::Ignite3) {
        auto* distribution=formStyle::section(settingsColumn,"分布与存储","server");
        option(distribution,"ignite3Zone","分布区");
        option(distribution,"ignite3StorageProfile","存储配置");
        option(distribution,"ignite3Colocate","共置字段");
        options.value("ignite3Colocate")->setPlaceholderText("默认使用主键，可通过逗号分隔字段");
        for (const auto& key:QStringList{"ignite3Zone","ignite3StorageProfile","ignite3Colocate"})
            options.value(key)->setReadOnly(existing);
    } else if (p.driver==K::Ignite2) {
        auto* storage=formStyle::section(settingsColumn,"缓存配置","server");
        option(storage,"ignite2Atomicity","原子模式");
        options.value("ignite2Atomicity")->setPlaceholderText("ATOMIC / TRANSACTIONAL");
        options.value("ignite2Atomicity")->setReadOnly(existing);
    } else if (navidog::supportsTableTablespace(p.driver)) {
        tablespaceOption(formStyle::section(settingsColumn, "存储", "server"));
    } else if (p.driver == K::SQLite) {
        auto* form = formStyle::section(settingsColumn, "存储与校验", "database");
        form->addRow(withoutRowid);
        form->addRow(strict);
    }
    if (p.driver == K::TimescaleDb && !existing && n.tableProperties.value("timescaleHypertableDraft").toBool()) {
        auto* form = formStyle::section(settingsColumn, "超表分区", "clock");
        timescaleTimeColumn_ = new navidog::ui::ContextSelect;
        timescaleTimeColumn_->setObjectName("timescaleTimeColumn");
        timescaleTimeColumn_->setEditable(true);
        timescaleTimeColumn_->lineEdit()->setPlaceholderText("选择非空时间字段");
        timescaleInterval_ = new navidog::ui::TextInput;
        timescaleInterval_->setObjectName("timescaleChunkInterval");
        timescaleInterval_->setPlaceholderText("例如 7 days，整数键填正整数");
        form->addRow("时间字段", timescaleTimeColumn_);
        form->addRow("分块间隔", timescaleInterval_);
        const auto reloadColumns = [this] {
            const auto selected=timescaleTimeColumn_->currentText();
            const QSignalBlocker guard(timescaleTimeColumn_);
            timescaleTimeColumn_->clear();
            for (const auto& column:model->columns) timescaleTimeColumn_->addItem(column.name);
            timescaleTimeColumn_->setEditText(selected);
            timescaleTimeColumn_->refreshDisplay();
        };
        connect(model,&QAbstractItemModel::dataChanged,this,reloadColumns);
        connect(model,&QAbstractItemModel::rowsInserted,this,reloadColumns);
        connect(model,&QAbstractItemModel::rowsRemoved,this,reloadColumns);
        connect(model,&QAbstractItemModel::modelReset,this,reloadColumns);
        connect(timescaleTimeColumn_,&QComboBox::editTextChanged,this,[this]{updateSql();emit draftChanged();});
        connect(timescaleInterval_,&QLineEdit::textChanged,this,[this]{updateSql();emit draftChanged();});
        reloadColumns();
    }
    if (p.driver != K::SQLite) {
        withoutRowid->hide();
        strict->hide();
    }
    if (settingsColumn->count()) {
        formStyle::alignLabels(settings);
        sections->addTab(settings, quickActionIcon(Icon::Settings, false), "选项");
    } else {
        delete settings;
    }
    comment = new navidog::ui::MultiLineInput(this);
    comment->setObjectName("tableComment");
    comment->setPlaceholderText("表注释");
    if (p.driver != K::SQLite && p.driver != K::QuestDb && p.driver!=K::Ignite3 && p.driver!=K::Ignite2 &&
        !navidog::isGenericJdbc(p.driver)) {
        auto* commentPage = new QWidget;
        auto* commentLayout = new QVBoxLayout(commentPage);
        commentLayout->setContentsMargins(18, 18, 18, 18);
        commentLayout->addWidget(comment);
        sections->addTab(commentPage, quickActionIcon(Icon::Message, false), "注释");
    } else {
        comment->hide();
    }
    sql = new SqlReadOnlyView(this);
    sql->setDatabaseKind(p.driver);
    sql->setObjectName("tableSqlPreview");
    sections->addTab(sql->withActions(), formStyle::icon("file-code"), "SQL 预览");

    auto* footer = new QVBoxLayout;
    footer->setContentsMargins(12, 8, 12, 9);
    feedbackBar_ = new QFrame;
    feedbackBar_->setObjectName("tableDesignFeedback");
    auto* feedbackLayout = new QHBoxLayout(feedbackBar_);
    feedbackLayout->setContentsMargins(10, 6, 10, 6);
    feedbackLayout->setSpacing(8);
    feedbackIcon_ = new QLabel;
    feedbackIcon_->setObjectName("tableDesignFeedbackIcon");
    feedbackLayout->addWidget(feedbackIcon_, 0, Qt::AlignTop);
    message = new QLabel;
    message->setObjectName("tableDesignMessage");
    message->setTextFormat(Qt::PlainText);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    message->setWordWrap(true);
    feedbackLayout->addWidget(message, 1);
    footer->addWidget(feedbackBar_);
    layout->addLayout(footer);
    if (createSchema_) {
        setSchemaChoices({n.schema});
        connect(createSchema_, &QComboBox::editTextChanged, this, [this](const QString &schema) {
            if (baseline.exists || baseline.node.schema == schema.trimmed()) return;
            baseline.node.schema = schema.trimmed();
            setConnectionProfile(profile);
            updateSql();
            emit draftChanged();
        });
    }
    connect(save,&QToolButton::clicked,this,&TablePane::requestSave);connect(reload,&QToolButton::clicked,this,&TablePane::requestReload);connect(stop,&QToolButton::clicked,this,&TablePane::stopRequested);connect(add,&QToolButton::clicked,this,[this]{addItem();});connect(insert,&QToolButton::clicked,this,[this]{addItem(true);});connect(remove,&QToolButton::clicked,this,&TablePane::removeItem);connect(up,&QToolButton::clicked,this,[this]{auto r=fields->currentIndex().row();model->moveColumn(r,-1);fields->setCurrentIndex(model->index(qMax(0,r-1),0));});connect(down,&QToolButton::clicked,this,[this]{auto r=fields->currentIndex().row();model->moveColumn(r,1);fields->setCurrentIndex(model->index(qMin(model->rowCount()-1,r+1),0));});
    auto changed=[this]{updateSql();emit draftChanged();};for(auto* m:objectModels){connect(m,&QAbstractItemModel::dataChanged,this,changed);connect(m,&QAbstractItemModel::rowsInserted,this,changed);connect(m,&QAbstractItemModel::rowsRemoved,this,changed);}connect(model,&QAbstractItemModel::dataChanged,this,changed);connect(model,&QAbstractItemModel::rowsInserted,this,changed);connect(model,&QAbstractItemModel::rowsRemoved,this,changed);connect(model,&QAbstractItemModel::rowsMoved,this,changed);connect(name,&QLineEdit::textChanged,this,changed);connect(comment,&QPlainTextEdit::textChanged,this,changed);for(auto* input:options)connect(input,&QLineEdit::textChanged,this,changed);connect(withoutRowid,&QCheckBox::toggled,this,changed);connect(strict,&QCheckBox::toggled,this,changed);connect(sections,&QTabWidget::currentChanged,this,[this]{commitEditor();updateTools();});
    connect(fields,&QWidget::customContextMenuRequested,this,[this](QPoint at){navidog::ui::ContextMenu menu;navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Add, "添加字段",this,[this]{addItem();});navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Add, "插入字段",this,[this]{addItem(true);});navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Remove, "删除字段",this,[this]{removeItem();});menu.addSeparator();auto index=fields->currentIndex();
    if (profile.driver == K::QuestDb) {
        for (const int column : {2,3}) {
            const auto cell = model->index(index.row(), column);
            navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Key,
                column==2 ? "指定时间戳" : "去重键", this, [this,cell] {
                    const bool enabled = cell.data(Qt::CheckStateRole).toInt() == Qt::Checked;
                    model->setData(cell, enabled ? Qt::Unchecked : Qt::Checked, Qt::CheckStateRole);
                })->setEnabled(!profile.readOnly && cell.isValid() && (model->flags(cell) & Qt::ItemIsUserCheckable));
        }
        menu.execAt(fields->viewport()->mapToGlobal(at),fields);
        return;
    }
    navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Key, "主键",this,[this,index]{if(index.isValid())model->setData(model->index(index.row(),3),model->columns[index.row()].primaryKey?Qt::Unchecked:Qt::Checked,Qt::CheckStateRole);})->setEnabled(index.isValid());for (const int offset : {-1, 1}) {
        auto* order = navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Key,
            offset < 0 ? "主键顺序前移" : "主键顺序后移", this,
            [this, index, offset] { model->movePrimaryKey(index.row(), offset); });
        order->setEnabled(!profile.readOnly && model->adjacentPrimaryKey(index.row(), offset) >= 0);
    }
    menu.execAt(fields->viewport()->mapToGlobal(at),fields);});
    if (p.driver == K::TdSql) baseline.tdSqlLayout = "single";
    if(!existing){navidog::TableColumn c;c.name="id";c.type=p.driver==K::SpannerPostgres?"bigint":(p.driver==K::BigQuery || p.driver==K::Spanner)?"INT64":p.driver==K::Access?"LONG":navidog::usesOracleSql(p.driver)?"NUMBER":p.driver==K::ManticoreSearch?"BIGINT":p.driver==K::ClickHouse?"UInt64":"INTEGER";c.primaryKey=(p.driver==K::Databend || p.driver==K::GBase8a || p.driver==K::QuestDb || p.driver==K::Materialize || p.driver==K::Dremio)?0:1;c.nullable=false;
        if (p.driver==K::QuestDb) {
            c.name="ts";
            c.type="TIMESTAMP";
            navidog::setQuestDbColumnStorage(c,true,false);
        }
        QVector<navidog::TableColumn> initial{c};
        if (p.driver==K::KwDb && navidog::kwdbTimeSeries(n)) {
            initial[0].name="ts";
            initial[0].type="TIMESTAMPTZ";
            initial[0].nullable=false;
            initial[0].primaryKey=0;
            navidog::TableColumn reading;
            reading.name="reading";
            reading.type="DOUBLE PRECISION";
            initial << reading;
            navidog::TableColumn device;
            device.name="device";
            device.type="INT";
            device.nullable=false;
            device.attributes="PRIMARY TAG";
            initial << device;
        }
        if (p.driver==K::CnosDb) {
            initial[0].name="time";
            initial[0].type="TIMESTAMP";
            initial[0].attributes="TIME";
            navidog::TableColumn label;
            label.name="device";
            label.type="STRING";
            label.attributes="TAG";
            label.primaryKey=2;
            navidog::TableColumn value;
            value.name="reading";
            value.type="DOUBLE";
            value.attributes="FIELD";
            initial<<label<<value;
        }
        if (p.driver==K::IoTDb) {
            initial[0].name="time";
            initial[0].type="TIMESTAMP";
            initial[0].attributes="TIME";
            navidog::TableColumn field;
            field.name="reading";
            field.type="DOUBLE";
            field.attributes="FIELD";
            initial<<field;
        }
        if (p.driver==K::Tdengine) {
            initial[0].name="ts";
            initial[0].type="TIMESTAMP";
            navidog::TableColumn value;
            value.name="reading";
            value.type="DOUBLE";
            initial<<value;
            if (n.tableProperties.value("tdengineTableKind")=="SUPER_TABLE") {
                navidog::TableColumn tag;
                tag.name="device";
                tag.type="NCHAR(64)";
                tag.attributes="TAG";
                initial<<tag;
            }
        }
        model->resetColumns(initial);
        fields->setCurrentIndex(model->index(0,0));
        loaded=true;
        baseline.detailsLoaded=true;
        baseline=definition();
        setFocusProxy(name);
    }
    updateTools();
    updateSql();
}
navidog::TableDefinition TablePane::definition()const {auto d=baseline;d.node.object=d.node.name=name->text().trimmed();d.columns=model->columns;d.objects.clear();for(auto key:objectModels.keys())d.objects<<objectModels[key]->objects;d.comment=comment->toPlainText();if(options.contains("engine"))d.engine=options["engine"]->text().trimmed();if(options.contains("charset"))d.charset=options["charset"]->text().trimmed();if(options.contains("collation"))d.collation=options["collation"]->text().trimmed();if(options.contains("rowFormat"))d.rowFormat=options["rowFormat"]->text().trimmed();if(options.contains("tablespace"))d.tablespace=options["tablespace"]->text().trimmed();d.withoutRowid=withoutRowid->isChecked();d.strict=strict->isChecked();
    if (profile.driver==K::Ignite3 && !d.exists && options.contains("ignite3Zone")) {
        d.node.tableProperties["ignite3Zone"]=options.value("ignite3Zone")->text().trimmed();
        d.node.tableProperties["ignite3StorageProfile"]=options.value("ignite3StorageProfile")->text().trimmed();
        d.node.tableProperties["ignite3ColocateInput"]=options.value("ignite3Colocate")->text().trimmed();
    }
    if (profile.driver==K::Ignite2 && !d.exists && options.contains("ignite2Atomicity"))
        d.node.tableProperties["ignite2Atomicity"]=options.value("ignite2Atomicity")->text().trimmed().toUpper();
    if (storageProvider_ && !d.exists) {
        d.engine=storageProvider_->currentText();
        if (inceptorBuckets_) {
            if (d.engine=="TORC") d.node.tableProperties["inceptorBuckets"]=inceptorBuckets_->value();
        } else {
            d.node.tableProperties[navidog::usesSparkObjectDialect(profile.driver) ? "sparkDeltaRowTracking" :
                profile.driver==K::Impala ? "impalaIcebergV2" : "hiveCreateTransactional"]=storageWriteMode_->isChecked();
        }
    }
    if (databricksCatalogCommits_ && !d.exists)
        d.node.tableProperties["databricksCatalogCommits"]=databricksCatalogCommits_->isChecked();
    if (snowflakeTableType_ && !d.exists) {
        const bool hybrid=snowflakeTableType_->currentIndex()==1;
        d.node.tableProperties["snowflakeHybrid"]=hybrid;
        d.engine=hybrid ? "HYBRID" : "";
    }
    if (timescaleTimeColumn_) {
        d.timescaleTimeColumn=timescaleTimeColumn_->currentText().trimmed();
        d.timescaleChunkInterval=timescaleInterval_->text().trimmed();
    }
    if (goldenDbGroups_ && !d.exists) {
        d.goldenDbShardKeys.clear();
        d.goldenDbGroups.clear();
        if (placementMode_->currentData() == QString("hash")) {
            d.goldenDbShardKeys << placementKey_->currentText().trimmed();
            for (const auto& group : goldenDbGroups_->text().split(','))
                d.goldenDbGroups << group.trimmed();
        }
    } else if (profile.driver == K::TdSql) {
        d.tdSqlLayout = placementMode_->currentData().toString();
        d.tdSqlShardKey = d.tdSqlLayout == "single" || d.tdSqlLayout == "broadcast"
            ? QString{} : placementKey_->currentText().trimmed();
    }
    return d;
}
bool TablePane::dirty()const {return !navidog::sameTableStructure(definition(),baseline) || name->text().trimmed()!=baseline.node.object;}
void TablePane::commitEditor(){save->setFocus();if(auto* focus=QApplication::focusWidget();focus && isAncestorOf(focus) && (focus->parent()==fields->viewport() || qobject_cast<QTableView*>(focus->parentWidget()))){focus->clearFocus();}for(auto* v:objectViews)v->setFocus();QApplication::sendPostedEvents();}
void TablePane::focusName() {
    name->setFocus(Qt::OtherFocusReason);
    QTimer::singleShot(0, this, [this] {
        if (isVisible() && !name->isReadOnly() && !QApplication::activeModalWidget())
            name->setFocus(Qt::OtherFocusReason);
    });
}

bool TablePane::matchesTable(const QString &id, const navidog::CatalogNode &table,
                             bool wholeSchema) const {
    const auto &node = tableNode();
    return profileId == id && node.database == table.database &&
           node.schema == table.schema && (wholeSchema || node.object == table.object);
}

QString TablePane::tabTitle() const {
    return QString(baseline.exists ? "修改表 · " : "新建表 · ") +
           (name->text().isEmpty() ? "未命名" : name->text()) + (dirty() ? " *" : "");
}

bool TablePane::canSave() const {
    return save->isEnabled();
}

void TablePane::requestReload() {
    emit reloadRequested();
}

void TablePane::requestSave() {
    if (canSave())
        emit saveRequested();
}

void TablePane::setSchemaChoices(const QStringList &values) {
    if (!createSchema_) return;
    const QSignalBlocker blocker(createSchema_);
    auto schemas = values;
    schemas << baseline.node.schema;
    schemas.removeAll(QString{});
    schemas.removeDuplicates();
    schemas.sort(Qt::CaseInsensitive);
    createSchema_->clear();
    createSchema_->addItems(schemas);
    createSchema_->setEditText(baseline.node.schema);
    createSchema_->refreshDisplay();
}

void TablePane::setConnectionProfile(const navidog::ConnectionProfile &value) {
    profile = value;
    if (!triggerSql) return;
    triggerSql->setDiagnosticContext(profile.driver, navidog::metadataDatabase(profile, baseline.node.database), baseline.node.schema, false,
        navidog::compilerServerVersions(profile.driver, profile.version, profile.detectedVersion, profile.serverVersion));
}

void TablePane::setFeedback(const QString& text, Feedback level) {
    const auto state = level == Feedback::Error ? "error" : level == Feedback::Warning ? "warning" : "info";
    if (feedbackBar_->property("level").toString() != state) {
        for (auto* widget : {static_cast<QWidget*>(feedbackBar_), static_cast<QWidget*>(message)}) {
            widget->setProperty("level", state);
            widget->style()->unpolish(widget);
            widget->style()->polish(widget);
        }
    }
    using Icon = navidog::ui::QuickActionIcon;
    const auto icon = level == Feedback::Error ? Icon::Close : Icon::Info;
    feedbackIcon_->setPixmap(navidog::ui::quickActionIcon(icon, false,
                              QColor(level == Feedback::Error ? "#a33231" : level == Feedback::Warning ? "#815803" : "#416681")).pixmap(16, 16));
    message->setText(text);
}

void TablePane::setDesignInProgress(bool running, const QString &status) {
    designInProgress_ = running;
    setBusy(workspaceBusy_);
    if (!status.isEmpty())
        setFeedback(status);
}

void TablePane::invalidateTable(const QString &replacementName) {
    needsReload = true;
    if (!replacementName.isEmpty()) {
        baseline.node.name = baseline.node.object = replacementName;
        name->setText(replacementName);
    }
    updateSql();
    setFeedback("表已变化，请重新读取结构。", Feedback::Warning);
}

void TablePane::invalidateConnection() {
    needsReload = true;
    loaded = false;
    setBusy(workspaceBusy_);
    setFeedback("连接配置已修改，请重新读取表结构。", Feedback::Warning);
}

void TablePane::updateDraftTriggerContext(const navidog::TableDefinition& draft) {
    if (!triggerSql) return;
    const auto target = draftTriggerTarget(profile, draft.node, baseline.exists);
    if (!target.isEmpty() && target != draftTriggerTarget_) {
        auto* model = objectModels[int(O::Trigger)];
        bool updated = false;
        for (auto& trigger : model->objects) {
            if (!trigger.originalName.isEmpty() || !trigger.protectedReason.isEmpty()) continue;
            const auto sql = moveTriggerTarget(trigger.sql, draftTriggerTarget_, target, profile.driver);
            if (sql == trigger.sql) continue;
            trigger.sql = sql;
            updated = true;
        }
        draftTriggerTarget_ = target;
        if (updated) syncTriggerEditor();
    }
    auto metadata = std::make_shared<navidog::MetadataSnapshot>();
    metadata->driver = profile.driver;
    metadata->database = navidog::metadataDatabase(profile, draft.node.database);
    metadata->schema = draft.node.schema;
    metadata->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    metadata->verified = true;
    metadata->columnsComplete = true;
    if (!metadata->schema.isEmpty()) metadata->searchPath << metadata->schema;
    if (!draft.node.object.isEmpty()) {
        navidog::MetadataObject table;
        table.kind = "table";
        table.database = metadata->database;
        table.schema = metadata->schema;
        table.name = draft.node.object;
        table.key = navidog::metadataObjectFingerprint(table.kind, table.schema, table.name);
        for (const auto& column : draft.columns) {
            navidog::MetadataColumn field;
            field.name = column.name;
            field.type = column.type;
            table.columns << field;
        }
        metadata->objects << table;
    }
    triggerSql->setMetadataSnapshot(metadata);
}

void TablePane::updateSql() {
    try {
        updateDraftTriggerContext(definition());
        const auto changes = navidog::tableChangeSql(profile, baseline, definition());
        const auto jdbcDialect = navidog::isGenericJdbc(profile.driver) ?
            navidog::genericJdbcTableDesignDialect(baseline.node) : K::Unknown;
        if (jdbcDialect!=K::Unknown) sql->setDatabaseKind(jdbcDialect);
        sql->setSourceSql(changes.join(";\n\n") + (changes.isEmpty() ? "" : ";"));
        if (!designInProgress_) {
            const bool autoCommit = navidog::isMySqlFamily(profile.driver) || navidog::isDistributedPostgres(profile.driver) ||
                profile.driver==K::Snowflake || profile.driver==K::DatabricksSql || profile.driver==K::ClickHouse || profile.driver==K::Databend || profile.driver==K::Ignite3 || profile.driver==K::Ignite2 ||
                                    navidog::usesOracleSql(profile.driver) || navidog::usesSchemaOnlyJdbc(profile.driver) || profile.driver == K::H2 ||
                                    jdbcDialect==K::H2 || jdbcDialect==K::HsqlDb;
            if (needsReload)
                setFeedback("需要重新读取完整表结构；重新读取前可复制 SQL 保留当前草稿。", Feedback::Warning);
            else if (changes.isEmpty())
                setFeedback("没有待保存的修改");
            else
                setFeedback(QString("%1 条待执行 SQL%2").arg(changes.size())
                                .arg(autoCommit ? "；此数据库的 DDL 会自动提交" : ""),
                            Feedback::Warning);
        }
        save->setEnabled(!workspaceBusy_ && !designInProgress_ && loaded &&
                         !needsReload && !profile.readOnly && !profile.http.enabled &&
                         !changes.isEmpty());
    } catch (const std::exception &error) {
        sql->setSourceSql({});
        if (!designInProgress_)
            setFeedback(QString::fromUtf8(error.what()), Feedback::Error);
        save->setEnabled(false);
    }
}

void TablePane::updateWorkspaceActivity(Activity activity) {
    exclusiveOperation_ = activity.exclusiveOperation;
    setBusy(activity.busy);
}

void TablePane::setBusy(bool busy) {
    workspaceBusy_ = busy;
    const bool interactive = !busy && !designInProgress_;
    reload->setEnabled(!exclusiveOperation_ && !designInProgress_);
    for (auto *button : {insert, up, down})
        button->setEnabled(interactive && loaded && !profile.readOnly);
    if (profile.driver == K::DuckDb)
        objectModels[int(O::Index)]->allowConstraintEdits = !baseline.exists;
    updateTools();
    sections->setEnabled(interactive && loaded);
    if (navidog::isGenericJdbc(profile.driver))
        fields->setEditTriggers(profile.readOnly || navidog::genericJdbcTableDesignDialect(baseline.node)==K::Unknown
            ? QAbstractItemView::NoEditTriggers : (QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed |
                QAbstractItemView::AnyKeyPressed));
    name->setEnabled(interactive);
    if (createSchema_) createSchema_->setEnabled(interactive && !baseline.exists && !profile.readOnly);
    if (storageProvider_) {
        storageProvider_->setEnabled(interactive && !baseline.exists && !profile.readOnly);
        const bool spark=navidog::usesSparkObjectDialect(profile.driver);
        const bool impala=profile.driver==K::Impala;
        if (inceptorBuckets_) inceptorBuckets_->setEnabled(storageProvider_->isEnabled() && storageProvider_->currentText()=="TORC");
        if (storageWriteMode_) storageWriteMode_->setEnabled(storageProvider_->isEnabled() &&
            storageProvider_->currentText()==(spark ? "DELTA" : impala ? "ICEBERG" : "ORC"));
        if (impala) fields->setColumnHidden(3,(baseline.exists ? baseline.engine : storageProvider_->currentText())!="KUDU");
        if (spark) {
            for (int i=0;i<sections->count();++i) {
                const auto value=sections->widget(i)->property("objectKind");
                if (value.isValid() && value.toInt()==int(O::Check))
                    sections->setTabVisible(i,(baseline.exists ? baseline.engine : storageProvider_->currentText())=="DELTA");
            }
        }
    }
    if (databricksCatalogCommits_) databricksCatalogCommits_->setEnabled(interactive && !baseline.exists && !profile.readOnly);
    if (snowflakeTableType_) snowflakeTableType_->setEnabled(interactive && !baseline.exists && !profile.readOnly);
    if (timescaleTimeColumn_) {
        const bool writable=interactive && loaded && !baseline.exists && !profile.readOnly;
        timescaleTimeColumn_->setEnabled(writable);
        timescaleInterval_->setEnabled(writable);
    }
    if (tablespacePicker_) {
        const auto supported = navidog::supportsTableTablespace(profile.driver, baseline.exists);
        const auto partitioned = baseline.node.tableProperties.value("partitionedTable").toBool();
        tablespacePicker_->setEnabled(interactive && loaded && !profile.readOnly && supported && !partitioned);
        tablespacePicker_->lineEdit()->setPlaceholderText(baseline.exists ? "选择目标表空间" : "使用数据库默认表空间");
        if (!supported) tablespacePicker_->setToolTip("已有 Db2 表的表空间通过专用迁移 SQL 调整");
        else if (partitioned) tablespacePicker_->setToolTip("分区表需要针对各分区管理表空间");
    }
    if (profile.driver==K::Db2 && objectViews.contains(int(O::Index)))
        objectViews.value(int(O::Index))->setColumnHidden(8,
            !baseline.node.tableProperties.value("db2PartitionedTable").toBool());
    if (placementMode_) {
        const auto choosePlacement = interactive && loaded && !baseline.exists && !profile.readOnly;
        placementMode_->setEnabled(choosePlacement);
        const auto hash = choosePlacement && placementMode_->currentData() == QString("hash");
        placementKey_->setEnabled(hash);
        if (goldenDbGroups_) goldenDbGroups_->setEnabled(hash);
    }
    stop->setEnabled(designInProgress_);
    save->setEnabled(false);
    if (interactive)
        updateSql();
}

QString TablePane::applyDesignResult(const navidog::TableDesignResult &result, bool saved) {
    QString detail;
    if (result.cancelled || !result.error.isEmpty()) {
        needsReload |= result.partial;
        if (result.partial && !baseline.exists && result.definition.exists) {
            baseline.node=result.definition.node;
            baseline.exists=true;
            baseline.detailsLoaded=false;
            kind=navidog::WorkspaceTabKind::AlterTable;
            name->setReadOnly(true);
            reload->show();
            emit draftChanged();
        }
        updateSql();
        detail = result.error.isEmpty() ? QString("表操作已停止") : result.error;
        if (result.rolledBack)
            detail += "\n本次表结构修改已回滚。";
        if (result.partial)
            detail += navidog::isGenericJdbc(profile.driver)
            ? "\nDDL 的提交结果待确认，请重新读取表结构。"
            : "\n已有部分 DDL 提交，请重新读取表结构后再修改。";
        setFeedback(detail, result.cancelled && !result.partial ? Feedback::Warning : Feedback::Error);
    } else {
        acceptDefinition(result.definition);
        detail = !result.refreshError.isEmpty()
            ? "表结构已保存，但刷新未完成，请重新读取。\n" + result.refreshError
            : saved ? "表结构已保存" : "已读取表结构";
        setFeedback(detail, result.refreshError.isEmpty() ? Feedback::Info : Feedback::Warning);
        emit draftChanged();
    }
    return detail;
}
void TablePane::acceptDefinition(const navidog::TableDefinition& d){baseline=d;if(createSchema_){const QSignalBlocker blocker(createSchema_);createSchema_->setEditText(d.node.schema);createSchema_->refreshDisplay();}loaded=true;needsReload=d.exists && !d.detailsLoaded;kind=navidog::WorkspaceTabKind::AlterTable;name->setText(d.node.object);name->setReadOnly(true);model->resetColumns(d.columns);if(model->rowCount())fields->setCurrentIndex(model->index(0,0));for(auto* m:objectModels)m->resetObjects(d.objects);{QSignalBlocker block(comment);comment->setPlainText(d.comment);}auto values=QMap<QString,QString>{{"engine",d.engine},{"charset",d.charset},{"collation",d.collation},{"rowFormat",d.rowFormat},{"tablespace",d.tablespace}};for(auto key:options.keys()){QSignalBlocker block(options[key]);options[key]->setText(values[key]);}{QSignalBlocker block(withoutRowid);withoutRowid->setChecked(d.withoutRowid);}{QSignalBlocker block(strict);strict->setChecked(d.strict);}
    if (profile.driver==K::Ignite3 && options.contains("ignite3Zone")) {
        for (const auto& key:QStringList{"ignite3Zone","ignite3StorageProfile","ignite3Colocate"}) {
            auto* input=options.value(key);
            const QSignalBlocker guard(input);
            input->setReadOnly(d.exists);
            input->setText(d.node.tableProperties.value(key).toString());
        }
        options.value("ignite3Colocate")->setText(d.exists ?
            navidog::formatIdentifierList(d.node.tableProperties.value("ignite3Colocate").toStringList(),profile.driver) :
            d.node.tableProperties.value("ignite3ColocateInput").toString());
        for (int tab=0;tab<sections->count();++tab) {
            const auto object=sections->widget(tab)->property("objectKind");
            if (object.isValid() && object.toInt()==int(O::Index)) sections->setTabVisible(tab,d.exists);
        }
    }
    if (profile.driver==K::Ignite2 && options.contains("ignite2Atomicity")) {
        auto* input=options.value("ignite2Atomicity");
        const QSignalBlocker guard(input);
        input->setReadOnly(d.exists);
        input->setText(d.node.tableProperties.value("ignite2Atomicity").toString());
        for (int tab=0;tab<sections->count();++tab) {
            const auto object=sections->widget(tab)->property("objectKind");
            if (object.isValid() && object.toInt()==int(O::Index)) sections->setTabVisible(tab,d.exists);
        }
    }
    if (storageProvider_) {
        const QSignalBlocker storageBlock(storageProvider_);
        const QSignalBlocker transactionalBlock(storageWriteMode_);
        if (!d.engine.isEmpty() && storageProvider_->findText(d.engine)<0) storageProvider_->addItem(d.engine);
        const bool spark=navidog::usesSparkObjectDialect(profile.driver);
        const bool impala=profile.driver==K::Impala;
        storageProvider_->setCurrentText(d.engine.isEmpty() ?
            QString(profile.driver==K::ArgoDb ? "HOLODESK" : spark || impala ? "PARQUET" : "ORC") : d.engine);
        if (inceptorBuckets_) {
            const QSignalBlocker bucketBlock(inceptorBuckets_);
            inceptorBuckets_->setValue(d.node.tableProperties.value("inceptorBuckets",4).toInt());
        }
        if (storageWriteMode_) storageWriteMode_->setChecked(impala ? d.node.tableProperties.value("impalaIcebergV2").toBool() :
            spark ? d.node.tableProperties.value("sparkDeltaRowTracking").toBool() : d.exists ? d.node.tableProperties.value("transactional").toString().toLower()=="true" :
            d.node.tableProperties.value("hiveCreateTransactional").toBool());
    }
    if (databricksCatalogCommits_) {
        const QSignalBlocker blocker(databricksCatalogCommits_);
        databricksCatalogCommits_->setChecked(d.node.tableProperties.value("databricksCatalogCommits").toBool());
    }
    if (snowflakeTableType_) {
        const QSignalBlocker blocker(snowflakeTableType_);
        snowflakeTableType_->setCurrentIndex(d.engine=="HYBRID" ? 1 : 0);
    }
    if (timescaleTimeColumn_) {
        const QSignalBlocker timeGuard(timescaleTimeColumn_);
        const QSignalBlocker intervalGuard(timescaleInterval_);
        timescaleTimeColumn_->setEditText(d.timescaleTimeColumn);
        timescaleTimeColumn_->refreshDisplay();
        timescaleInterval_->setText(d.timescaleChunkInterval);
    }
    if (placementMode_) {
        const QSignalBlocker layoutGuard(placementMode_);
        const QSignalBlocker keyGuard(placementKey_);
        if (goldenDbGroups_) {
            const QSignalBlocker groupsGuard(goldenDbGroups_);
            const bool hash = !d.goldenDbShardKeys.isEmpty();
            const bool advanced = !d.goldenDbPlacement.isEmpty() && !hash;
            if (advanced && placementMode_->findData("advanced") < 0)
                placementMode_->addItem("原生分布","advanced");
            placementMode_->setCurrentIndex(placementMode_->findData(advanced ? "advanced" : hash ? "hash" : "single"));
            placementMode_->setToolTip(d.goldenDbPlacement);
            placementKey_->setEditText(d.goldenDbShardKeys.join(", "));
            goldenDbGroups_->setText(d.goldenDbGroups.join(", "));
        } else {
            if (d.tdSqlLayout == "range" && placementMode_->findData("range") < 0)
                placementMode_->addItem("范围分区","range");
            if (d.tdSqlLayout == "list" && placementMode_->findData("list") < 0)
                placementMode_->addItem("列表分区","list");
            placementMode_->setCurrentIndex(qMax(0,placementMode_->findData(d.tdSqlLayout)));
            placementKey_->setEditText(d.tdSqlShardKey);
        }
        placementKey_->refreshDisplay();
    }
    reload->show();updateTools();setBusy(workspaceBusy_);syncTriggerEditor();if(!pendingKind.isEmpty()){auto k=pendingKind,n=pendingName;auto op=pendingOperation;pendingKind.clear();focusObject(k,n,op);}}
QJsonObject TablePane::sessionState()const {
    QJsonObject state{{"kind",baseline.exists?"alterTable":"createTable"},{"profileId",profileId},
        {"database",database},{"schema",baseline.node.schema},{"object",baseline.node.object},
        {"tableName",name->text()},{"baseline",navidog::tableDefinitionJson(baseline)},
        {"draft",navidog::tableDefinitionJson(definition())},{"loaded",loaded},{"needsReload",needsReload},
        {"tableObjectsV1",true},{"section",sections->currentIndex()}};
    if (navidog::isGenericJdbc(profile.driver)) {
        state["jdbcTableDesign"] = QJsonObject{{"product",QJsonValue::fromVariant(baseline.node.tableProperties.value("jdbcTableDesignProduct"))},
            {"version",QJsonValue::fromVariant(baseline.node.tableProperties.value("jdbcTableDesignVersion"))},
            {"type",baseline.node.detail},{"id",baseline.node.key}};
    }
    return state;
}
void TablePane::restoreState(const QJsonObject& state) {
    auto before=state["baseline"],draft=state["draft"];
    if (before.isArray()) {
        before=QJsonObject{{"columns",before}};
        draft=QJsonObject{{"columns",state["columns"]}};
    }
    auto savedNode=baseline.node;
    if (navidog::isGenericJdbc(profile.driver)) {
        const auto saved=state.value("jdbcTableDesign").toObject();
        savedNode.detail=saved.value("type").toString();
        savedNode.key=saved.value("id").toString();
        savedNode.tableProperties["jdbcTableDesignProduct"]=saved.value("product").toString();
        savedNode.tableProperties["jdbcTableDesignVersion"]=saved.value("version").toString();
    }
    const bool exists=baseline.exists;
    auto original=navidog::tableDefinitionFromJson(before.toObject());
    if (!exists && original.columns.isEmpty()) original=baseline;
    original.node=savedNode;
    original.exists=exists;
    auto after=navidog::tableDefinitionFromJson(draft.toObject());
    after.node=savedNode;
    after.node.object=after.node.name=state["tableName"].toString();
    after.exists=exists;
    acceptDefinition(after);
    baseline=original;
    kind=exists?navidog::WorkspaceTabKind::AlterTable:navidog::WorkspaceTabKind::CreateTable;
    name->setReadOnly(exists);
    reload->setVisible(exists);
    loaded=state["loaded"].toBool();
    needsReload=state["needsReload"].toBool() || (exists &&
        (((navidog::usesPostgresTableDesignJdbc(profile.driver) || profile.driver==K::Db2) &&
         !state["tableObjectsV1"].toBool()) || !original.detailsLoaded ||
         ((profile.driver==K::Dameng || profile.driver==K::GoldenDb) && original.rawSql.isEmpty())));
    sections->setCurrentIndex(qBound(0,state["section"].toInt(),sections->count()-1));
    setBusy(workspaceBusy_);
}

void TablePane::updateTools() {
    const bool column = sections->currentWidget() == fieldPage_;
    const auto value = sections->currentWidget()->property("objectKind");
    const bool object = value.isValid();
    const auto type = O(value.toInt());
    const auto label = column ? QString("字段") : object ?
        (profile.driver==K::Hive && type==O::Index ? QString("唯一约束") : navidog::tableObjectKindName(type)) : QString{};
    const bool generic=navidog::isGenericJdbc(profile.driver);
    const bool editable = !workspaceBusy_ && !designInProgress_ && loaded && !profile.readOnly &&
        (!generic || navidog::genericJdbcTableDesignDialect(baseline.node)!=K::Unknown);
    const bool immutableConstraint = profile.driver == K::DuckDb && baseline.exists && object && type != O::Index;
    const bool hybrid=snowflakeTableType_ && snowflakeTableType_->currentIndex()==1;
    const bool unusedIndex=snowflakeTableType_ && object && type==O::Index && !hybrid;
    const bool inceptorIndex=usesTranswarpWarehouse(profile.driver) && object && type==O::Index;
    const bool globalIndexTable=baseline.exists && (profile.driver==K::ArgoDb ?
        baseline.engine=="HOLODESK" && baseline.node.tableProperties.value("holodesk.rowkey").toString().isEmpty() :
        QStringList{"HYPERBASE","HYPERDRIVE"}.contains(baseline.engine));
    const bool existingHybridCheck=hybrid && baseline.exists && object && type==O::Check;
    add->setVisible(column || object);
    const auto row=fields->currentIndex().row();
    const bool removeDraft=row>=0 && row<model->columns.size() && model->columns[row].originalName.isEmpty();
    remove->setVisible(object || column);
    add->setText("添加" + label);
    remove->setText(generic ? QString("移除新字段") : "删除" + label);
    const bool accessRule=profile.driver==K::Access && object && type==O::Check;
    add->setEnabled(editable && !accessRule && !immutableConstraint && !unusedIndex && !existingHybridCheck &&
        (!inceptorIndex || globalIndexTable));
    remove->setEnabled(editable && !accessRule && !immutableConstraint && !unusedIndex &&
        (!generic || removeDraft));
    add->setToolTip(immutableConstraint ? "DuckDB 请在新建表时定义此约束" : QString{});
    const bool ordered = !generic && column && (!baseline.exists || profile.driver == K::SQLite || navidog::isMySqlFamily(profile.driver) ||
        (usesTranswarpWarehouse(profile.driver) && baseline.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty()) ||
        (navidog::usesSparkObjectDialect(profile.driver) && QStringList{"DELTA","ICEBERG"}.contains(baseline.engine)));
    insert->setVisible(ordered);
    up->setVisible(ordered);
    down->setVisible(ordered);
}
void TablePane::addItem(bool insertAtCurrent){
    if (!add->isEnabled()) return;
    if(sections->currentWidget()==fieldPage_){int r=insertAtCurrent?qMax(0,fields->currentIndex().row()):model->rowCount();model->insertColumn(r,profile.driver);fields->setCurrentIndex(model->index(r,0));fields->edit(model->index(r,0));return;}auto v=sections->currentWidget()->property("objectKind");if(!v.isValid())return;auto type=O(v.toInt());auto* m=objectModels[int(type)];navidog::TableObject o;o.kind=type;auto base=navidog::tableObjectKindKey(type)+"_";int n=m->rowCount()+1;do{o.name=base+QString::number(n++);}while(std::any_of(m->objects.begin(),m->objects.end(),[&](auto a){return a.name==o.name;}));if (type == O::ForeignKey && profile.driver != K::SQLite)
    o.referenceSchema = (navidog::isMySqlFamily(profile.driver) || navidog::hasOlapWorkbench(profile.driver) || profile.driver==K::Teradata)
        ? baseline.node.database : baseline.node.schema;
    if (type==O::Index && profile.driver==K::BigQuery) o.method="SEARCH";
    if (type==O::Index && profile.driver==K::GBase8a) o.method="HASH";
    if (type==O::Index && profile.driver==K::QuestDb) o.method="BITMAP";
    if (type==O::Index && profile.driver==K::Phoenix) o.method="GLOBAL";
    if (type==O::Index && (profile.driver==K::Ignite3 || profile.driver==K::Ignite2)) o.method="SORTED";
    if (type==O::Index && profile.driver==K::Hive) { o.constraint=true; o.unique=true; }
    if(type==O::Trigger){auto d=definition();if(profile.driver==K::Dameng && !baseline.exists)d.node.schema.clear();auto table=draftTriggerTarget(profile,d.node,baseline.exists);auto trigger=d.node;trigger.object=o.name;auto id=navidog::tableQualifiedName(profile,trigger);if(profile.driver==K::SQLite)o.sql="CREATE TRIGGER "+id+" AFTER INSERT ON "+table+" BEGIN\n    SELECT 1;\nEND";else if(navidog::usesNativePostgres(profile.driver))o.sql="CREATE TRIGGER "+navidog::quoteIdentifier(o.name,profile.driver)+" AFTER INSERT ON "+table+" FOR EACH ROW EXECUTE FUNCTION "+navidog::quoteIdentifier(d.node.schema,profile.driver)+".trigger_function()";else if(profile.driver==K::SQLServer)o.sql="CREATE TRIGGER "+id+" ON "+table+" AFTER INSERT AS\nBEGIN\n    SET NOCOUNT ON;\nEND";else if(profile.driver==K::Firebird)o.sql="CREATE TRIGGER "+id+" FOR "+table+" ACTIVE AFTER INSERT POSITION 0 AS\nBEGIN\nEND";else if(navidog::usesOracleSql(profile.driver) || navidog::usesSchemaOnlyJdbc(profile.driver))o.sql="CREATE OR REPLACE TRIGGER "+id+" AFTER INSERT ON "+table+" FOR EACH ROW\nBEGIN\n    NULL;\nEND;";else o.sql="CREATE TRIGGER "+id+" AFTER INSERT ON "+table+" FOR EACH ROW\nBEGIN\n    SET @navidog_trigger_seen = 1;\nEND";}
    m->append(o);auto* view=objectViews[int(type)];view->setCurrentIndex(m->index(m->rowCount()-1,0));view->edit(view->currentIndex());}
void TablePane::removeItem(){
    if (!remove->isEnabled()) return;
    if(sections->currentWidget()==fieldPage_){model->removeColumn(fields->currentIndex().row());return;}auto v=sections->currentWidget()->property("objectKind");if(v.isValid()){auto* m=objectModels[v.toInt()];m->remove(objectViews[v.toInt()]->currentIndex().row());syncTriggerEditor();}}
void TablePane::syncTriggerEditor(){auto* m=objectModels[int(O::Trigger)];int r=objectViews[int(O::Trigger)]->currentIndex().row();QSignalBlocker block(triggerSql);bool valid=r>=0 && r<m->objects.size();triggerSql->setEnabled(valid && m->objects[r].protectedReason.isEmpty());triggerSql->setPlainText(valid?m->objects[r].sql:QString{});}
void TablePane::focusObject(const QString& key,const QString& object,int operation){if(!loaded){pendingKind=key;pendingName=object;pendingOperation=operation;return;}if(key=="primaryKey" || key=="primaryKeys"){sections->setCurrentWidget(fieldPage_);if(operation==2){for(int i=0;i<model->rowCount();++i)model->setData(model->index(i,3),Qt::Unchecked,Qt::CheckStateRole);}return;}if(key=="column" || key=="columns"){sections->setCurrentWidget(fieldPage_);int r=-1;for(int i=0;i<model->rowCount();++i)if(model->columns[i].name==object)r=i;if(r>=0){fields->setCurrentIndex(model->index(r,0));fields->scrollTo(model->index(r,0));}if(operation==1)addItem();else if(operation==2 && r>=0)removeItem();return;}
    auto type=key=="index" || key=="indexes"?O::Index:key=="foreignKey" || key=="foreignKeys"?O::ForeignKey:key=="check" || key=="checks"?O::Check:O::Trigger;for(int i=0;i<sections->count();++i)if(sections->widget(i)->property("objectKind").isValid() && sections->widget(i)->property("objectKind").toInt()==int(type))sections->setCurrentIndex(i);auto* m=objectModels[int(type)];int r=-1;for(int i=0;i<m->rowCount();++i)if(m->objects[i].name==object)r=i;auto* view=objectViews[int(type)];if(r>=0){view->setCurrentIndex(m->index(r,0));view->scrollTo(m->index(r,0));}if(operation==1)addItem();else if(operation==2 && r>=0)removeItem();else if((operation==3 || operation==4) && r>=0)m->setData(m->index(r,type==O::ForeignKey?9:2),operation==3?Qt::Checked:Qt::Unchecked,Qt::CheckStateRole);syncTriggerEditor();}
