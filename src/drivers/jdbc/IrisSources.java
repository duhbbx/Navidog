package app.navidog.jdbc;

import java.lang.reflect.*;
import java.sql.*;

/** Edits only the selected member's implementation through the vendor native API.
 * Its signature, class attributes, SQL projection and privileges remain server owned. */
final class IrisSources {
    record Result(String body,String language,boolean readOnly,boolean applied,boolean restored,String error,String warning) {}
    private final Object iris;
    private final Class<?> irisType,objectType;
    private IrisSources(Connection connection) throws Exception {
        ClassLoader loader=connection.getClass().getClassLoader();
        irisType=Class.forName("com.intersystems.jdbc.IRIS",true,loader);
        objectType=Class.forName("com.intersystems.jdbc.IRISObject",true,loader);
        Class<?> connectionType=Class.forName("com.intersystems.jdbc.IRISConnection",true,loader);
        if(!connectionType.isInstance(connection))throw new SQLException("IRIS 源码操作需要官方 IRIS JDBC 连接");
        iris=irisType.getMethod("createIRIS",connectionType).invoke(null,connection);
    }
    private static Object call(Method method,Object target,Object... args) throws Exception {
        try{return method.invoke(target,args);}
        catch(InvocationTargetException failure){
            Throwable cause=failure.getCause();if(cause instanceof Exception ex)throw ex;throw failure;
        }
    }
    private Object classCall(String operation,String type,String method,Object... args) throws Exception {
        return call(irisType.getMethod(operation,String.class,String.class,Object[].class),iris,type,method,args);
    }
    private Object invoke(Object target,String operation,String method,Object... args) throws Exception {
        return call(objectType.getMethod(operation,String.class,Object[].class),target,method,args);
    }
    private Object get(Object target,String property) throws Exception {
        return call(objectType.getMethod("get",String.class),target,property);
    }
    private void close(Object target){if(target!=null)try{objectType.getMethod("close").invoke(target);}catch(Exception ignored){}}
    private static String text(Object value){return value==null?"":value.toString();}
    private static String message(Exception error){String text=error.getMessage()==null?error.getClass().getSimpleName():error.getMessage();return text.length()>32768?text.substring(0,32768)+"…":text;}
    private String body(Object member,boolean trigger,boolean query) throws Exception {
        if(query){String source=text(get(member,"SqlQuery"));bounded(source);return source;}
        if(trigger){String text=text(get(member,"Code")).replace("\r\n","\n").replace('\r','\n');bounded(text);return text;}
        Object stream=get(member,"Implementation");if(stream==null)return "";
        try {
            long size=((Number)get(stream,"Size")).longValue();
            if(size>524288)throw new SQLException("IRIS 方法体超过完整读取上限 1 MB");
            invoke(stream,"invokeVoid","Rewind");
            StringBuilder body=new StringBuilder();
            while(!Boolean.TRUE.equals(get(stream,"AtEnd"))) {
                String part=text(invoke(stream,"invokeString","Read",16384));
                if(part.isEmpty())break;body.append(part);if(body.length()>524288)throw new SQLException("IRIS 方法体超过完整读取上限 1 MB");
            }
            return body.toString();
        } finally{close(stream);}
    }
    private static void bounded(String source) throws SQLException {
        if(source.length()>524288 || source.indexOf(0)>=0)throw new SQLException("IRIS 方法体无效或超过完整读取上限 1 MB");
    }
    private void write(Object member,boolean trigger,boolean query,String body) throws Exception {
        if(query)call(objectType.getMethod("set",String.class,Object.class),member,"SqlQuery",body);
        else if(trigger)call(objectType.getMethod("set",String.class,Object.class),member,"Code",body.replace("\r\n","\n").replace('\r','\n').replace("\n","\r\n"));
        else {
            Object stream=get(member,"Implementation");
            if(stream==null)throw new SQLException("此方法没有可编辑的源码流");
            try {invoke(stream,"invokeStatusCode","Clear");invoke(stream,"invokeStatusCode","Write",body);}
            finally{close(stream);}
        }
        invoke(member,"invokeStatusCode","%Save");
    }
    private Result exportDdl(String schema,String table) throws Exception {
        if ((schema.indexOf('*')>=0 && !schema.equals("*")) || (table.indexOf('*')>=0 && !table.equals("*")))
            throw new SQLException("IRIS 结构导出需要明确的 SQL 名称");
        String path=text(classCall("classMethodString","%Library.File","TempFilename","sql"));
        if(path.isEmpty())throw new SQLException("IRIS 无法创建临时结构导出文件");
        Object stream=null;
        try {
            var reference=Class.forName("com.intersystems.jdbc.IRISReference",true,irisType.getClassLoader())
                .getConstructor(Object.class).newInstance(path);
            classCall("classMethodStatusCode","%SYSTEM.SQL.Schema","ExportDDL",schema,table,reference,
                "{\"Definitions\":1,\"Users\":0,\"Roles\":0,\"Privileges\":0,\"SQLSystemPrivileges\":0,\"ForeignTables\":0,\"ForeignServers\":0}");
            stream=classCall("classMethodObject","%Stream.FileCharacter","%New");
            invoke(stream,"invokeStatusCode","LinkToFile",path);
            var output=new StringBuilder();
            long size=Long.parseLong(text(get(stream,"Size")));
            if(size>524288)throw new SQLException("IRIS 结构超过一次完整导出上限，请缩小范围");
            while(!Boolean.TRUE.equals(get(stream,"AtEnd"))) {
                String part=text(invoke(stream,"invokeString","Read",16384));
                if(part.isEmpty())break;
                output.append(part);
                if(output.length()>524288)throw new SQLException("IRIS 结构超过一次完整导出上限，请缩小范围");
            }
            if(size>0 && output.isEmpty())throw new SQLException("IRIS 未返回完整结构导出内容");
            return new Result(output.toString(),"SQL",true,false,false,"","");
        } finally {
            close(stream);
            if (!Boolean.TRUE.equals(classCall("classMethodBoolean","%Library.File","Delete",path)))
                throw new SQLException("IRIS 未能清理临时结构导出文件");
        }
    }
    static Result execute(Connection connection,int action,String className,String memberName,String expected,String input) throws Exception {
        if(action<0 || action>10 || className.isEmpty() || memberName.isEmpty() || className.length()>1024 || memberName.length()>1024 ||
            className.indexOf(0)>=0 || memberName.indexOf(0)>=0)throw new SQLException("IRIS 源码对象标识无效");
        bounded(expected);bounded(input);
        IrisSources api=new IrisSources(connection);
        if(action==9) return api.exportDdl(className,memberName);
        if(action==10) {
            api.classCall("classMethodStatusCode","%SYSTEM.OBJ","ValidateIndices",className,"",0,1,0,0);
            return new Result("","",true,true,false,"","");
        }
        Object member=null,definition=null;
        boolean trigger=action>=3 && action<6,query=action>=6,read=action%3==0,save=action%3==1;
        try {
            member=api.classCall("classMethodObject",query?"%Dictionary.QueryDefinition":trigger?"%Dictionary.TriggerDefinition":"%Dictionary.MethodDefinition","%OpenId",className+"||"+memberName);
            if(member==null)throw new SQLException("IRIS 对象没有可读取的类源码；部署类请使用原项目发布流程");
            definition=api.classCall("classMethodObject","%Dictionary.ClassDefinition","%OpenId",className);
            if(definition==null)throw new SQLException("IRIS 类源码不可用");
            String language=query?"SQL":text(api.get(member,"Language"));
            boolean readOnly=Boolean.TRUE.equals(api.get(definition,"Deployed")) || (query?
                !java.util.Set.of("%Library.SQLQuery","%SQLQuery").contains(text(api.get(member,"Type"))):
                !"code".equals(text(api.get(member,"CodeMode"))) || (!trigger && Boolean.TRUE.equals(api.get(member,"Abstract"))));
            String prior=api.body(member,trigger,query);
            if(read)return new Result(prior,language,readOnly,false,false,"","");
            if(readOnly)throw new SQLException("此成员不是可编辑的源码实现，请使用所属类的发布流程");
            if(!prior.equals(expected))throw new SQLException("IRIS 源码已被其他会话修改，请重新读取后核对");
            boolean written=false;
            try {
                if(save){written=true;api.write(member,trigger,query,input);}
                api.classCall("classMethodStatusCode","%SYSTEM.OBJ","Compile",className,"ck");
                return new Result(save?input:prior,language,false,true,false,"","");
            } catch(Exception failure) {
                String warning="";boolean restored=false;
                if(written) {
                    try {api.write(member,trigger,query,prior);api.classCall("classMethodStatusCode","%SYSTEM.OBJ","Compile",className,"ck");restored=true;}
                    catch(Exception restore){warning="恢复 IRIS 类源码或编译失败："+message(restore);}
                }
                return new Result(prior,language,false,false,restored,message(failure),warning);
            }
        } finally{api.close(member);api.close(definition);}
    }
}
