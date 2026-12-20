#pragma once
// Small, bounded JSON reader for offline qualification artifacts. Rejects duplicate keys.
#include <charconv>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
namespace qualification_json {
inline void need(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
struct Value {
    enum class Kind{null,boolean,number,string,array,object};
    Kind kind=Kind::null;
    std::string text;
    std::vector<Value> array;
    std::map<std::string,Value> object;
    const Value& at(const std::string& key)const {need(kind==Kind::object,"expected JSON object");auto it=object.find(key);need(it!=object.end(),"missing JSON field");return it->second;}
    const std::string& str()const{need(kind==Kind::string,"expected JSON string");return text;}
    std::uint64_t natural()const{need(kind==Kind::number&&!text.empty()&&text.front()!='-',"expected nonnegative integer");std::uint64_t n=0;auto r=std::from_chars(text.data(),text.data()+text.size(),n);need(r.ec==std::errc{}&&r.ptr==text.data()+text.size(),"invalid integer");return n;}
    const std::vector<Value>& items()const{need(kind==Kind::array,"expected JSON array");return array;}
};
inline std::uint32_t utf8_next(std::string_view s,std::size_t& p){
    need(p<s.size(),"truncated UTF-8");auto first=static_cast<unsigned char>(s[p++]);if(first<128)return first;
    unsigned n=0;std::uint32_t v=0,min=0;
    if(first>=0xc2&&first<=0xdf){n=1;v=first&31;min=0x80;}else if(first>=0xe0&&first<=0xef){n=2;v=first&15;min=0x800;}else if(first>=0xf0&&first<=0xf4){n=3;v=first&7;min=0x10000;}else throw std::runtime_error("invalid UTF-8");
    while(n--){need(p<s.size(),"truncated UTF-8");auto c=static_cast<unsigned char>(s[p++]);need((c&0xc0)==0x80,"invalid UTF-8 continuation");v=(v<<6)|(c&63);}
    need(v>=min&&v<=0x10ffff&&!(v>=0xd800&&v<=0xdfff),"invalid Unicode code point");return v;
}
inline void append_utf8(std::string& s,std::uint32_t v){
    need(v<=0x10ffff&&!(v>=0xd800&&v<=0xdfff),"invalid Unicode escape");
    if(v<0x80)s+=char(v);else if(v<0x800){s+=char(0xc0|(v>>6));s+=char(0x80|(v&63));}else if(v<0x10000){s+=char(0xe0|(v>>12));s+=char(0x80|((v>>6)&63));s+=char(0x80|(v&63));}else{s+=char(0xf0|(v>>18));s+=char(0x80|((v>>12)&63));s+=char(0x80|((v>>6)&63));s+=char(0x80|(v&63));}
}
class Parser {
    std::string_view s;std::size_t p=0;
    char peek()const{return p<s.size()?s[p]:'\0';}
    bool take(char c){if(p<s.size()&&s[p]==c){++p;return true;}return false;}
    void ws(){while(peek()==' '||peek()=='\t'||peek()=='\n'||peek()=='\r')++p;}
    void expect(char c){need(take(c),"unexpected JSON token");}
    static bool digit(char c){return c>='0'&&c<='9';}
    void literal(std::string_view word){need(s.substr(p,word.size())==word,"invalid JSON literal");p+=word.size();}
    unsigned hex4(){unsigned v=0;for(int i=0;i<4;++i){need(p<s.size(),"truncated JSON escape");char c=s[p++];unsigned d=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:16;need(d<16,"invalid JSON hex escape");v=v*16+d;}return v;}
    std::string string(){expect('"');std::string out;while(p<s.size()){if(take('"'))return out;auto c=static_cast<unsigned char>(s[p]);need(c>=32,"invalid JSON control character");if(c>=128){auto start=p;utf8_next(s,p);out.append(s.substr(start,p-start));continue;}++p;if(c!='\\'){out+=char(c);continue;}need(p<s.size(),"truncated JSON escape");switch(s[p++]){case '"':out+='"';break;case '\\':out+='\\';break;case '/':out+='/';break;case 'b':out+='\b';break;case 'f':out+='\f';break;case 'n':out+='\n';break;case 'r':out+='\r';break;case 't':out+='\t';break;case 'u':{auto v=hex4();if(v>=0xd800&&v<=0xdbff){expect('\\');expect('u');auto low=hex4();need(low>=0xdc00&&low<=0xdfff,"invalid Unicode surrogate");v=0x10000+((v-0xd800)<<10)+(low-0xdc00);}append_utf8(out,v);break;}default:throw std::runtime_error("invalid JSON escape");}}throw std::runtime_error("unterminated JSON string");}
    Value value(unsigned depth){need(depth<=64,"JSON nesting limit exceeded");ws();Value v;
        if(take('{')){v.kind=Value::Kind::object;ws();if(take('}'))return v;for(;;){ws();auto key=string();ws();expect(':');auto item=value(depth+1);need(v.object.emplace(std::move(key),std::move(item)).second,"duplicate JSON key");ws();if(take('}'))return v;expect(',');}}
        if(take('[')){v.kind=Value::Kind::array;ws();if(take(']'))return v;for(;;){v.array.push_back(value(depth+1));ws();if(take(']'))return v;expect(',');}}
        if(peek()=='"'){v.kind=Value::Kind::string;v.text=string();return v;}
        if(peek()=='n'){literal("null");return v;}if(peek()=='t'){literal("true");v.kind=Value::Kind::boolean;v.text="true";return v;}if(peek()=='f'){literal("false");v.kind=Value::Kind::boolean;v.text="false";return v;}
        auto start=p;take('-');if(!take('0')){need(peek()>='1'&&peek()<='9',"invalid JSON number");while(digit(peek()))++p;}if(take('.')){need(digit(peek()),"invalid JSON fraction");while(digit(peek()))++p;}if(take('e')||take('E')){if(!take('+'))take('-');need(digit(peek()),"invalid JSON exponent");while(digit(peek()))++p;}v.kind=Value::Kind::number;v.text=s.substr(start,p-start);return v;
    }
public:
    explicit Parser(std::string_view input):s(input){}
    Value parse(){auto v=value(0);ws();need(p==s.size(),"trailing JSON data");return v;}
};
inline Value parse(std::string_view s){return Parser(s).parse();}
} // namespace qualification_json
