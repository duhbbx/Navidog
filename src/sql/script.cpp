#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/firebird_terminator.hpp"
#include "quesail/sql/sqlserver_control.hpp"
#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <sstream>
namespace quesail::sql {
namespace {
std::string upper(std::string_view text){std::string out(text);std::transform(out.begin(),out.end(),out.begin(),[](unsigned char c){return std::toupper(c);});return out;}
bool postgresAtomicStart(std::string_view source, const std::vector<Token> &tokens,
                         std::size_t statement, std::size_t begin) {
    auto look = begin + 1;
    while (look < tokens.size() && tokens[look].kind == TokenKind::Comment) ++look;
    if (look == tokens.size() || tokens[look].kind != TokenKind::Word ||
        upper(source.substr(tokens[look].begin, tokens[look].end - tokens[look].begin)) != "ATOMIC")
        return false;
    auto first = std::lower_bound(tokens.begin(), tokens.end(), statement,
        [](const auto &token, auto offset) { return token.begin < offset; });
    const auto eat = [&](std::string_view word) {
        while (first != tokens.end() && first->kind == TokenKind::Comment) ++first;
        if (first == tokens.end() || first->kind != TokenKind::Word ||
            upper(source.substr(first->begin, first->end - first->begin)) != word)
            return false;
        ++first;
        return true;
    };
    if (!eat("CREATE")) return false;
    if (eat("OR") && !eat("REPLACE")) return false;
    return eat("FUNCTION") || eat("PROCEDURE");
}
// Vertica SQL functions contain one RETURN expression terminated before the final END.
bool verticaFunctionReturnEnd(std::string_view source,const std::vector<Token>& tokens,
                              std::size_t start,std::size_t separator) {
    auto first=std::lower_bound(tokens.begin(),tokens.end(),start,
        [](const Token& token,std::size_t offset){return token.begin<offset;});
    const auto word=[&](const Token& token) {
        return token.kind==TokenKind::Word ? upper(source.substr(token.begin,token.end-token.begin)) : std::string{};
    };
    const auto eat=[&](std::string_view keyword) {
        while (first!=tokens.end() && first->kind==TokenKind::Comment) ++first;
        if (first==tokens.end() || word(*first)!=keyword) return false;
        ++first;
        return true;
    };
    if (!eat("CREATE")) return false;
    if (eat("OR") && !eat("REPLACE")) return false;
    if (!eat("FUNCTION")) return false;
    for (;first!=tokens.end() && first->begin<tokens[separator].begin;++first) {
        if (word(*first)!="AS") continue;
        auto body=first+1;
        while (body!=tokens.end() && body->kind==TokenKind::Comment) ++body;
        if (body==tokens.end() || word(*body)!="BEGIN") continue;
        first=body+1;
        const auto terminator=tokens.begin()+separator;
        if (!eat("RETURN") || first>=terminator || std::any_of(first,terminator,[&](const Token& token) {
                return token.kind==TokenKind::Symbol && source[token.begin]==';';
            })) return false;
        auto end=terminator+1;
        while (end!=tokens.end() && end->kind==TokenKind::Comment) ++end;
        return end!=tokens.end() && word(*end)=="END";
    }
    return false;
}
bool white(std::string_view text){return std::all_of(text.begin(),text.end(),[](unsigned char c){return std::isspace(c);});}
std::vector<std::size_t> sqlServerControlBatches(std::string_view source, const std::vector<Token> &tokens) {
    std::vector<std::size_t> batches;
    std::size_t begin = 0;
    bool control = false, routine = false;
    std::string previous;
    const auto word = [&](std::size_t index) {
        while (index < tokens.size() && tokens[index].kind == TokenKind::Comment) ++index;
        return index < tokens.size() && tokens[index].kind == TokenKind::Word
            ? upper(source.substr(tokens[index].begin, tokens[index].end - tokens[index].begin))
            : std::string{};
    };
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const auto &token = tokens[i];
        if (token.kind == TokenKind::Comment) continue;
        const auto keyword = word(i);
        if (keyword == "GO") {
            const auto newline = token.begin ? source.rfind('\n', token.begin - 1) : std::string_view::npos;
            const auto line = newline == std::string_view::npos ? 0 : newline + 1;
            auto end = source.find('\n', token.end);
            if (end == std::string_view::npos) end = source.size();
            if (white(source.substr(line, token.begin - line)) && white(source.substr(token.end, end - token.end))) {
                if (control) batches.push_back(begin);
                begin = end;
                control = routine = false;
                previous.clear();
                continue;
            }
        }
        if (!control && !routine && (keyword == "CREATE" || keyword == "ALTER")) {
            auto kind = word(i + 1);
            if (kind == "OR" && word(i + 2) == "ALTER") kind = word(i + 3);
            routine = kind == "PROC" || kind == "PROCEDURE" || kind == "FUNCTION" || kind == "TRIGGER";
        }
        if (!control && !routine && !keyword.empty())
            control = detail::sqlServerControlKeyword(keyword, previous,
                keyword == "IF" || keyword == "BEGIN" ? word(i + 1) : "");
        previous = keyword;
    }
    if (control) batches.push_back(begin);
    return batches;
}
template<class Word> bool firebirdModulePrefix(Word word) {
    const auto verb = word(0);
    if (verb == "EXECUTE") return word(1) == "BLOCK";
    if (verb != "CREATE" && verb != "ALTER" && verb != "RECREATE") return false;
    std::size_t object = 1;
    if (verb == "CREATE" && word(object) == "OR") {
        if (word(++object) != "ALTER") return false;
        ++object;
    }
    const auto kind = word(object);
    return kind == "FUNCTION" || kind == "PROCEDURE" || kind == "TRIGGER" || kind == "PACKAGE";
}
std::vector<std::string> prefix(std::string_view source,Dialect dialect){auto parsed=lex(source,dialect);std::vector<std::string> words;for(auto token:parsed.tokens){if(token.kind==TokenKind::Comment)continue;words.push_back(upper(source.substr(token.begin,token.end-token.begin)));if(words.size()==12)break;}return words;}
}
bool isCompoundDefinition(std::string_view source,Dialect dialect) {
    if (isH2LexicalDialect(dialect)) return false;
    const auto words = prefix(source, dialect);
    if (words.empty()) return false;
    const auto& operation = words.front();
    if (dialect == Dialect::PostgreSQL && operation == "DO") return true;
    if (dialect==Dialect::SparkSql && operation=="BEGIN" &&
        (words.size()<2 || (words[1]!="TRANSACTION" && words[1]!="WORK"))) return true;
    if((dialect==Dialect::PostgreSQL || dialect==Dialect::HsqlDb) && operation=="ALTER" && words.size()>2 && words[1]=="SPECIFIC" && words[2]=="ROUTINE")return true;
    if (dialect == Dialect::Firebird)
        return firebirdModulePrefix([&](std::size_t i) -> std::string_view { return i < words.size() ? words[i] : std::string_view{}; });
    if (dialect == Dialect::Oracle) {
        if (operation == "BEGIN" || operation == "DECLARE") return true;
        if (words.size() > 5 && words[0] == "<" && words[1] == "<" &&
            words[3] == ">" && words[4] == ">" &&
            (words[5] == "BEGIN" || words[5] == "DECLARE")) return true;
    }
    const bool alterMySqlEvent = dialect == Dialect::MySQL && operation == "ALTER";
    if (operation != "CREATE" && !(dialect == Dialect::SQLServer && operation == "ALTER") &&
        !(dialect==Dialect::Teradata && operation=="REPLACE") && !alterMySqlEvent)
        return false;
    for (std::size_t i = 1; i < words.size(); ++i) {
        const auto& kind = words[i];
        if (dialect == Dialect::MySQL && kind == "EVENT") return true;
        if (kind == "PROCEDURE" || (dialect == Dialect::SQLServer && kind == "PROC") ||
            kind == "FUNCTION" || kind == "TRIGGER" || (dialect==Dialect::Teradata && kind=="MACRO") ||
            ((dialect == Dialect::Oracle || dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL) && kind == "PACKAGE") ||
            (dialect == Dialect::Oracle && kind == "TYPE")) return !alterMySqlEvent;
        if (kind == "TABLE" || kind == "VIEW" || kind == "INDEX" || kind == "DATABASE" || kind == "SCHEMA")
            return false;
    }
    return false;
}
bool isPackageDefinition(std::string_view source,Dialect dialect) {
    if(dialect!=Dialect::Oracle)return false;
    const auto words=prefix(source,dialect);
    if(words.size()<3 || words.front()!="CREATE")return false;
    std::size_t next=1;
    if(words.size()>3 && words[1]=="OR" && words[2]=="REPLACE")next+=2;
    if(next<words.size() && (words[next]=="EDITIONABLE" || words[next]=="NONEDITIONABLE"))++next;
    if(next<words.size() && words[next]=="FORCE")++next;
    return words.size()>next+1 && words[next]=="PACKAGE";
}
bool isPackageSpecification(std::string_view source,Dialect dialect) {
    if(dialect!=Dialect::Oracle)return false;
    const auto words=prefix(source,dialect);
    if(words.size()<3 || words.front()!="CREATE")return false;
    std::size_t next=1;
    if(words.size()>3 && words[1]=="OR" && words[2]=="REPLACE")next+=2;
    if(next<words.size() && (words[next]=="EDITIONABLE" || words[next]=="NONEDITIONABLE"))++next;
    if(next<words.size() && words[next]=="FORCE")++next;
    return words.size()>next+1 && words[next]=="PACKAGE" && words[next+1]!="BODY";
}
std::string_view statementSource(std::string_view source,StatementSpan span,Dialect dialect){
    if(span.begin>span.end || span.end>source.size())throw std::invalid_argument("invalid SQL statement span");
    auto end=span.end;
    if(dialect==Dialect::SQLServer && end<source.size() && source[end]==';')++end;
    return source.substr(span.begin,end-span.begin);
}
std::vector<StatementSpan> splitStatements(std::string_view source,Dialect dialect,ScriptLimits limits){
    if(source.size()>limits.bytes)throw std::runtime_error("SQL 脚本超过 " + std::to_string(limits.bytes / (1024 * 1024)) + " MB");auto parsed=lex(source,dialect);if(!parsed.diagnostics.empty())throw std::runtime_error(parsed.diagnostics.front().message);
    std::vector<StatementSpan> result;std::size_t start=0,index=0;std::string delimiter=";";bool leading=true;int triggerDepth=0;bool triggerBody=false,sqliteTrigger=false;
    const auto controlBatches = dialect == Dialect::SQLServer ? sqlServerControlBatches(source, parsed.tokens)
                                                              : std::vector<std::size_t>{};
    const auto controlBatch = [&] { return std::binary_search(controlBatches.begin(), controlBatches.end(), start); };
    std::size_t postgresAtomicDepth = 0;
    std::size_t hsqlCompoundDepth = 0;
    bool hsqlEndCase = false;
    std::size_t sparkDepth=0;
    const bool teradata=dialect==Dialect::Teradata;
    const bool exasol=dialect==Dialect::Exasol;
    bool exasolFunction=false,exasolBodyStarted=false,exasolEnded=false;
    bool teradataActionGroup=false;
    std::size_t actionParentheses=0;
    bool sparkProcedure=false, sparkCommandStart=true, sparkEndSuffix=false;
    std::string sparkPrevious;
    const auto sparkWord=[&](std::size_t next) {
        while (next<parsed.tokens.size() && parsed.tokens[next].kind==TokenKind::Comment) ++next;
        if (next==parsed.tokens.size() || parsed.tokens[next].kind!=TokenKind::Word) return std::string{};
        const auto token=parsed.tokens[next];
        return upper(source.substr(token.begin,token.end-token.begin));
    };
    bool plsqlUseSlash = false;
    bool postgresPackageEnded = false, postgresPackageNeedsSlash = false;
    bool firebirdAtStatementStart = dialect == Dialect::Firebird;
    bool firebirdModule = false, firebirdModuleBody = false, firebirdModuleEnded = false, firebirdLocalRoutine = false;
    std::size_t firebirdBlocks = 0;
    const auto firstToken = [&](std::size_t begin) {
        auto token = std::lower_bound(parsed.tokens.begin(), parsed.tokens.end(), begin,
            [](const Token &entry, std::size_t offset) { return entry.begin < offset; });
        while (token != parsed.tokens.end() && token->kind == TokenKind::Comment) ++token;
        return token;
    };
    const auto content = [&](std::size_t begin, std::size_t end) {
        if (isH2LexicalDialect(dialect)) {
            const auto token = firstToken(begin);
            return token != parsed.tokens.end() && token->begin < end;
        }
        auto part = lex(source.substr(begin, end - begin), dialect);
        return std::any_of(part.tokens.begin(), part.tokens.end(),
                           [](auto token) { return token.kind != TokenKind::Comment; });
    };
    const auto append = [&](std::size_t end) {
        if (content(start, end)) {
            if (result.size() >= limits.statements)
                throw std::runtime_error("每次最多运行 " + std::to_string(limits.statements) + " 条 SQL");
            const auto statement = source.substr(start, end - start);
            const bool compound = controlBatch() || isCompoundDefinition(statement, dialect) ||
                (plsqlUseSlash && isCompoundDefinition(statement, Dialect::Oracle));
            const auto h2BracketIdentifiers = isH2LexicalDialect(dialect) && firstToken(start)->h2BracketIdentifiers;
            result.push_back({start, end, compound, h2BracketIdentifiers});
        }
        triggerDepth = 0;
        triggerBody = false;
        sqliteTrigger = false;
    };
    for(std::size_t i=0;i<source.size();){
        bool atLine=leading;if(source[i]=='\n')leading=true;else if(!std::isspace(static_cast<unsigned char>(source[i])))leading=false;
        while(index<parsed.tokens.size() && parsed.tokens[index].end<=i)++index;
        if(index<parsed.tokens.size() && parsed.tokens[index].begin==i){auto token=parsed.tokens[index];if(token.kind==TokenKind::Comment || token.kind==TokenKind::String || token.kind==TokenKind::Identifier){if(token.kind!=TokenKind::Comment)firebirdAtStatementStart=false;i=token.end;continue;}}
        if (firebirdAtStatementStart && index + 1 < parsed.tokens.size() && parsed.tokens[index].begin == i) {
            const auto &set = parsed.tokens[index];
            const auto &term = parsed.tokens[index + 1];
            if (set.kind == TokenKind::Word && term.kind == TokenKind::Word &&
                upper(source.substr(set.begin, set.end - set.begin)) == "SET" &&
                upper(source.substr(term.begin, term.end - term.begin)) == "TERM") {
                const auto directive = detail::readFirebirdTerminator(source, term.end, delimiter);
                if (directive.error == detail::FirebirdTerminatorError::MissingCurrent)
                    throw std::runtime_error("SET TERM 缺少当前结束符");
                if (directive.error == detail::FirebirdTerminatorError::InvalidNext)
                    throw std::runtime_error("Firebird SET TERM 结束符无效");
                i = directive.end;
                start = i;
                delimiter = std::string(directive.next);
                continue;
            }
        }
        if (firebirdAtStatementStart && index < parsed.tokens.size() && parsed.tokens[index].begin == i) {
            firebirdModule = firebirdModulePrefix([&](std::size_t count) {
                auto next = index;
                while (next < parsed.tokens.size()) {
                    const auto &token = parsed.tokens[next++];
                    if (token.kind == TokenKind::Comment) continue;
                    if (!count--) return token.kind == TokenKind::Word
                        ? upper(source.substr(token.begin, token.end - token.begin)) : std::string{};
                }
                return std::string{};
            });
        }
        if(atLine && (source[i]=='/' || source[i]=='D' || source[i]=='d' || source[i]=='G' || source[i]=='g' || source[i]=='!')){auto lineEnd=source.find('\n',i);if(lineEnd==std::string_view::npos)lineEnd=source.size();auto line=source.substr(i,lineEnd-i);auto word=upper(line);
            if((dialect==Dialect::MySQL || dialect==Dialect::SparkSql) && !line.empty() && line[0]=='!') {
                std::istringstream command(word);std::string operation,key,value,trailing;
                if((command>>operation>>key>>value) && !(command>>trailing) && operation=="!SET" && key=="PLSQLUSESLASH" && (value=="TRUE" || value=="FALSE")) {
                    if(content(start,i))throw std::runtime_error("plsqlUseSlash 前的 SQL 缺少结束符");
                    plsqlUseSlash=value=="TRUE";start=lineEnd;i=lineEnd;continue;
                }
            }
            if(dialect==Dialect::MySQL && word.rfind("DELIMITER",0)==0 && line.size()>9 && std::isspace(static_cast<unsigned char>(line[9]))){if(content(start,i))throw std::runtime_error("DELIMITER 前的 SQL 缺少结束符");auto value=line.substr(10);while(!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))value.remove_prefix(1);while(!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))value.remove_suffix(1);if(value.empty() || value.size()>16 || value.find_first_of(" \t\r\n'\"`")!=std::string_view::npos)throw std::runtime_error("DELIMITER 结束符无效");delimiter=std::string(value);start=lineEnd;i=lineEnd;continue;}
            const bool packageSlash = dialect == Dialect::PostgreSQL && !line.empty() && line[0] == '/' &&
                ((postgresPackageEnded && !content(start, i)) ||
                 isPackageDefinition(source.substr(start, i - start), Dialect::Oracle));
            bool slash=(plsqlUseSlash || dialect==Dialect::Oracle || (exasol && (exasolFunction || (exasolEnded && !content(start,i)))) || packageSlash) && !line.empty() && line[0]=='/' && white(line.substr(1));bool go=dialect==Dialect::SQLServer && word.size()>=2 && word.substr(0,2)=="GO" && white(line.substr(2));if(slash || go){
                append(i);
                start=lineEnd;
                i=lineEnd;
                postgresPackageEnded = false;
                postgresPackageNeedsSlash = false;
                if (exasol) {
                    exasolFunction=exasolBodyStarted=exasolEnded=false;
                    sparkDepth=0;
                    sparkCommandStart=true;
                    sparkEndSuffix=false;
                    sparkPrevious.clear();
                }
                continue;
            }
        }
        auto part=source.substr(start,i-start+1);
        if(dialect==Dialect::SQLite && !sqliteTrigger && index<parsed.tokens.size() && parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word){auto token=parsed.tokens[index];if(upper(source.substr(token.begin,token.end-token.begin))=="TRIGGER")sqliteTrigger=isCompoundDefinition(source.substr(start,token.end-start),dialect);}
        if(sqliteTrigger && index<parsed.tokens.size() && parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word){auto token=parsed.tokens[index];auto word=upper(source.substr(token.begin,token.end-token.begin));if(word=="BEGIN"){++triggerDepth;triggerBody=true;}else if(word=="CASE" && triggerBody)++triggerDepth;else if(word=="END" && triggerBody && triggerDepth>0)--triggerDepth;}
        if (dialect == Dialect::PostgreSQL && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == TokenKind::Word) {
            const auto token = parsed.tokens[index];
            const auto word = upper(source.substr(token.begin, token.end - token.begin));
            if (postgresAtomicDepth) {
                if (word == "CASE") ++postgresAtomicDepth;
                else if (word == "END") --postgresAtomicDepth;
            } else if (word == "BEGIN" && postgresAtomicStart(source, parsed.tokens, start, index)) {
                postgresAtomicDepth = 1;
            }
        }
        if (dialect==Dialect::HsqlDb && index<parsed.tokens.size() &&
            parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word) {
            const auto word=sparkWord(index);
            if (hsqlEndCase) {
                hsqlEndCase=false;
            } else if (hsqlCompoundDepth) {
                if (word=="BEGIN" || word=="CASE") {
                    ++hsqlCompoundDepth;
                } else if (word=="END") {
                    const auto next=sparkWord(index+1);
                    if (next!="IF" && next!="LOOP" && next!="WHILE" && next!="FOR" && next!="REPEAT") {
                        --hsqlCompoundDepth;
                        hsqlEndCase=next=="CASE";
                    }
                }
            } else if (word=="BEGIN" && isCompoundDefinition(source.substr(start,i-start),dialect)) {
                hsqlCompoundDepth=1;
            }
        }
        if (teradataActionGroup && index<parsed.tokens.size() && parsed.tokens[index].begin==i &&
            parsed.tokens[index].kind==TokenKind::Symbol) {
            if (source[i]=='(') ++actionParentheses;
            else if (source[i]==')' && actionParentheses) --actionParentheses;
        }
        if ((dialect==Dialect::SparkSql || teradata || exasol) && index<parsed.tokens.size() &&
            parsed.tokens[index].begin==i && parsed.tokens[index].kind==TokenKind::Word) {
            const auto word=sparkWord(index);
            if (exasol && !exasolFunction && word=="FUNCTION") {
                const auto beginning=prefix(source.substr(start,parsed.tokens[index].end-start),dialect);
                exasolFunction=!beginning.empty() && beginning.front()=="CREATE" && (beginning.size()==2 ||
                    (beginning.size()==4 && beginning[1]=="OR" && beginning[2]=="REPLACE"));
            }
            if (!exasol && !sparkDepth && word=="PROCEDURE") {
                const auto beginning=prefix(source.substr(start,parsed.tokens[index].end-start),dialect);
                sparkProcedure=teradata ? beginning.size()==2 && (beginning.front()=="CREATE" || beginning.front()=="REPLACE") :
                    beginning.size()>=2 && beginning.front()=="CREATE" &&
                    (beginning[1]=="PROCEDURE" || (beginning.size()==4 && beginning[1]=="OR" && beginning[2]=="REPLACE"));
            }
            if (teradata && (word=="TRIGGER" || word=="MACRO") && !teradataActionGroup) {
                const auto beginning=prefix(source.substr(start,parsed.tokens[index].end-start),dialect);
                teradataActionGroup=beginning.size()==2 && (beginning.front()=="CREATE" || beginning.front()=="REPLACE");
            }
            if (word=="BEGIN" && (sparkDepth || (sparkProcedure && (teradata || sparkPrevious=="AS")) ||
                (teradataActionGroup && sparkWord(index+1)=="ATOMIC") ||
                (exasolFunction && !exasolBodyStarted) ||
                (!teradata && !exasol && sparkPrevious.empty() && sparkWord(index+1)!="TRANSACTION" && sparkWord(index+1)!="WORK"))) {
                ++sparkDepth;
                if (exasolFunction) exasolBodyStarted=true;
                sparkCommandStart=true;
            } else if (sparkEndSuffix) {
                sparkEndSuffix=false;
            } else if (sparkDepth && word=="END") {
                --sparkDepth;
                const auto next=sparkWord(index+1);
                sparkEndSuffix=next=="CASE" || next=="IF" || next=="LOOP" || next=="WHILE" ||
                    next=="REPEAT" || next=="FOR";
            } else if (sparkDepth) {
                if (word=="CASE" || (sparkCommandStart &&
                    (word=="IF" || word=="LOOP" || word=="WHILE" || word=="REPEAT" || word=="FOR")))
                    ++sparkDepth;
                sparkCommandStart=word=="THEN" || word=="ELSE" || word=="DO" || word=="ATOMIC";
            }
            sparkPrevious=word;
        }
        if (firebirdModule && delimiter == ";" && index < parsed.tokens.size() &&
            parsed.tokens[index].begin == i && parsed.tokens[index].kind == TokenKind::Word) {
            const auto &token = parsed.tokens[index];
            const auto word = upper(source.substr(token.begin, token.end - token.begin));
            if (!firebirdModuleBody && word == "AS") firebirdModuleBody = true;
            if (firebirdModuleBody && !firebirdModuleEnded) {
                if (!firebirdBlocks && word == "DECLARE" && index + 1 < parsed.tokens.size() &&
                    parsed.tokens[index + 1].kind == TokenKind::Word) {
                    const auto next = parsed.tokens[index + 1];
                    const auto kind = upper(source.substr(next.begin, next.end - next.begin));
                    firebirdLocalRoutine = kind == "PROCEDURE" || kind == "FUNCTION";
                }
                if (word == "BEGIN" || (firebirdBlocks && word == "CASE")) ++firebirdBlocks;
                if (word == "END" && firebirdBlocks && --firebirdBlocks == 0 && !firebirdLocalRoutine)
                    firebirdModuleEnded = true;
            }
        }
        if(source.substr(i,delimiter.size())==delimiter){
            if (dialect==Dialect::Vertica && index<parsed.tokens.size() &&
                parsed.tokens[index].begin==i && verticaFunctionReturnEnd(source,parsed.tokens,start,index)) {
                i+=delimiter.size();
                continue;
            }
            if (postgresAtomicDepth || hsqlCompoundDepth) { i += delimiter.size(); continue; }
            if (actionParentheses || (exasolFunction && !exasolBodyStarted)) { i+=delimiter.size(); continue; }
            if (sparkDepth) {
                sparkCommandStart=true;
                sparkEndSuffix=false;
                i+=delimiter.size();
                continue;
            }
            if (controlBatch()) { i += delimiter.size(); continue; }
            if (firebirdModuleBody && !firebirdModuleEnded) {
                if (!firebirdBlocks) firebirdLocalRoutine = false;
                ++i;
                continue;
            }
            if (postgresPackageNeedsSlash) { i += delimiter.size(); continue; }
            bool compound=isCompoundDefinition(part,dialect) || (plsqlUseSlash && isCompoundDefinition(part,Dialect::Oracle));
            if (dialect == Dialect::PostgreSQL && compound && isPackageDefinition(part, Dialect::Oracle)) {
                if (const auto end = compiler::highGoPackageDefinitionEnd(source.substr(start)); end && *end > i - start) {
                    append(start + *end);
                    i = start = start + *end;
                    postgresPackageEnded = true;
                    continue;
                }
                postgresPackageNeedsSlash = true;
                i += delimiter.size();
                continue;
            }
            if((plsqlUseSlash || dialect==Dialect::Oracle || dialect==Dialect::SQLServer) && compound){i+=delimiter.size();continue;}
            if(sqliteTrigger && triggerDepth>0){i+=delimiter.size();continue;}
            if(dialect==Dialect::MySQL && delimiter==";" && compound){auto prefixWords=lex(part,dialect).tokens;bool begin=false;for(auto token:prefixWords)if(token.kind==TokenKind::Word && upper(part.substr(token.begin,token.end-token.begin))=="BEGIN")begin=true;if(begin)throw std::runtime_error("MySQL 复合定义请使用 DELIMITER，例如 DELIMITER $$ … END$$ 再恢复 DELIMITER ;");}
            append(i);i+=delimiter.size();start=i;firebirdAtStatementStart=dialect==Dialect::Firebird;
            postgresPackageEnded = false;
            firebirdModule=firebirdModuleBody=firebirdModuleEnded=firebirdLocalRoutine=false;
            firebirdBlocks=0;
            sparkPrevious.clear();
            exasolEnded=exasolFunction;
            sparkProcedure=sparkEndSuffix=teradataActionGroup=exasolFunction=exasolBodyStarted=false;
            actionParentheses=0;
            sparkCommandStart=true;
            continue;
        }
        if (firebirdAtStatementStart && !std::isspace(static_cast<unsigned char>(source[i])))
            firebirdAtStatementStart = false;
        ++i;
    }
    if (sparkDepth) throw std::runtime_error(teradata ? "Teradata 存储过程缺少对应的 END" : "Databricks / Spark SQL 脚本缺少对应的 END");
    if (hsqlCompoundDepth) throw std::runtime_error("HyperSQL 复合 SQL 缺少对应的 END");
    if (actionParentheses) throw std::runtime_error("Teradata 触发器动作的括号未闭合");
    append(source.size());if(result.empty())throw std::runtime_error("请先输入 SQL");return result;
}
}
