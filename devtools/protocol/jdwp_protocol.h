#pragma once
#include "jdwp.h"
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <string_view>
#include <type_traits>
#include <variant>

namespace winand::devtools::jdwp {
using Byte = uint8_t;
using Int = int32_t;
using Long = int64_t;
using Text = std::string;
template<class T> using List = std::vector<T>;
enum class IdKind { Field, Method, Object, Type, Frame, Thread, Group, Loader, ClassObject, Array, String, Module };
template<IdKind K> struct Id { uint64_t value = 0; };
using FieldId = Id<IdKind::Field>; using MethodId = Id<IdKind::Method>; using ObjectId = Id<IdKind::Object>;
using TypeId = Id<IdKind::Type>; using FrameId = Id<IdKind::Frame>; using ThreadId = Id<IdKind::Thread>;
using GroupId = Id<IdKind::Group>; using LoaderId = Id<IdKind::Loader>; using ClassObjectId = Id<IdKind::ClassObject>;
using ArrayId = Id<IdKind::Array>; using StringId = Id<IdKind::String>; using ModuleId = Id<IdKind::Module>;
struct Sizes { unsigned field, method, object, type, frame; unsigned width(IdKind k) const {
    switch(k) { case IdKind::Field: return field; case IdKind::Method: return method; case IdKind::Type: return type; case IdKind::Frame: return frame; default: return object; }
} };
struct Location { Byte typeTag{}; TypeId type{}; MethodId method{}; Long index{}; template<class W> void wire(W& w) { w(typeTag,type,method,index); } };
struct TaggedObject { Byte tag{}; ObjectId object{}; template<class W> void wire(W& w) { w(tag,object); } };
using Payload = std::variant<std::monostate,bool,int8_t,char16_t,int16_t,Int,Long,float,double,ObjectId>;
struct TaggedValue { Byte tag = 'V'; Payload value{}; };
struct UntaggedValue { TaggedValue value; };
struct ArrayRegion { Byte tag{}; List<TaggedValue> values; };
struct Empty { template<class W> void wire(W&) {} };
inline bool referenceTag(Byte t) { return t=='[' || t=='L' || t=='s' || t=='t' || t=='g' || t=='l' || t=='c'; }
struct Writer;
struct Reader;
struct Modifier;
struct Writer {
    Sizes sizes; std::string data;
    void integer(uint64_t v,unsigned n) { if(!n||n>8) throw std::runtime_error("Invalid JDWP integer size"); for(unsigned i=n;i;--i) data.push_back(static_cast<char>(v >> ((i-1)*8))); }
    template<class T> requires(std::is_integral_v<T> && !std::is_same_v<T,bool>) void one(T v) { integer(static_cast<uint64_t>(v),sizeof(T)); }
    void one(bool v) { integer(v,1); }
    void one(float v) { integer(std::bit_cast<uint32_t>(v),4); }
    void one(double v) { integer(std::bit_cast<uint64_t>(v),8); }
    template<IdKind K> void one(Id<K> v) { auto n=sizes.width(K); if(n<8 && (v.value>>(n*8))) throw std::runtime_error("JDWP ID overflow"); integer(v.value,n); }
    void count(size_t n) { if(n>1000000) throw std::runtime_error("JDWP sequence too long"); integer(n,4); }
    void one(Text& s) { count(s.size()); data+=s; }
    template<class T> void one(List<T>& xs) { count(xs.size()); for(auto& x:xs) one(x); }
    template<class T,size_t N> void one(std::array<T,N>& xs) { for(auto& x:xs) one(x); }
    template<class T> requires requires(T& v,Writer& w){ v.wire(w); } void one(T& v){v.wire(*this);}
    void value(TaggedValue& v) {
        switch(v.tag) {
        case 'V': if(!std::holds_alternative<std::monostate>(v.value)) throw std::runtime_error("Invalid void value"); break;
        case 'Z': one(std::get<bool>(v.value));break; case 'B': one(std::get<int8_t>(v.value));break;
        case 'C': one(std::get<char16_t>(v.value));break; case 'S': one(std::get<int16_t>(v.value));break;
        case 'I': one(std::get<Int>(v.value));break; case 'J': one(std::get<Long>(v.value));break;
        case 'F': one(std::get<float>(v.value));break; case 'D': one(std::get<double>(v.value));break;
        default: if(!referenceTag(v.tag)) throw std::runtime_error("Invalid JDWP tag"); one(std::get<ObjectId>(v.value));break;
        }
    }
    void one(TaggedValue& v) {one(v.tag);value(v);}
    void one(UntaggedValue& v) {value(v.value);}
    template<class... T> void operator()(T&... v) { (one(v),...); }
};
struct Reader {
    Sizes sizes; std::string_view data;
    uint64_t integer(unsigned n) { if(!n||n>8||data.size()<n) throw std::runtime_error("Truncated JDWP reply"); uint64_t v=0; for(unsigned char b:data.substr(0,n)) v=(v<<8)|b;data.remove_prefix(n);return v; }
    template<class T> requires(std::is_integral_v<T> && !std::is_same_v<T,bool>) void one(T& v) { v=static_cast<T>(integer(sizeof(T))); }
    void one(bool& v) { auto b=integer(1);if(b>1)throw std::runtime_error("Invalid JDWP boolean");v=b!=0; }
    void one(float& v) { v=std::bit_cast<float>(static_cast<uint32_t>(integer(4))); }
    void one(double& v) { v=std::bit_cast<double>(integer(8)); }
    template<IdKind K> void one(Id<K>& v) { v.value=integer(sizes.width(K)); }
    size_t count() {auto n=integer(4);if(n>1000000)throw std::runtime_error("JDWP sequence too long");return static_cast<size_t>(n);}
    void one(Text& s) {auto n=count();if(n>data.size())throw std::runtime_error("Truncated JDWP string");s.assign(data.substr(0,n));data.remove_prefix(n);}
    template<class T> void one(List<T>& xs) {auto n=count();if(n>data.size())throw std::runtime_error("Invalid JDWP sequence length");xs.resize(n);for(auto& x:xs)one(x);}
    template<class T,size_t N> void one(std::array<T,N>& xs) {for(auto& x:xs)one(x);}
    template<class T> requires requires(T& v,Reader& r){v.wire(r);} void one(T& v){v.wire(*this);}
    template<class T> void payload(TaggedValue& v){T x{};one(x);v.value=x;}
    void value(TaggedValue& v) {
        switch(v.tag) {
        case 'V': v.value=std::monostate{};break; case 'Z':payload<bool>(v);break;case 'B':payload<int8_t>(v);break;
        case 'C':payload<char16_t>(v);break;case 'S':payload<int16_t>(v);break;case 'I':payload<Int>(v);break;case 'J':payload<Long>(v);break;
        case 'F':payload<float>(v);break;case 'D':payload<double>(v);break;
        default:if(!referenceTag(v.tag))throw std::runtime_error("Invalid JDWP tag");payload<ObjectId>(v);break;
        }
    }
    void one(TaggedValue& v) {one(v.tag);value(v);}
    void one(ArrayRegion& a) {one(a.tag);auto n=count();if(n>data.size())throw std::runtime_error("Invalid JDWP array count");a.values.resize(n);for(auto& v:a.values){v.tag=a.tag;if(referenceTag(a.tag))one(v.tag);value(v);}}
    template<class... T> void operator()(T&... v) {(one(v),...);}
};
struct ClassStatus { Byte tag{}; TypeId type{}; Int status{}; template<class W> void wire(W& w) { w(tag,type,status); } };
struct ClassInfo { Byte tag{}; TypeId type{}; Text signature{}; Int status{}; template<class W> void wire(W& w) { w(tag,type,signature,status); } };
struct GenericClassInfo { Byte tag{}; TypeId type{}; Text signature{}; Text genericSignature{}; Int status{}; template<class W> void wire(W& w) { w(tag,type,signature,genericSignature,status); } };
struct TypeInfo { Byte tag{}; TypeId type{}; template<class W> void wire(W& w) { w(tag,type); } };
struct FieldInfo { FieldId field{}; Text name{}; Text signature{}; Int modifiers{}; template<class W> void wire(W& w) { w(field,name,signature,modifiers); } };
struct GenericFieldInfo { FieldId field{}; Text name{}; Text signature{}; Text genericSignature{}; Int modifiers{}; template<class W> void wire(W& w) { w(field,name,signature,genericSignature,modifiers); } };
struct MethodInfo { MethodId method{}; Text name{}; Text signature{}; Int modifiers{}; template<class W> void wire(W& w) { w(method,name,signature,modifiers); } };
struct GenericMethodInfo { MethodId method{}; Text name{}; Text signature{}; Text genericSignature{}; Int modifiers{}; template<class W> void wire(W& w) { w(method,name,signature,genericSignature,modifiers); } };
struct DisposeInfo { ObjectId object{}; Int references{}; template<class W> void wire(W& w) { w(object,references); } };
struct ClassDefinition { TypeId type{}; List<Byte> bytes{}; template<class W> void wire(W& w) { w(type,bytes); } };
struct FieldAssignment { FieldId field{}; UntaggedValue value{}; template<class W> void wire(W& w) { w(field,value); } };
struct LineInfo { Long index{}; Int line{}; template<class W> void wire(W& w) { w(index,line); } };
struct VariableInfo { Long index{}; Text name{}; Text signature{}; Int length{}; Int slot{}; template<class W> void wire(W& w) { w(index,name,signature,length,slot); } };
struct GenericVariableInfo { Long index{}; Text name{}; Text signature{}; Text genericSignature{}; Int length{}; Int slot{}; template<class W> void wire(W& w) { w(index,name,signature,genericSignature,length,slot); } };
struct FrameInfo { FrameId frame{}; Location location{}; template<class W> void wire(W& w) { w(frame,location); } };
struct MonitorDepth { TaggedObject monitor{}; Int depth{}; template<class W> void wire(W& w) { w(monitor,depth); } };
struct SlotRequest { Int slot{}; Byte signatureTag{}; template<class W> void wire(W& w) { w(slot,signatureTag); } };
struct SlotAssignment { Int slot{}; TaggedValue value{}; template<class W> void wire(W& w) { w(slot,value); } };
struct ModCount { Int count{}; template<class W> void wire(W& w) { w(count); } };
struct ModConditional { Int expression{}; template<class W> void wire(W& w) { w(expression); } };
struct ModThread { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct ModClass { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct ModMatch { Text pattern{}; template<class W> void wire(W& w) { w(pattern); } };
struct ModExclude { Text pattern{}; template<class W> void wire(W& w) { w(pattern); } };
struct ModLocation { Location location{}; template<class W> void wire(W& w) { w(location); } };
struct ModException { TypeId type{}; bool caught{}; bool uncaught{}; template<class W> void wire(W& w) { w(type,caught,uncaught); } };
struct ModField { TypeId type{}; FieldId field{}; template<class W> void wire(W& w) { w(type,field); } };
struct ModStep { ThreadId thread{}; Int size{}; Int depth{}; template<class W> void wire(W& w) { w(thread,size,depth); } };
struct ModInstance { ObjectId object{}; template<class W> void wire(W& w) { w(object); } };
struct ModSource { Text pattern{}; template<class W> void wire(W& w) { w(pattern); } };
struct ModPlatform {  template<class W> void wire(W& w) { w(); } };
using ModifierData = std::variant<ModCount,ModConditional,ModThread,ModClass,ModMatch,ModExclude,ModLocation,ModException,ModField,ModStep,ModInstance,ModSource,ModPlatform>;
struct Modifier { ModifierData data; void wire(Writer& w) { Byte kind=static_cast<Byte>(data.index()+1);w(kind);std::visit([&](auto& x){w(x);},data); } };
namespace VirtualMachine {
struct Version { static constexpr unsigned set=1, command=1;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { Text description{}; Int major{}; Int minor{}; Text vmVersion{}; Text vmName{}; template<class W> void wire(W& w) { w(description,major,minor,vmVersion,vmName); } };
};
struct ClassesBySignature { static constexpr unsigned set=1, command=2;
struct Request { Text signature{}; template<class W> void wire(W& w) { w(signature); } };
struct Reply { List<ClassStatus> classes{}; template<class W> void wire(W& w) { w(classes); } };
};
struct AllClasses { static constexpr unsigned set=1, command=3;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { List<ClassInfo> classes{}; template<class W> void wire(W& w) { w(classes); } };
};
struct AllThreads { static constexpr unsigned set=1, command=4;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { List<ThreadId> threads{}; template<class W> void wire(W& w) { w(threads); } };
};
struct TopLevelThreadGroups { static constexpr unsigned set=1, command=5;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { List<GroupId> groups{}; template<class W> void wire(W& w) { w(groups); } };
};
struct Dispose { static constexpr unsigned set=1, command=6;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct IDSizes { static constexpr unsigned set=1, command=7;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { Int field{}; Int method{}; Int object{}; Int type{}; Int frame{}; template<class W> void wire(W& w) { w(field,method,object,type,frame); } };
};
struct Suspend { static constexpr unsigned set=1, command=8;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct Resume { static constexpr unsigned set=1, command=9;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct Exit { static constexpr unsigned set=1, command=10;
struct Request { Int exitCode{}; template<class W> void wire(W& w) { w(exitCode); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct CreateString { static constexpr unsigned set=1, command=11;
struct Request { Text text{}; template<class W> void wire(W& w) { w(text); } };
struct Reply { StringId string{}; template<class W> void wire(W& w) { w(string); } };
};
struct Capabilities { static constexpr unsigned set=1, command=12;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { std::array<bool,7> flags{}; template<class W> void wire(W& w) { w(flags); } };
};
struct ClassPaths { static constexpr unsigned set=1, command=13;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { Text baseDir{}; List<Text> classpaths{}; List<Text> bootclasspaths{}; template<class W> void wire(W& w) { w(baseDir,classpaths,bootclasspaths); } };
};
struct DisposeObjects { static constexpr unsigned set=1, command=14;
struct Request { List<DisposeInfo> objects{}; template<class W> void wire(W& w) { w(objects); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct HoldEvents { static constexpr unsigned set=1, command=15;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct ReleaseEvents { static constexpr unsigned set=1, command=16;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct CapabilitiesNew { static constexpr unsigned set=1, command=17;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { std::array<bool,32> flags{}; template<class W> void wire(W& w) { w(flags); } };
};
struct RedefineClasses { static constexpr unsigned set=1, command=18;
struct Request { List<ClassDefinition> classes{}; template<class W> void wire(W& w) { w(classes); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct SetDefaultStratum { static constexpr unsigned set=1, command=19;
struct Request { Text stratum{}; template<class W> void wire(W& w) { w(stratum); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct AllClassesWithGeneric { static constexpr unsigned set=1, command=20;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { List<GenericClassInfo> classes{}; template<class W> void wire(W& w) { w(classes); } };
};
struct InstanceCounts { static constexpr unsigned set=1, command=21;
struct Request { List<TypeId> types{}; template<class W> void wire(W& w) { w(types); } };
struct Reply { List<Long> counts{}; template<class W> void wire(W& w) { w(counts); } };
};
struct AllModules { static constexpr unsigned set=1, command=22;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply { List<ModuleId> modules{}; template<class W> void wire(W& w) { w(modules); } };
};
}
namespace ReferenceType {
struct Signature { static constexpr unsigned set=2, command=1;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Text signature{}; template<class W> void wire(W& w) { w(signature); } };
};
struct ClassLoader { static constexpr unsigned set=2, command=2;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { LoaderId loader{}; template<class W> void wire(W& w) { w(loader); } };
};
struct Modifiers { static constexpr unsigned set=2, command=3;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Int modifiers{}; template<class W> void wire(W& w) { w(modifiers); } };
};
struct Fields { static constexpr unsigned set=2, command=4;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { List<FieldInfo> fields{}; template<class W> void wire(W& w) { w(fields); } };
};
struct Methods { static constexpr unsigned set=2, command=5;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { List<MethodInfo> methods{}; template<class W> void wire(W& w) { w(methods); } };
};
struct GetValues { static constexpr unsigned set=2, command=6;
struct Request { TypeId type{}; List<FieldId> fields{}; template<class W> void wire(W& w) { w(type,fields); } };
struct Reply { List<TaggedValue> values{}; template<class W> void wire(W& w) { w(values); } };
};
struct SourceFile { static constexpr unsigned set=2, command=7;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Text source{}; template<class W> void wire(W& w) { w(source); } };
};
struct NestedTypes { static constexpr unsigned set=2, command=8;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { List<TypeInfo> types{}; template<class W> void wire(W& w) { w(types); } };
};
struct Status { static constexpr unsigned set=2, command=9;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Int status{}; template<class W> void wire(W& w) { w(status); } };
};
struct Interfaces { static constexpr unsigned set=2, command=10;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { List<TypeId> interfaces{}; template<class W> void wire(W& w) { w(interfaces); } };
};
struct ClassObject { static constexpr unsigned set=2, command=11;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { ClassObjectId object{}; template<class W> void wire(W& w) { w(object); } };
};
struct SourceDebugExtension { static constexpr unsigned set=2, command=12;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Text extension{}; template<class W> void wire(W& w) { w(extension); } };
};
struct SignatureWithGeneric { static constexpr unsigned set=2, command=13;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Text signature{}; Text genericSignature{}; template<class W> void wire(W& w) { w(signature,genericSignature); } };
};
struct FieldsWithGeneric { static constexpr unsigned set=2, command=14;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { List<GenericFieldInfo> fields{}; template<class W> void wire(W& w) { w(fields); } };
};
struct MethodsWithGeneric { static constexpr unsigned set=2, command=15;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { List<GenericMethodInfo> methods{}; template<class W> void wire(W& w) { w(methods); } };
};
struct Instances { static constexpr unsigned set=2, command=16;
struct Request { TypeId type{}; Int maxInstances{}; template<class W> void wire(W& w) { w(type,maxInstances); } };
struct Reply { List<TaggedObject> instances{}; template<class W> void wire(W& w) { w(instances); } };
};
struct ClassFileVersion { static constexpr unsigned set=2, command=17;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Int major{}; Int minor{}; template<class W> void wire(W& w) { w(major,minor); } };
};
struct ConstantPool { static constexpr unsigned set=2, command=18;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { Int count{}; List<Byte> bytes{}; template<class W> void wire(W& w) { w(count,bytes); } };
};
struct Module { static constexpr unsigned set=2, command=19;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { ModuleId module{}; template<class W> void wire(W& w) { w(module); } };
};
}
namespace ClassType {
struct Superclass { static constexpr unsigned set=3, command=1;
struct Request { TypeId type{}; template<class W> void wire(W& w) { w(type); } };
struct Reply { TypeId super{}; template<class W> void wire(W& w) { w(super); } };
};
struct SetValues { static constexpr unsigned set=3, command=2;
struct Request { TypeId type{}; List<FieldAssignment> fields{}; template<class W> void wire(W& w) { w(type,fields); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct InvokeMethod { static constexpr unsigned set=3, command=3;
struct Request { TypeId type{}; ThreadId thread{}; MethodId method{}; List<TaggedValue> arguments{}; Int options{}; template<class W> void wire(W& w) { w(type,thread,method,arguments,options); } };
struct Reply { TaggedValue result{}; TaggedObject exception{}; template<class W> void wire(W& w) { w(result,exception); } };
};
struct NewInstance { static constexpr unsigned set=3, command=4;
struct Request { TypeId type{}; ThreadId thread{}; MethodId method{}; List<TaggedValue> arguments{}; Int options{}; template<class W> void wire(W& w) { w(type,thread,method,arguments,options); } };
struct Reply { TaggedObject object{}; TaggedObject exception{}; template<class W> void wire(W& w) { w(object,exception); } };
};
}
namespace ArrayType {
struct NewInstance { static constexpr unsigned set=4, command=1;
struct Request { TypeId type{}; Int length{}; template<class W> void wire(W& w) { w(type,length); } };
struct Reply { TaggedObject array{}; template<class W> void wire(W& w) { w(array); } };
};
}
namespace InterfaceType {
struct InvokeMethod { static constexpr unsigned set=5, command=1;
struct Request { TypeId type{}; ThreadId thread{}; MethodId method{}; List<TaggedValue> arguments{}; Int options{}; template<class W> void wire(W& w) { w(type,thread,method,arguments,options); } };
struct Reply { TaggedValue result{}; TaggedObject exception{}; template<class W> void wire(W& w) { w(result,exception); } };
};
}
namespace Method {
struct LineTable { static constexpr unsigned set=6, command=1;
struct Request { TypeId type{}; MethodId method{}; template<class W> void wire(W& w) { w(type,method); } };
struct Reply { Long start{}; Long end{}; List<LineInfo> lines{}; template<class W> void wire(W& w) { w(start,end,lines); } };
};
struct VariableTable { static constexpr unsigned set=6, command=2;
struct Request { TypeId type{}; MethodId method{}; template<class W> void wire(W& w) { w(type,method); } };
struct Reply { Int argumentCount{}; List<VariableInfo> variables{}; template<class W> void wire(W& w) { w(argumentCount,variables); } };
};
struct Bytecodes { static constexpr unsigned set=6, command=3;
struct Request { TypeId type{}; MethodId method{}; template<class W> void wire(W& w) { w(type,method); } };
struct Reply { List<Byte> bytes{}; template<class W> void wire(W& w) { w(bytes); } };
};
struct IsObsolete { static constexpr unsigned set=6, command=4;
struct Request { TypeId type{}; MethodId method{}; template<class W> void wire(W& w) { w(type,method); } };
struct Reply { bool obsolete{}; template<class W> void wire(W& w) { w(obsolete); } };
};
struct VariableTableWithGeneric { static constexpr unsigned set=6, command=5;
struct Request { TypeId type{}; MethodId method{}; template<class W> void wire(W& w) { w(type,method); } };
struct Reply { Int argumentCount{}; List<GenericVariableInfo> variables{}; template<class W> void wire(W& w) { w(argumentCount,variables); } };
};
}
namespace ObjectReference {
struct ReferenceType { static constexpr unsigned set=9, command=1;
struct Request { ObjectId object{}; template<class W> void wire(W& w) { w(object); } };
struct Reply { Byte tag{}; TypeId type{}; template<class W> void wire(W& w) { w(tag,type); } };
};
struct GetValues { static constexpr unsigned set=9, command=2;
struct Request { ObjectId object{}; List<FieldId> fields{}; template<class W> void wire(W& w) { w(object,fields); } };
struct Reply { List<TaggedValue> values{}; template<class W> void wire(W& w) { w(values); } };
};
struct SetValues { static constexpr unsigned set=9, command=3;
struct Request { ObjectId object{}; List<FieldAssignment> fields{}; template<class W> void wire(W& w) { w(object,fields); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct MonitorInfo { static constexpr unsigned set=9, command=5;
struct Request { ObjectId object{}; template<class W> void wire(W& w) { w(object); } };
struct Reply { ThreadId owner{}; Int entryCount{}; List<ThreadId> waiters{}; template<class W> void wire(W& w) { w(owner,entryCount,waiters); } };
};
struct InvokeMethod { static constexpr unsigned set=9, command=6;
struct Request { ObjectId object{}; ThreadId thread{}; TypeId type{}; MethodId method{}; List<TaggedValue> arguments{}; Int options{}; template<class W> void wire(W& w) { w(object,thread,type,method,arguments,options); } };
struct Reply { TaggedValue result{}; TaggedObject exception{}; template<class W> void wire(W& w) { w(result,exception); } };
};
struct DisableCollection { static constexpr unsigned set=9, command=7;
struct Request { ObjectId object{}; template<class W> void wire(W& w) { w(object); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct EnableCollection { static constexpr unsigned set=9, command=8;
struct Request { ObjectId object{}; template<class W> void wire(W& w) { w(object); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct IsCollected { static constexpr unsigned set=9, command=9;
struct Request { ObjectId object{}; template<class W> void wire(W& w) { w(object); } };
struct Reply { bool collected{}; template<class W> void wire(W& w) { w(collected); } };
};
struct ReferringObjects { static constexpr unsigned set=9, command=10;
struct Request { ObjectId object{}; Int maximum{}; template<class W> void wire(W& w) { w(object,maximum); } };
struct Reply { List<TaggedObject> objects{}; template<class W> void wire(W& w) { w(objects); } };
};
}
namespace StringReference {
struct Value { static constexpr unsigned set=10, command=1;
struct Request { StringId string{}; template<class W> void wire(W& w) { w(string); } };
struct Reply { Text text{}; template<class W> void wire(W& w) { w(text); } };
};
}
namespace ThreadReference {
struct Name { static constexpr unsigned set=11, command=1;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { Text name{}; template<class W> void wire(W& w) { w(name); } };
};
struct Suspend { static constexpr unsigned set=11, command=2;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct Resume { static constexpr unsigned set=11, command=3;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct Status { static constexpr unsigned set=11, command=4;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { Int threadStatus{}; Int suspendStatus{}; template<class W> void wire(W& w) { w(threadStatus,suspendStatus); } };
};
struct ThreadGroup { static constexpr unsigned set=11, command=5;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { GroupId group{}; template<class W> void wire(W& w) { w(group); } };
};
struct Frames { static constexpr unsigned set=11, command=6;
struct Request { ThreadId thread{}; Int start{}; Int length{}; template<class W> void wire(W& w) { w(thread,start,length); } };
struct Reply { List<FrameInfo> frames{}; template<class W> void wire(W& w) { w(frames); } };
};
struct FrameCount { static constexpr unsigned set=11, command=7;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { Int count{}; template<class W> void wire(W& w) { w(count); } };
};
struct OwnedMonitors { static constexpr unsigned set=11, command=8;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { List<TaggedObject> monitors{}; template<class W> void wire(W& w) { w(monitors); } };
};
struct CurrentContendedMonitor { static constexpr unsigned set=11, command=9;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { TaggedObject monitor{}; template<class W> void wire(W& w) { w(monitor); } };
};
struct Stop { static constexpr unsigned set=11, command=10;
struct Request { ThreadId thread{}; ObjectId throwable{}; template<class W> void wire(W& w) { w(thread,throwable); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct Interrupt { static constexpr unsigned set=11, command=11;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct SuspendCount { static constexpr unsigned set=11, command=12;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { Int count{}; template<class W> void wire(W& w) { w(count); } };
};
struct OwnedMonitorsStackDepthInfo { static constexpr unsigned set=11, command=13;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { List<MonitorDepth> monitors{}; template<class W> void wire(W& w) { w(monitors); } };
};
struct ForceEarlyReturn { static constexpr unsigned set=11, command=14;
struct Request { ThreadId thread{}; TaggedValue value{}; template<class W> void wire(W& w) { w(thread,value); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct IsVirtual { static constexpr unsigned set=11, command=15;
struct Request { ThreadId thread{}; template<class W> void wire(W& w) { w(thread); } };
struct Reply { bool isVirtual{}; template<class W> void wire(W& w) { w(isVirtual); } };
};
}
namespace ThreadGroupReference {
struct Name { static constexpr unsigned set=12, command=1;
struct Request { GroupId group{}; template<class W> void wire(W& w) { w(group); } };
struct Reply { Text name{}; template<class W> void wire(W& w) { w(name); } };
};
struct Parent { static constexpr unsigned set=12, command=2;
struct Request { GroupId group{}; template<class W> void wire(W& w) { w(group); } };
struct Reply { GroupId parent{}; template<class W> void wire(W& w) { w(parent); } };
};
struct Children { static constexpr unsigned set=12, command=3;
struct Request { GroupId group{}; template<class W> void wire(W& w) { w(group); } };
struct Reply { List<ThreadId> threads{}; List<GroupId> groups{}; template<class W> void wire(W& w) { w(threads,groups); } };
};
}
namespace ArrayReference {
struct Length { static constexpr unsigned set=13, command=1;
struct Request { ArrayId array{}; template<class W> void wire(W& w) { w(array); } };
struct Reply { Int length{}; template<class W> void wire(W& w) { w(length); } };
};
struct GetValues { static constexpr unsigned set=13, command=2;
struct Request { ArrayId array{}; Int firstIndex{}; Int length{}; template<class W> void wire(W& w) { w(array,firstIndex,length); } };
struct Reply { ArrayRegion values{}; template<class W> void wire(W& w) { w(values); } };
};
struct SetValues { static constexpr unsigned set=13, command=3;
struct Request { ArrayId array{}; Int firstIndex{}; List<UntaggedValue> values{}; template<class W> void wire(W& w) { w(array,firstIndex,values); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
}
namespace ClassLoaderReference {
struct VisibleClasses { static constexpr unsigned set=14, command=1;
struct Request { LoaderId loader{}; template<class W> void wire(W& w) { w(loader); } };
struct Reply { List<TypeInfo> classes{}; template<class W> void wire(W& w) { w(classes); } };
};
}
namespace EventRequest {
struct Set { static constexpr unsigned set=15, command=1;
struct Request { Byte eventKind{}; Byte suspendPolicy{}; List<Modifier> modifiers{}; template<class W> void wire(W& w) { w(eventKind,suspendPolicy,modifiers); } };
struct Reply { Int request{}; template<class W> void wire(W& w) { w(request); } };
};
struct Clear { static constexpr unsigned set=15, command=2;
struct Request { Byte eventKind{}; Int request{}; template<class W> void wire(W& w) { w(eventKind,request); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct ClearAllBreakpoints { static constexpr unsigned set=15, command=3;
struct Request {  template<class W> void wire(W& w) { w(); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
}
namespace StackFrame {
struct GetValues { static constexpr unsigned set=16, command=1;
struct Request { ThreadId thread{}; FrameId frame{}; List<SlotRequest> slots{}; template<class W> void wire(W& w) { w(thread,frame,slots); } };
struct Reply { List<TaggedValue> values{}; template<class W> void wire(W& w) { w(values); } };
};
struct SetValues { static constexpr unsigned set=16, command=2;
struct Request { ThreadId thread{}; FrameId frame{}; List<SlotAssignment> slots{}; template<class W> void wire(W& w) { w(thread,frame,slots); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
struct ThisObject { static constexpr unsigned set=16, command=3;
struct Request { ThreadId thread{}; FrameId frame{}; template<class W> void wire(W& w) { w(thread,frame); } };
struct Reply { TaggedObject object{}; template<class W> void wire(W& w) { w(object); } };
};
struct PopFrames { static constexpr unsigned set=16, command=4;
struct Request { ThreadId thread{}; FrameId frame{}; template<class W> void wire(W& w) { w(thread,frame); } };
struct Reply {  template<class W> void wire(W& w) { w(); } };
};
}
namespace ClassObjectReference {
struct ReflectedType { static constexpr unsigned set=17, command=1;
struct Request { ClassObjectId object{}; template<class W> void wire(W& w) { w(object); } };
struct Reply { Byte tag{}; TypeId type{}; template<class W> void wire(W& w) { w(tag,type); } };
};
}
namespace ModuleReference {
struct Name { static constexpr unsigned set=18, command=1;
struct Request { ModuleId module{}; template<class W> void wire(W& w) { w(module); } };
struct Reply { Text name{}; template<class W> void wire(W& w) { w(name); } };
};
struct ClassLoader { static constexpr unsigned set=18, command=2;
struct Request { ModuleId module{}; template<class W> void wire(W& w) { w(module); } };
struct Reply { LoaderId loader{}; template<class W> void wire(W& w) { w(loader); } };
};
}
namespace Event {
struct Thread { ThreadId thread{}; template<class W> void wire(W& w){w(thread);} };
struct Located { ThreadId thread{}; Location location{}; template<class W> void wire(W& w){w(thread,location);} };
struct Returned { ThreadId thread{}; Location location{}; TaggedValue value{}; template<class W> void wire(W& w){w(thread,location,value);} };
struct Exception { ThreadId thread{}; Location location{}; TaggedObject exception{}; Location catchLocation{}; template<class W> void wire(W& w){w(thread,location,exception,catchLocation);} };
struct Prepared { ThreadId thread{}; Byte tag{}; TypeId type{}; Text signature; Int status{}; template<class W> void wire(W& w){w(thread,tag,type,signature,status);} };
struct Unloaded { Text signature; template<class W> void wire(W& w){w(signature);} };
struct FieldAccess { ThreadId thread{}; Location location{}; Byte tag{}; TypeId type{}; FieldId field{}; TaggedObject object{}; template<class W> void wire(W& w){w(thread,location,tag,type,field,object);} };
struct FieldModification { FieldAccess access; TaggedValue value{}; template<class W> void wire(W& w){w(access,value);} };
struct Monitor { ThreadId thread{}; TaggedObject object{}; Location location{}; template<class W> void wire(W& w){w(thread,object,location);} };
struct MonitorWait { Monitor monitor; Long timeout{}; template<class W> void wire(W& w){w(monitor,timeout);} };
struct MonitorWaited { Monitor monitor; bool timedOut{}; template<class W> void wire(W& w){w(monitor,timedOut);} };
using Data = std::variant<Empty,Thread,Located,Returned,Exception,Prepared,Unloaded,FieldAccess,FieldModification,Monitor,MonitorWait,MonitorWaited>;
struct Item { Byte kind{}; Int request{}; Data data{};
    template<class T> void read(Reader& r){T value{};r(value);data=std::move(value);}
    void wire(Reader& r){r(kind,request);switch(kind){
        case 90: case 6: case 7: read<Thread>(r);break;
        case 1: case 2: case 40: case 41: read<Located>(r);break;
        case 42: read<Returned>(r);break;
        case 4: read<Exception>(r);break;
        case 8: read<Prepared>(r);break;
        case 9: read<Unloaded>(r);break;
        case 20: read<FieldAccess>(r);break;
        case 21: read<FieldModification>(r);break;
        case 43: case 44: read<Monitor>(r);break;
        case 45: read<MonitorWait>(r);break;
        case 46: read<MonitorWaited>(r);break;
        case 99: read<Empty>(r);break;
        default:throw std::runtime_error("Unknown JDWP composite event kind");
    }}
};
struct Composite { static constexpr unsigned set=64,command=100; Byte suspendPolicy{}; List<Item> events; void wire(Reader& r){r(suspendPolicy,events);if(suspendPolicy>2)throw std::runtime_error("Invalid suspend policy");} };
}
class Protocol {
public:
    explicit Protocol(JdwpSession& session) : session_(session) {
        const auto ids = Value{session.IdSizes()};
        const auto width=[&](const wchar_t* key){auto n=ids.number({key}).value_or(0);if(n<1||n>8)throw std::runtime_error("Invalid ID width");return static_cast<unsigned>(n);};
        sizes_={width(L"field"),width(L"method"),width(L"object"),width(L"referenceType"),width(L"frame")};
    }
    template<class C> typename C::Reply Call(typename C::Request request = {}) {
        Writer writer{sizes_,{}};writer(request);
        auto bytes=session_.Command(C::set,C::command,writer.data);
        Reader reader{sizes_,bytes};typename C::Reply result{};reader(result);
        if(!reader.data.empty())throw std::runtime_error("Unexpected bytes in typed JDWP reply");
        return result;
    }
    std::optional<Event::Composite> PollComposite() {
        auto bytes=session_.TakeCompositePayload();if(!bytes)return {};
        Reader reader{sizes_,*bytes};Event::Composite result;reader(result);
        if(!reader.data.empty())throw std::runtime_error("Unexpected bytes in composite event");
        return result;
    }
    const Sizes& IdWidths() const {return sizes_;}
private:
    JdwpSession& session_; Sizes sizes_{};
};
} // namespace winand::devtools::jdwp
