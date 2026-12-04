#include <llcpp.hpp>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/crypto.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <cmath>
#include <limits>
#include <sys/wait.h>

namespace llcpp {
namespace {
std::string shell_quote(const std::string& s) { std::string r="'"; for(char c:s) r += c=='\'' ? "'\\''" : std::string(1,c); return r+"'"; }
std::string trim(std::string s) { const auto a=s.find_first_not_of(" \t\r\n"); const auto b=s.find_last_not_of(" \t\r\n"); return a==std::string::npos?std::string{}:s.substr(a,b-a+1); }
std::map<std::string,std::string> parse_toml_settings(const std::string& text) {
  std::map<std::string,std::string> values;
  std::istringstream in(text); std::string line, section; std::size_t line_number=0;
  while(std::getline(in,line)) {
    ++line_number; bool quoted=false, escaped=false; std::size_t end=line.size();
    for(std::size_t i=0;i<line.size();++i) { char c=line[i]; if(quoted&&escaped){escaped=false;continue;} if(quoted&&c=='\\'){escaped=true;continue;} if(c=='"')quoted=!quoted; else if(c=='#'&&!quoted){end=i;break;} }
    line=trim(line.substr(0,end)); if(line.empty())continue;
    if(line.front()=='['&&line.back()==']'&&line.size()>2&&line[1]!='[') { section=trim(line.substr(1,line.size()-2)); if(section.find_first_of(" \t\"'")!=std::string::npos)throw std::runtime_error("invalid TOML table at line "+std::to_string(line_number)); continue; }
    auto eq=line.find('='); if(eq==std::string::npos)throw std::runtime_error("invalid TOML assignment at line "+std::to_string(line_number));
    std::string key=trim(line.substr(0,eq)), value=trim(line.substr(eq+1)); if(key.empty()||value.empty())throw std::runtime_error("invalid TOML setting at line "+std::to_string(line_number));
    // Quoted dotted keys are retained as a single leaf key (permissions tables are ignored).
    if(key.size()>=2&&key.front()=='"'&&key.back()=='"')key=key.substr(1,key.size()-2);
    const std::string full=section.empty()?key:section+"."+key;
    if(values.count(full))throw std::runtime_error("duplicate TOML setting: "+full);
    if(value.front()=='"') {
      if(value.size()<2||value.back()!='"')throw std::runtime_error("unterminated TOML string at line "+std::to_string(line_number));
      std::string decoded; for(std::size_t i=1;i+1<value.size();++i){char c=value[i];if(c=='\\'){if(++i+1>value.size())throw std::runtime_error("invalid TOML escape");char e=value[i];switch(e){case '"':decoded+='"';break;case '\\':decoded+='\\';break;case 'n':decoded+='\n';break;case 'r':decoded+='\r';break;case 't':decoded+='\t';break;default:throw std::runtime_error("unsupported TOML escape at line "+std::to_string(line_number));}}else decoded+=c;} values[full]=decoded;
    } else values[full]=value;
  }
  return values;
}
bool parse_uint(const std::string& s,unsigned* out){try{std::size_t n=0;auto v=std::stoul(s,&n);if(n!=s.size())return false;*out=static_cast<unsigned>(v);return true;}catch(...){return false;}}
bool parse_size(const std::string& s,std::size_t* out){try{std::size_t n=0;auto v=std::stoull(s,&n);if(n!=s.size())return false;*out=static_cast<std::size_t>(v);return true;}catch(...){return false;}}
bool secret_equal(const std::string& a,const std::string& b){return a.size()==b.size()&&CRYPTO_memcmp(a.data(),b.data(),a.size())==0;}
std::string url_encode(const std::string& s){static const char h[]="0123456789ABCDEF";std::string r;for(unsigned char c:s){if(std::isalnum(c)||c=='-'||c=='_'||c=='.'||c=='~')r+=char(c);else{r+='%';r+=h[c>>4];r+=h[c&15];}}return r;}
std::string json_string(const std::string& text,const std::string& key) {
  auto p=text.find("\""+key+"\"");
  if(p==std::string::npos)return {};
  p=text.find(':',p);
  if(p==std::string::npos)return {};
  auto a=text.find_first_not_of(" \\t\\r\\n",p+1);
  if(a==std::string::npos)return {};
  if(text[a]!='\"'){
    auto end=text.find_first_of(",} \\r\\n",a);
    return text.substr(a,end==std::string::npos?std::string::npos:end-a);
  }
  std::string value;
  for(std::size_t i=a+1;i<text.size();++i){
    const char c=text[i];
    if(c=='\"')return value;
    if(c!='\\'){value+=c;continue;}
    if(++i>=text.size())return {};
    switch(text[i]){
      case '\"': value+='\"'; break;
      case '\\': value+='\\'; break;
      case '/': value+='/'; break;
      case 'b': value+='\b'; break;
      case 'f': value+='\f'; break;
      case 'n': value+='\n'; break;
      case 'r': value+='\r'; break;
      case 't': value+='\t'; break;
      default: value+=text[i]; break;
    }
  }
  return {};
}
std::string json_top_level_value(const std::string& s,const std::string& wanted){
  auto ws=[&](std::size_t& i){while(i<s.size()&&(s[i]==' '||s[i]=='\t'||s[i]=='\r'||s[i]=='\n'))++i;};
  std::size_t p=0;ws(p);if(p>=s.size()||s[p++]!='{')return {};
  while(p<s.size()){ws(p);if(p<s.size()&&s[p]=='}')return {};if(p>=s.size()||s[p++]!='\"')return {};const auto key_start=p;bool escape=false;while(p<s.size()){if(escape)escape=false;else if(s[p]=='\\')escape=true;else if(s[p]=='\"')break;++p;}if(p>=s.size())return {};const auto key=s.substr(key_start,p-key_start);++p;ws(p);if(p>=s.size()||s[p++]!=':')return {};ws(p);const auto start=p;if(p>=s.size())return {};
    if(s[p]=='{'||s[p]=='['){std::vector<char> closers;closers.push_back(s[p]=='{'?'}':']');++p;bool quoted=false;escape=false;while(p<s.size()&&!closers.empty()){char c=s[p++];if(quoted){if(escape)escape=false;else if(c=='\\')escape=true;else if(c=='\"')quoted=false;continue;}if(c=='\"'){quoted=true;continue;}if(c=='{')closers.push_back('}');else if(c=='[')closers.push_back(']');else if(c=='}'||c==']'){if(closers.back()!=c)return {};closers.pop_back();}}if(!closers.empty())return {};}
    else if(s[p]=='\"'){++p;escape=false;while(p<s.size()){char c=s[p++];if(escape)escape=false;else if(c=='\\')escape=true;else if(c=='\"')break;}if(p>s.size())return {};}
    else{while(p<s.size()&&s[p]!=','&&s[p]!='}'&&s[p]!=' '&&s[p]!='\t'&&s[p]!='\r'&&s[p]!='\n')++p;}
    if(key==wanted)return s.substr(start,p-start);
    ws(p);if(p>=s.size())return {};if(s[p++]=='}')return {};if(s[p-1]!=',')return {};
  }return {};
}
std::string update_type(const std::string& p){static const char* t[]={"message","edited_message","channel_post","edited_channel_post","business_message","edited_business_message","deleted_business_messages","callback_query","inline_query","chosen_inline_result","shipping_query","pre_checkout_query","my_chat_member","chat_member","chat_join_request","poll","poll_answer","message_reaction","message_reaction_count","chat_boost","removed_chat_boost","business_connection","purchased_paid_media","guest_message","widget_query","shared_widget_query","managed_bot","subscription","stopped_message_generation"};for(auto x:t)if(!json_top_level_value(p,x).empty())return x;return {};}
std::string event_object(const std::string& p,const std::string& kind){return json_top_level_value(p,kind);}
bool json_has_member(const std::string& object,const std::string& key){auto p=object.find("\""+key+"\"");if(p==std::string::npos)return false;p=object.find(':',p);return p!=std::string::npos;}
bool message_update_type(const std::string& kind){return kind=="message"||kind=="edited_message"||kind=="channel_post"||kind=="edited_channel_post"||kind=="business_message"||kind=="edited_business_message";}
std::string event_payload(const std::string& p){auto kind=update_type(p),e=event_object(p,kind);if(message_update_type(kind)&&json_has_member(e,"text"))return json_string(e,"text");const char* preferred=kind=="callback_query"?"data":kind=="inline_query"?"query":nullptr;if(preferred&&json_has_member(e,preferred))return json_string(e,preferred);static const char* keys[]={"data","query","invoice_payload","id","user_id","chat_id"};for(auto k:keys)if(json_has_member(e,k))return json_string(e,k);return {};}
std::string update_text(const std::string& p){auto kind=update_type(p);if(kind.empty())return json_string(p,"text");auto e=event_object(p,kind);if(message_update_type(kind))return json_has_member(e,"text")?json_string(e,"text"):std::string{};return event_payload(p);}
std::string extract_chat_id(const std::string& p){auto kind=update_type(p),e=event_object(p,kind);auto chat=e.find("\"chat\"");if(chat!=std::string::npos){auto id=json_string(e.substr(chat),"id");if(!id.empty())return id;}auto msg=e.find("\"message\"");if(msg!=std::string::npos){auto id=json_string(e.substr(msg),"id");if(!id.empty())return id;}return json_string(e,"chat_id");}
bool empty_placeholder_present(const Update& update,const std::string& name){const auto kind=update_type(update.payload),event=event_object(update.payload,kind);if(name=="text"){if(message_update_type(kind))return json_has_member(event,"text");if(kind=="callback_query")return json_has_member(event,"data");if(kind=="inline_query")return json_has_member(event,"query");static const char* keys[]={"data","query","invoice_payload","id","user_id","chat_id"};for(auto key:keys)if(json_has_member(event,key))return true;return false;}if(name=="event_id")return json_has_member(event,"id");if(name=="callback_query_id"||name=="inline_query_id"||name=="shipping_query_id"||name=="pre_checkout_query_id"){const auto event_name=name.substr(0,name.size()-3);return json_has_member(event_object(update.payload,event_name),"id");}if(name.size()>3&&name.substr(name.size()-3)=="_id")return json_has_member(event_object(update.payload,name.substr(0,name.size()-3)),"id");if(json_has_member(event,name))return true;if(name=="user_id"){auto from=event.find("\"from\"");if(from!=std::string::npos)return json_has_member(event.substr(from),"id");}return false;}
std::string form_decode(const std::string& s){std::string out;for(std::size_t i=0;i<s.size();++i){if(s[i]=='+')out+=' ';else if(s[i]=='%'&&i+2<s.size()){const auto hex=s.substr(i+1,2);char* end=nullptr;auto v=std::strtoul(hex.c_str(),&end,16);if(end==hex.c_str()+hex.size()){out+=char(v);i+=2;}else out+=s[i];}else out+=s[i];}return out;}
std::map<std::string,std::string> parse_form(const std::string& form){std::map<std::string,std::string> p;std::size_t a=0;while(a<=form.size()){auto b=form.find('&',a);auto field=form.substr(a,b==std::string::npos?std::string::npos:b-a);auto e=field.find('=');p[form_decode(field.substr(0,e))]=e==std::string::npos?std::string{}:form_decode(field.substr(e+1));if(b==std::string::npos)break;a=b+1;}return p;}
std::size_t unicode_length(const std::string& s){std::size_t n=0;for(std::size_t i=0;i<s.size();){unsigned char c=s[i];std::size_t k=c<0x80?1:(c&0xe0)==0xc0?2:(c&0xf0)==0xe0?3:(c&0xf8)==0xf0?4:1;if(i+k>s.size())k=1;bool valid=k==1?c<0x80:(k==2?(c&0xe0)==0xc0:(k==3?(c&0xf0)==0xe0:(c&0xf8)==0xf0));if(valid)for(std::size_t j=1;j<k;++j)if((static_cast<unsigned char>(s[i+j])&0xc0)!=0x80)valid=false;i+=valid?k:1;++n;}return n;}
bool complete_json(const std::string& s,char expected){
  struct Parser {
    const std::string& s; std::size_t p=0;
    void ws(){while(p<s.size()&&(s[p]==' '||s[p]=='\t'||s[p]=='\r'||s[p]=='\n'))++p;}
    bool string(){if(p>=s.size()||s[p++]!='"')return false;while(p<s.size()){unsigned char c=s[p++];if(c=='"')return true;if(c<0x20)return false;if(c=='\\'){if(p>=s.size())return false;char e=s[p++];if(std::string("\\\"/bfnrt").find(e)!=std::string::npos)continue;if(e!='u'||p+4>s.size())return false;for(int i=0;i<4;++i)if(!std::isxdigit(static_cast<unsigned char>(s[p++])))return false;}}return false;}
    bool number(){if(p<s.size()&&s[p]=='-')++p;if(p>=s.size())return false;if(s[p]=='0'){++p;if(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])))return false;}else if(s[p]>='1'&&s[p]<='9'){while(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])))++p;}else return false;if(p<s.size()&&s[p]=='.'){++p;auto a=p;while(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])))++p;if(a==p)return false;}if(p<s.size()&&(s[p]=='e'||s[p]=='E')){++p;if(p<s.size()&&(s[p]=='+'||s[p]=='-'))++p;auto a=p;while(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])))++p;if(a==p)return false;}return true;}
    bool value(){ws();if(p>=s.size())return false;if(s[p]=='"')return string();if(s[p]=='{'){++p;ws();if(p<s.size()&&s[p]=='}'){++p;return true;}for(;;){ws();if(!string())return false;ws();if(p>=s.size()||s[p++]!=':')return false;if(!value())return false;ws();if(p>=s.size())return false;char c=s[p++];if(c=='}')return true;if(c!=',')return false;}}
      if(s[p]=='['){++p;ws();if(p<s.size()&&s[p]==']'){++p;return true;}for(;;){if(!value())return false;ws();if(p>=s.size())return false;char c=s[p++];if(c==']')return true;if(c!=',')return false;}}
      for(const char* lit:{"true","false","null"}){std::size_t n=std::char_traits<char>::length(lit);if(s.compare(p,n,lit)==0){p+=n;return true;}}return number();}
  } parser{s};
  parser.ws();if(parser.p>=s.size()||s[parser.p]!=expected||!parser.value())return false;parser.ws();return parser.p==s.size();
}
bool json_array(const std::string& s,std::vector<std::string>* values){if(s.empty()||s.front()!='[')return false;int depth=0;bool quote=false,esc=false;std::size_t start=1;for(std::size_t i=1;i<s.size();++i){char c=s[i];if(quote){if(esc)esc=false;else if(c=='\\')esc=true;else if(c=='"')quote=false;continue;}if(c=='"'){quote=true;continue;}if(c=='['||c=='{')++depth;else if(c==']'||c=='}'){if(c==']'&&depth==0){auto tail=trim(s.substr(i+1));if(!tail.empty())return false;auto item=trim(s.substr(start,i-start));if(!item.empty()&&values)values->push_back(item);return true;}--depth;}else if(c==','&&depth==0){auto item=trim(s.substr(start,i-start));if(item.empty())return false;if(values)values->push_back(item);start=i+1;}}return false;}
std::string json_member(const std::string& object,const std::string& key){auto k=object.find("\""+key+"\"");if(k==std::string::npos)return {};auto colon=object.find(':',k);if(colon==std::string::npos)return {};auto a=object.find_first_not_of(" \t\r\n",colon+1);if(a==std::string::npos||object[a]!='"')return {};std::string r;for(++a;a<object.size();++a){if(object[a]=='"')return r;if(object[a]=='\\'&&a+1<object.size())++a;r+=object[a];}return {};}
void bound_text(const std::map<std::string,std::string>& p,const char* key,std::size_t lo,std::size_t hi){auto i=p.find(key);if(i!=p.end()){auto n=unicode_length(i->second);if(n<lo||n>hi)throw std::invalid_argument(std::string("Telegram parameter ")+key+" must contain "+std::to_string(lo)+".."+std::to_string(hi)+" characters");}}
void bound_int(const std::map<std::string,std::string>& p,const char* key,long long lo,long long hi,bool minimum=false){auto i=p.find(key);if(i==p.end())return;try{std::size_t n=0;long long v=std::stoll(i->second,&n);if(n!=i->second.size()||v<lo||(!minimum&&v>hi))throw std::invalid_argument("");}catch(...){throw std::invalid_argument(std::string("Telegram parameter ")+key+" is outside the documented integer range");}}
void bound_float(const std::map<std::string,std::string>& p,const char* key,double lo,double hi){auto i=p.find(key);if(i==p.end())return;try{std::size_t n=0;double v=std::stod(i->second,&n);if(n!=i->second.size()||!std::isfinite(v)||v<lo||v>hi)throw std::invalid_argument("");}catch(...){throw std::invalid_argument(std::string("Telegram parameter ")+key+" is outside the documented numeric range");}}
void check_target(const std::map<std::string,std::string>& p){bool in=p.count("inline_message_id"),chat=p.count("chat_id"),msg=p.count("message_id");if((in&&(chat||msg))||(!in&&(!chat||!msg||p.at("chat_id").empty()||p.at("message_id").empty()))||(in&&p.at("inline_message_id").empty()))throw std::invalid_argument("Telegram edit requires inline_message_id or chat_id with message_id");}

std::string form_field(const std::string& key,const std::string& value){return url_encode(key)+"="+url_encode(value);}
std::string add_options(std::string form,const MessageOptions& o){if(!o.parse_mode.empty()){if(o.parse_mode!="HTML"&&o.parse_mode!="Markdown"&&o.parse_mode!="MarkdownV2")throw std::invalid_argument("parse mode must be HTML, Markdown, or MarkdownV2");form+="&"+form_field("parse_mode",o.parse_mode);}if(o.disable_notification)form+="&disable_notification="+std::string(*o.disable_notification?"true":"false");return form;}
std::string json_escape(const std::string& s){std::string r;for(char c:s){if(c=='\\'||c=='\"')r+='\\';if(c=='\n'){r+="\\n";continue;}if(c=='\r'){r+="\\r";continue;}r+=c;}return r;}
std::string header_value(const std::string& req,const std::string& name){std::istringstream in(req);std::string line;while(std::getline(in,line)){if(!line.empty()&&line.back()=='\r')line.pop_back();auto colon=line.find(':');if(colon!=std::string::npos){auto k=line.substr(0,colon);std::transform(k.begin(),k.end(),k.begin(),[](unsigned char c){return char(std::tolower(c));});if(k==name)return trim(line.substr(colon+1));}}return {};}
bool is_file_reference(const std::string& value){return value.rfind("file(",0)==0;}
std::string file_reference_path(const std::string& value){auto v=trim(value);if(v.size()<7||v.back()!=')')throw std::invalid_argument("invalid Telegram file reference");auto inner=trim(v.substr(5,v.size()-6));if(inner.size()>=2&&inner.front()=='"'&&inner.back()=='"')inner=inner.substr(1,inner.size()-2);if(inner.empty())throw std::invalid_argument("empty Telegram file reference");return inner;}
std::string resolve_upload_path(const std::string& root,const std::string& relative){
  namespace fs=std::filesystem;
  if(root.empty())throw std::invalid_argument("local upload requires Config.upload_root");
  const fs::path rel(relative);
  if(rel.empty()||rel.is_absolute())throw std::invalid_argument("local upload path must be relative to upload_root");
  for(const auto& part:rel)if(part=="..")throw std::invalid_argument("local upload path traversal is not allowed");
  std::error_code ec;const auto base=fs::canonical(fs::path(root),ec);
  if(ec||!fs::is_directory(base))throw std::invalid_argument("upload_root must be an existing directory");
  const auto target=fs::canonical(base/rel,ec);
  if(ec)throw std::invalid_argument("local upload file does not exist");
  auto bi=base.begin(),ti=target.begin();for(;bi!=base.end()&&ti!=target.end()&&*bi==*ti;++bi,++ti){}
  if(bi!=base.end())throw std::invalid_argument("local upload path escapes upload_root");
  if(!fs::is_regular_file(target))throw std::invalid_argument("local upload must be a regular file");
  const auto size=fs::file_size(target,ec);if(ec||size>16*1024*1024)throw std::invalid_argument("local upload exceeds the 16 MiB limit");
  return target.string();
}
std::string media_value(const std::string& value,const std::string& root){if(value.rfind("http://",0)==0||value.rfind("https://",0)==0||value.rfind("attach://",0)==0||is_file_reference(value))return value;if(value.rfind("file_id:",0)==0)return value.substr(8);namespace fs=std::filesystem;std::error_code ec;const fs::path path(value);const bool local=path.is_absolute()||path.has_parent_path()||path.has_extension()||value.rfind(".",0)==0||(!root.empty()&&fs::exists(fs::path(root)/path,ec));return local?"file(\""+value+"\")":value;}

class JsonValidator {
 public:
  explicit JsonValidator(const std::string& input):s(input){}
  bool update(){ws();if(!object(true))return false;ws();return p==s.size()&&found_id&&update_id>=0;}
 private:
  const std::string& s;std::size_t p=0;bool found_id=false;std::int64_t update_id=0;
  void ws(){while(p<s.size()&&(s[p]==' '||s[p]=='\t'||s[p]=='\r'||s[p]=='\n'))++p;}
  bool string(std::string* out=nullptr){if(p>=s.size()||s[p++]!='"')return false;std::string v;while(p<s.size()){unsigned char c=s[p++];if(c=='"'){if(out)*out=v;return true;}if(c<0x20)return false;if(c=='\\'){if(p>=s.size())return false;char e=s[p++];if(std::string("\\\"/bfnrt").find(e)==std::string::npos){if(e!='u'||p+4>s.size())return false;for(int i=0;i<4;++i)if(!std::isxdigit(static_cast<unsigned char>(s[p++])))return false;}}else v+=char(c);}return false;}
  bool number(){std::size_t start=p;if(p<s.size()&&s[p]=='-')++p;if(p>=s.size())return false;if(s[p]=='0'){++p;if(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])))return false;}else if(s[p]>='1'&&s[p]<='9'){do{++p;}while(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])));}else return false;if(p<s.size()&&s[p]=='.'){++p;std::size_t digits=p;while(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])))++p;if(p==digits)return false;}if(p<s.size()&&(s[p]=='e'||s[p]=='E')){++p;if(p<s.size()&&(s[p]=='+'||s[p]=='-'))++p;std::size_t digits=p;while(p<s.size()&&std::isdigit(static_cast<unsigned char>(s[p])))++p;if(p==digits)return false;}return p>start;}
  bool value(){ws();if(p>=s.size())return false;if(s[p]=='{')return object(false);if(s[p]=='['){++p;ws();if(p<s.size()&&s[p]==']'){++p;return true;}while(true){if(!value())return false;ws();if(p>=s.size())return false;if(s[p++]==']')return true;if(s[p-1]!=',')return false;}}if(s[p]=='"')return string();if(s.compare(p,4,"true")==0){p+=4;return true;}if(s.compare(p,5,"false")==0){p+=5;return true;}if(s.compare(p,4,"null")==0){p+=4;return true;}return number();}
  bool object(bool top){if(p>=s.size()||s[p++]!='{')return false;ws();if(p<s.size()&&s[p]=='}'){++p;return true;}while(true){std::string key;if(!string(&key))return false;ws();if(p>=s.size()||s[p++]!=':')return false;ws();std::size_t a=p;if(!value())return false;if(top&&key=="update_id"){auto t=s.substr(a,p-a);try{std::size_t n=0;auto id=std::stoll(t,&n);if(n==t.size()){found_id=true;update_id=id;}}catch(...){}}ws();if(p>=s.size())return false;char c=s[p++];if(c=='}')return true;if(c!=',')return false;ws();}}
};
std::vector<std::string> json_updates(const std::string& body){std::vector<std::string> out;std::size_t p=0;while((p=body.find("\"update_id\"",p))!=std::string::npos){auto start=body.rfind('{',p);if(start==std::string::npos)break;int depth=0;bool quoted=false,esc=false;for(std::size_t i=start;i<body.size();++i){char c=body[i];if(quoted){if(esc)esc=false;else if(c=='\\')esc=true;else if(c=='\"')quoted=false;}else if(c=='\"')quoted=true;else if(c=='{')++depth;else if(c=='}'&&--depth==0){out.push_back(body.substr(start,i-start+1));p=i+1;break;}}if(p<=start)break;}return out;}
std::string lowercase(std::string value){for(auto& c:value)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));return value;}
bool safe_retry_method(const std::string& method){
  static const std::set<std::string> safe={"getUpdates","getMe","getChat","getChatMember","getChatAdministrators","getChatMemberCount","getUserProfilePhotos","getFile","getWebhookInfo","getMyCommands","getMyName","getMyDescription","getMyShortDescription","getMyDefaultAdministratorRights","getChatMenuButton","getStickerSet","getCustomEmojiStickers","getForumTopicIconStickers","getBusinessConnection","getChatBoost","getUserChatBoosts","getAvailableGifts","getStarTransactions"};
  return safe.count(method)!=0;
}
std::int64_t integer_value(const std::string& raw){try{std::size_t used=0;const auto value=std::stoll(raw,&used);return used==raw.size()?value:0;}catch(...){return 0;}}
std::int64_t retry_after_header(const std::map<std::string,std::string>& headers){auto it=headers.find("retry-after");if(it==headers.end())return 0;const auto value=trim(it->second);if(value.empty()||!std::all_of(value.begin(),value.end(),[](unsigned char c){return std::isdigit(c);}))return 0;return integer_value(value);}
}

ApiResponse telegram_request_response(const Config&, const std::string&, const std::string&);
bool valid_webhook_update(const std::string& payload){return JsonValidator(payload).update();}

Api::Error::Error(std::string method, int code, std::int64_t retry_after,
                  std::int64_t migrate_to_chat_id, std::string description,
                  int http_status, std::map<std::string, std::string> headers,
                  std::string transport_error)
    : std::runtime_error("Telegram " + method + " failed: " + description +
                         " (code=" + std::to_string(code) +
                         (http_status ? ", HTTP=" + std::to_string(http_status) : std::string{}) + ")"),
      method_(std::move(method)), error_code_(code), retry_after_(retry_after),
      migrate_to_chat_id_(migrate_to_chat_id), http_status_(http_status),
      headers_(std::move(headers)), transport_error_(std::move(transport_error)) {}
std::string Api::Error::header(const std::string& name) const {const auto it=headers_.find(lowercase(name));return it==headers_.end()?std::string{}:it->second;}

Api::Api(const Config& c,ApiTransport t):config_(&c),transport_(std::move(t)){if(c.api_retry_attempts>3||c.api_retry_max_delay_seconds>60)throw std::invalid_argument("API retry attempts must be 0..3 and max delay must be 0..60 seconds");}
void Api::set_response_transport(ApiResponseTransport transport){response_transport_=std::move(transport);}
std::string Api::canonical_method(const std::string& method){if(method=="poll")return "getUpdates";if(method=="webhook")return "setWebhook";if(method=="unwebhook")return "deleteWebhook";if(method=="kickChatMember")return "banChatMember";if(method=="getChatMembersCount")return "getChatMemberCount";std::string o;bool upper=false;for(char c:method){if(c=='_'||c=='-'){upper=true;continue;}o+=upper?char(std::toupper(static_cast<unsigned char>(c))):c;upper=false;}return o;}
void Api::validate_method_params(const std::string& raw,const std::map<std::string,std::string>& p){auto m=canonical_method(raw);
auto require=[&](std::initializer_list<const char*> names){for(const char* name:names){auto i=p.find(name);if(i==p.end()||trim(i->second).empty())throw std::invalid_argument(std::string("Telegram ")+m+" requires parameter "+name);}};
#include "api_required_params.inc"
static const std::set<std::string> legacy_profiles = {"sendMessage", "editMessageText", "sendPhoto", "sendVideo", "sendDocument", "sendAudio", "sendVoice", "sendPoll", "sendLocation", "sendMediaGroup", "answerCallbackQuery", "answerInlineQuery", "deleteMessage", "getFile", "setWebhook", "getUpdates", "sendChatAction", "sendDice", "sendVideoNote", "editMessageCaption", "editMessageReplyMarkup", "editMessageLiveLocation", "setMyCommands", "setMyName", "setMyDescription", "setMyShortDescription", "setChatTitle", "setChatDescription", "answerPreCheckoutQuery", "answerShippingQuery"};
for (const auto& required : kRequiredApiParameters) {
  if (m == required.first && legacy_profiles.count(m) == 0) {
    const auto value = p.find(required.second);
    if (value == p.end() || trim(value->second).empty())
      throw std::invalid_argument(std::string("Telegram ") + m + " requires parameter " + required.second);
  }
}
if(m=="sendMessage")require({"chat_id","text"});else if(m=="sendPhoto")require({"chat_id","photo"});else if(m=="sendVideo")require({"chat_id","video"});else if(m=="sendDocument")require({"chat_id","document"});else if(m=="sendAudio")require({"chat_id","audio"});else if(m=="sendVoice")require({"chat_id","voice"});else if(m=="sendPoll")require({"chat_id","question","options"});else if(m=="sendLocation")require({"chat_id","latitude","longitude"});else if(m=="sendChatAction")require({"chat_id","action"});else if(m=="answerCallbackQuery")require({"callback_query_id"});else if(m=="answerInlineQuery")require({"inline_query_id","results"});else if(m=="deleteMessage")require({"chat_id","message_id"});else if(m=="getFile")require({"file_id"});else if(m=="setWebhook")require({"url"});
if(m=="getUpdates"){bound_int(p,"limit",1,100);bound_int(p,"timeout",0,0,true);}else if(m=="setWebhook"){bound_int(p,"max_connections",1,100);bound_text(p,"secret_token",1,256);auto i=p.find("url");if(i!=p.end()&&!i->second.empty()&&i->second.rfind("https://",0)!=0)throw std::invalid_argument("Telegram setWebhook url must use HTTPS");if(p.count("ip_address")){in_addr a4{};in6_addr a6{};if(inet_pton(AF_INET,p.at("ip_address").c_str(),&a4)!=1&&inet_pton(AF_INET6,p.at("ip_address").c_str(),&a6)!=1)throw std::invalid_argument("Telegram setWebhook ip_address must be a valid IP address");}if(p.count("secret_token"))for(unsigned char c:p.at("secret_token"))if(!(std::isalnum(c)||c=='_'||c=='-'))throw std::invalid_argument("Telegram setWebhook secret_token contains an unsupported character");}
else if(m=="sendMessage"||m=="editMessageText"){bound_text(p,"text",1,4096);if(m=="editMessageText")check_target(p);}else if(m=="sendPhoto"||m=="sendAudio"||m=="sendDocument"||m=="sendVideo"||m=="sendAnimation"||m=="sendVoice"||m=="editMessageCaption"){bound_text(p,"caption",0,1024);if(m=="editMessageCaption")check_target(p);}else if(m=="editMessageReplyMarkup")check_target(p);else if(m=="answerCallbackQuery"){bound_text(p,"text",0,200);bound_int(p,"cache_time",0,0,true);}else if(m=="sendMediaGroup"){std::vector<std::string> items;if(json_array(p.count("media")?p.at("media"):"",&items)){if(items.size()<2||items.size()>10)throw std::invalid_argument("Telegram media must contain 2..10 items");std::string group;for(auto& item:items){auto type=json_member(item,"type");if(type.empty())throw std::invalid_argument("Telegram media item type is required");if(group.empty())group=type;if((group=="audio"||group=="document")?type!=group:(type!="photo"&&type!="video"))throw std::invalid_argument("Telegram media group types are incompatible");}}}
else if(m=="answerInlineQuery"){if(p.count("results")){std::vector<std::string> x;if(!json_array(p.at("results"),&x)||x.size()>50)throw std::invalid_argument("Telegram results must contain 0..50 items");}bound_text(p,"next_offset",0,64);}else if(m=="sendPoll"){bound_text(p,"question",1,300);if(p.count("options")){std::vector<std::string> x;if(!json_array(p.at("options"),&x)||x.size()<2||x.size()>10)throw std::invalid_argument("Telegram options must contain 2..10 items");for(auto& item:x)if(item.size()<2||item.front()!='"'||item.back()!='"'||unicode_length(item.substr(1,item.size()-2))<1||unicode_length(item.substr(1,item.size()-2))>100)throw std::invalid_argument("Telegram poll option must contain 1..100 characters");}bound_text(p,"explanation",0,200);bound_int(p,"open_period",5,600);}else if(m=="sendDice"){if(p.count("emoji")&&p.at("emoji")!="🎲"&&p.at("emoji")!="🎯"&&p.at("emoji")!="🏀"&&p.at("emoji")!="⚽"&&p.at("emoji")!="🎰"&&p.at("emoji")!="🏈")throw std::invalid_argument("Telegram sendDice emoji is not supported");}else if(m=="sendChatAction"){static const char* a[]={"typing","upload_photo","record_video","upload_video","record_voice","upload_voice","upload_document","choose_sticker","find_location","record_video_note","upload_video_note"};if(p.count("action")&&std::find(std::begin(a),std::end(a),p.at("action"))==std::end(a))throw std::invalid_argument("Telegram sendChatAction action is not supported");}else if(m=="sendVideoNote")bound_int(p,"length",1,640);else if(m=="setMyName")bound_text(p,"name",0,64);else if(m=="setMyDescription")bound_text(p,"description",0,512);else if(m=="setMyShortDescription")bound_text(p,"short_description",0,120);else if(m=="setChatTitle")bound_text(p,"title",1,128);else if(m=="setChatDescription")bound_text(p,"description",0,255);else if(m=="sendLocation"||m=="editMessageLiveLocation"){bound_float(p,"latitude",-90,90);bound_float(p,"longitude",-180,180);bound_float(p,"horizontal_accuracy",0,1500);bound_int(p,"live_period",60,86400);}else if(m=="setMyCommands"){if(p.count("commands")){std::vector<std::string> x;if(!json_array(p.at("commands"),&x)||x.empty()||x.size()>100)throw std::invalid_argument("Telegram commands must contain 1..100 items");for(auto& cmd:x){auto name=json_member(cmd,"command"),desc=json_member(cmd,"description");if(unicode_length(name)<1||unicode_length(name)>32||unicode_length(desc)<1||unicode_length(desc)>256)throw std::invalid_argument("Telegram command or description length is invalid");}}}else if(m=="answerPreCheckoutQuery"||m=="answerShippingQuery"){if(p.count("ok")&&p.at("ok")=="false"&&(!p.count("error_message")||trim(p.at("error_message")).empty()))throw std::invalid_argument("Telegram error_message required when ok is false");}

// Primitive booleans and constrained enums are shared generated-schema rules,
// rather than route-specific ad-hoc branches.
static const std::set<std::string> bool_fields={"disable_notification","protect_content","allow_paid_broadcast","show_caption_above_media","has_spoiler","is_anonymous","allows_multiple_answers","allows_revoting","shuffle_options","allow_adding_options","hide_results_until_closes","members_only","is_closed","show_alert","is_personal","for_channels","only_if_banned","use_independent_chat_permissions","revoke_messages","need_name","need_phone_number","need_email","need_shipping_address","send_phone_number_to_provider","send_email_to_provider","is_flexible","post_to_chat_page","keep_on_stop","can_stop","disable_content_type_detection"};
for(const auto& kv:p)if(bool_fields.count(kv.first)&&kv.second!="true"&&kv.second!="false")throw std::invalid_argument(std::string("Telegram parameter ")+kv.first+" must be true or false");
static const std::map<std::pair<std::string,std::string>,std::set<std::string>> enum_fields={
  {{"sendPoll","type"},{"regular","quiz"}},
  {{"createNewStickerSet","sticker_type"},{"regular","mask","custom_emoji"}},
  {{"setStickerSetThumbnail","format"},{"static","animated","video"}},
  {{"sendMessage","parse_mode"},{"HTML","Markdown","MarkdownV2"}},{{"editMessageText","parse_mode"},{"HTML","Markdown","MarkdownV2"}},
  {{"sendPhoto","parse_mode"},{"HTML","Markdown","MarkdownV2"}},{{"sendVideo","parse_mode"},{"HTML","Markdown","MarkdownV2"}},{{"sendAudio","parse_mode"},{"HTML","Markdown","MarkdownV2"}},{{"sendDocument","parse_mode"},{"HTML","Markdown","MarkdownV2"}},{{"sendVoice","parse_mode"},{"HTML","Markdown","MarkdownV2"}},{{"sendAnimation","parse_mode"},{"HTML","Markdown","MarkdownV2"}},
  {{"sendPoll","question_parse_mode"},{"HTML","Markdown","MarkdownV2"}},{{"sendPoll","explanation_parse_mode"},{"HTML","Markdown","MarkdownV2"}}
};
for(const auto& rule:enum_fields)if(rule.first.first==m){auto value=p.find(rule.first.second);if(value!=p.end()&&!rule.second.count(value->second))throw std::invalid_argument("Telegram parameter "+rule.first.second+" has an unsupported enum value");}
// Shared generated-schema field kinds. These conservative name-based rules
// cover parameters reused across methods, without coupling validation to routes.
static const std::set<std::string> json_arrays={"options","results","media","commands","message_ids","suggested_tip_amounts","prices","shipping_options","caption_entities","entities","sticker","stickers","allowed_updates","emoji_list","keywords","results","gifts","user_ids","photo_sizes"};
static const std::set<std::string> json_objects={"reply_markup","reply_parameters","permissions","scope","rights","menu_button","result","button","provider_data","suggested_post_parameters","mask_position","chat_permissions","business_connection_id"};
static const std::set<std::string> integer_fields={"user_id","message_id","sender_chat_id","message_thread_id","direct_messages_topic_id","until_date","cache_time","timeout","limit","offset","length","duration","width","height","max_connections","member_limit","subscription_period","subscription_price","open_period","close_date","expire_date","video_start_timestamp","horizontal_accuracy","live_period","icon_color","star_count","amount","message_effect_id","update_id","starting_at","end_date","last_error_date","pending_update_count","photo_size","photo_width","photo_height","max_tip_amount"};
static const std::set<std::string> float_fields={"latitude","longitude","heading","proximity_alert_radius"};
static const std::set<std::string> string_fields={"text","caption","question","description","title","name","url","ip_address","secret_token","phone_number","first_name","last_name","vcard","file_id","emoji","action","parse_mode","question_parse_mode","explanation_parse_mode","type","sticker_type","format","language_code","next_offset","payload","currency","provider_token","owned_gift_id","gift_id","business_connection_id","callback_query_id","inline_query_id","shipping_query_id","pre_checkout_query_id","invoice_payload","chat_id","business_connection_id","sticker_set_name","custom_emoji_id","icon_custom_emoji_id","web_app_query_id","guest_query_id","widget_query_id","query_id","message_id","text_parse_mode","explanation","chat_join_request_query_id"};
auto json_container=[](const std::string& v,char expected){auto x=trim(v);return !x.empty()&&x.front()==expected;};
for(const auto& kv:p){const auto& key=kv.first;const auto& value=trim(kv.second);if(value.empty())continue;
 if(json_arrays.count(key)&&!complete_json(value,'['))throw std::invalid_argument("Telegram parameter "+key+" must be a valid JSON array");
 if(json_objects.count(key)&&!complete_json(value,'{'))throw std::invalid_argument("Telegram parameter "+key+" must be a valid JSON object");
 if(integer_fields.count(key)){std::size_t n=0;try{(void)std::stoll(value,&n);}catch(...){throw std::invalid_argument("Telegram parameter "+key+" must be an integer");}if(n!=value.size())throw std::invalid_argument("Telegram parameter "+key+" must be an integer");}
 if(float_fields.count(key)){std::size_t n=0;try{const auto v=std::stod(value,&n);if(n!=value.size()||!std::isfinite(v))throw std::invalid_argument("");}catch(...){throw std::invalid_argument("Telegram parameter "+key+" must be numeric");}}
 if(key=="chat_id"||key=="from_chat_id"){bool valid=!value.empty();if(value.front()=='@'){valid=value.size()>1&&std::all_of(value.begin()+1,value.end(),[](unsigned char c){return std::isalnum(c)||c=='_';});}else{std::size_t n=0;try{(void)std::stoll(value,&n);}catch(...){valid=false;}valid=valid&&n==value.size();}if(!valid)throw std::invalid_argument("Telegram parameter "+key+" must be an integer ID or @username");}
 if(string_fields.count(key)&&(json_container(value,'[')||json_container(value,'{')||value=="true"||value=="false"||value=="null"))throw std::invalid_argument("Telegram parameter "+key+" must be a scalar string");
}
static const std::map<std::string,std::set<std::string>> common_enums={
 {"parse_mode",{"HTML","Markdown","MarkdownV2"}}, {"question_parse_mode",{"HTML","Markdown","MarkdownV2"}}, {"explanation_parse_mode",{"HTML","Markdown","MarkdownV2"}},
 {"sticker_type",{"regular","mask","custom_emoji"}}, {"format",{"static","animated","video"}},
 {"type",{"regular","quiz","photo","video","audio","document","custom_emoji","mask"}},
 {"action",{"typing","upload_photo","record_video","upload_video","record_voice","upload_voice","upload_document","choose_sticker","find_location","record_video_note","upload_video_note"}},
 {"emoji",{"🎲","🎯","🏀","⚽","🎰","🏈"}}};
for(const auto& kv:p){auto rule=common_enums.find(kv.first);if(rule!=common_enums.end()&&!rule->second.count(kv.second))throw std::invalid_argument("Telegram parameter "+kv.first+" has an unsupported enum value");}

for(const auto& kv:p)if(kv.second.rfind("file(",0)==0){auto v=trim(kv.second);if(v.size()<7||v.back()!=')'||v.find('\0')!=std::string::npos)throw std::invalid_argument("invalid Telegram file reference");auto inner=trim(v.substr(5,v.size()-6));if(inner.size()>=2&&inner.front()=='"'&&inner.back()=='"')inner=inner.substr(1,inner.size()-2);if(inner.empty())throw std::invalid_argument("empty Telegram file reference");if(inner.rfind("attach://",0)!=0&&inner.rfind("file_id:",0)!=0&&inner.rfind("http://",0)!=0&&inner.rfind("https://",0)!=0&&inner.front()=='/'&&!std::ifstream(inner))throw std::invalid_argument("Telegram local file is not readable");}}
std::string Api::call(const std::string& method, const std::string& form) const {
  auto c = canonical_method(method);
  auto params = parse_form(form);
  validate_method_params(c, params);
  for (const auto& kv : params)
    if (is_file_reference(kv.second))
      resolve_upload_path(config_->upload_root, file_reference_path(kv.second));

  std::string normalized = form;
  bool alias = false;
  // Telegram still accepts the legacy KeyboardButton request_user shape.  The
  // compatibility boundary must normalize nested JSON recursively, including
  // multipart fields, while rejecting an ambiguous object containing both
  // spellings.  This deliberately works on JSON syntax rather than matching
  // raw substrings so strings and nested arrays are handled safely.
  std::function<std::string(const std::string&, std::size_t&)> normalize_json;
  std::function<std::string(const std::string&, std::size_t&)> normalize_string;
  auto skip_json_ws = [](const std::string& value, std::size_t& pos) {
    while (pos < value.size() && std::isspace(static_cast<unsigned char>(value[pos]))) ++pos;
  };
  normalize_string = [&](const std::string& value, std::size_t& pos) {
    if (pos >= value.size() || value[pos] != '\"') throw std::invalid_argument("invalid Telegram JSON string");
    const auto start = pos++;
    bool escaped = false;
    while (pos < value.size()) {
      const char c = value[pos++];
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '\"') return value.substr(start, pos - start);
    }
    throw std::invalid_argument("invalid Telegram JSON string");
  };
  normalize_json = [&](const std::string& value, std::size_t& pos) -> std::string {
    skip_json_ws(value, pos);
    if (pos >= value.size()) throw std::invalid_argument("invalid Telegram JSON value");
    if (value[pos] == '\"') {
      const auto raw = normalize_string(value, pos);
      // Telegram type aliases can occur in nested keyboard button objects.
      if (raw == "\"KeyboardButtonRequestUser\"") { alias = true; return "\"KeyboardButtonRequestUsers\""; }
      return raw;
    }
    if (value[pos] == '{') {
      ++pos; skip_json_ws(value, pos);
      std::string out = "{"; bool first = true; bool legacy_field = false; bool canonical_field = false;
      if (pos < value.size() && value[pos] == '}') { ++pos; return out + "}"; }
      while (true) {
        skip_json_ws(value, pos);
        const auto raw_key = normalize_string(value, pos);
        skip_json_ws(value, pos);
        if (pos >= value.size() || value[pos++] != ':') throw std::invalid_argument("invalid Telegram JSON object");
        const bool is_legacy = raw_key == "\"request_user\"";
        const bool is_canonical = raw_key == "\"request_users\"";
        if (is_legacy) legacy_field = true;
        if (is_canonical) canonical_field = true;
        const auto key = is_legacy ? "\"request_users\"" : raw_key;
        const auto child = normalize_json(value, pos);
        if (!first) out += ",";
        first = false;
        out += key + ":" + child;
        skip_json_ws(value, pos);
        if (pos >= value.size()) throw std::invalid_argument("invalid Telegram JSON object");
        if (value[pos] == '}') { ++pos; break; }
        if (value[pos++] != ',') throw std::invalid_argument("invalid Telegram JSON object");
      }
      if (legacy_field && canonical_field) throw std::invalid_argument("Telegram JSON contains both request_user and request_users");
      if (legacy_field) alias = true;
      return out + "}";
    }
    if (value[pos] == '[') {
      ++pos; skip_json_ws(value, pos); std::string out = "["; bool first = true;
      if (pos < value.size() && value[pos] == ']') { ++pos; return out + "]"; }
      while (true) {
        const auto child = normalize_json(value, pos);
        if (!first) out += ",";
        first = false;
        out += child;
        skip_json_ws(value, pos);
        if (pos >= value.size()) throw std::invalid_argument("invalid Telegram JSON array");
        if (value[pos] == ']') { ++pos; break; }
        if (value[pos++] != ',') throw std::invalid_argument("invalid Telegram JSON array");
      }
      return out + "]";
    }
    const auto start = pos;
    while (pos < value.size() && value[pos] != ',' && value[pos] != ']' && value[pos] != '}' && !std::isspace(static_cast<unsigned char>(value[pos]))) ++pos;
    if (start == pos) throw std::invalid_argument("invalid Telegram JSON value");
    return value.substr(start, pos - start);
  };
  for (auto& kv : params) {
    const auto trimmed = trim(kv.second);
    if ((kv.first == "reply_markup" || kv.first == "button") && !trimmed.empty() && (trimmed.front() == '{' || trimmed.front() == '[')) {
      std::size_t pos = 0;
      const auto value = normalize_json(trimmed, pos);
      skip_json_ws(trimmed, pos);
      if (pos != trimmed.size()) throw std::invalid_argument("invalid Telegram JSON value");
      if (value != trimmed) { kv.second = value; alias = true; }
    }
  }
  if (alias) {
    normalized.clear();
    for (const auto& kv : params) {
      if (!normalized.empty()) normalized += "&";
      normalized += form_field(kv.first, kv.second);
    }
  }

  if(config_->api_retry_attempts>3||config_->api_retry_max_delay_seconds>60)throw std::invalid_argument("API retry attempts must be 0..3 and max delay must be 0..60 seconds");
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if(c=="getUpdates"&&update_mode_==2)throw std::logic_error("Telegram getUpdates cannot be used while a webhook is active; call deleteWebhook first");
    if(c=="setWebhook"&&update_mode_==1)throw std::logic_error("Telegram setWebhook cannot be used after polling on this client; deleteWebhook or reset the client mode first");
  }
  ApiResponse result;
  for(unsigned attempt=0;;++attempt){
    {
      std::unique_lock<std::mutex> lock(state_mutex_);
      if(config_->api_rate_limit_per_second>0){
        const auto interval=std::chrono::nanoseconds(1000000000ULL/config_->api_rate_limit_per_second);
        const auto now=std::chrono::steady_clock::now();
        if(last_call_!=std::chrono::steady_clock::time_point{}&&now-last_call_<interval)
          std::this_thread::sleep_for(interval-(now-last_call_));
        last_call_=std::chrono::steady_clock::now();
      }
    }
    if(response_transport_)result=response_transport_(c,normalized);
    else if(transport_)result.body=transport_(c,normalized);
    else result=telegram_request_response(*config_,c,normalized);

    const bool api_failure=json_top_level_value(result.body,"ok")=="false";
    const auto api_code=static_cast<int>(integer_value(json_top_level_value(result.body,"error_code")));
    const bool http_failure=result.http_status>=400;
    if(result.transport_error.empty()&&!http_failure&&!api_failure)break;

    auto description=json_string(result.body,"description");
    if(description.empty())description=result.transport_error.empty()?
      (http_failure?"HTTP request failed":"Telegram API returned ok=false"):"Telegram transport failed";
    const auto parameters=json_top_level_value(result.body,"parameters");
    const auto retry_after=integer_value(json_top_level_value(parameters,"retry_after"));
    const auto migrate_to=integer_value(json_top_level_value(parameters,"migrate_to_chat_id"));
    const bool too_many=api_code==429||result.http_status==429;
    auto delay=retry_after>0?retry_after:retry_after_header(result.headers);
    if(too_many&&safe_retry_method(c)&&attempt<config_->api_retry_attempts&&delay>0&&
       delay<=static_cast<std::int64_t>(config_->api_retry_max_delay_seconds)){
      std::this_thread::sleep_for(std::chrono::seconds(delay));
      continue;
    }
    throw Error(c,api_code,retry_after,migrate_to,std::move(description),result.http_status,
                std::move(result.headers),std::move(result.transport_error));
  }
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if(c=="getUpdates")update_mode_=1;
    else if(c=="setWebhook")update_mode_=2;
    else if(c=="deleteWebhook")update_mode_=0;
  }
  return result.body;
}
std::string Api::sendMessage(const std::string& id,const std::string& text)const{return call("sendMessage","chat_id="+url_encode(id)+"&text="+url_encode(text));}
std::string Api::send_message(const std::string& id,const std::string& text)const{return sendMessage(id,text);}
std::string Api::send(const std::string& id,const std::string& text)const{return sendMessage(id,text);}
std::string Api::send_text(const std::string& id,const std::string& text,const MessageOptions& o)const{auto r=call("sendMessage",add_options(form_field("chat_id",id)+"&"+form_field("text",text),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())call("pinChatMessage",form_field("chat_id",id)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Api::send_photo(const std::string& id,const std::string& photo,const std::string& caption,const MessageOptions& o)const{auto f=form_field("chat_id",id)+"&"+form_field("photo",media_value(photo,config_->upload_root));if(!caption.empty())f+="&"+form_field("caption",caption);auto r=call("sendPhoto",add_options(std::move(f),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())call("pinChatMessage",form_field("chat_id",id)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Api::send_document(const std::string& id,const std::string& doc,const std::string& caption,const MessageOptions& o)const{auto f=form_field("chat_id",id)+"&"+form_field("document",media_value(doc,config_->upload_root));if(!caption.empty())f+="&"+form_field("caption",caption);auto r=call("sendDocument",add_options(std::move(f),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())call("pinChatMessage",form_field("chat_id",id)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Api::send_video(const std::string& id,const std::string& video,const std::string& caption,const MessageOptions& o)const{auto f=form_field("chat_id",id)+"&"+form_field("video",media_value(video,config_->upload_root));if(!caption.empty())f+="&"+form_field("caption",caption);auto r=call("sendVideo",add_options(std::move(f),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())call("pinChatMessage",form_field("chat_id",id)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Api::send_audio(const std::string& id,const std::string& audio,const std::string& caption,const MessageOptions& o)const{auto f=form_field("chat_id",id)+"&"+form_field("audio",media_value(audio,config_->upload_root));if(!caption.empty())f+="&"+form_field("caption",caption);auto r=call("sendAudio",add_options(std::move(f),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())call("pinChatMessage",form_field("chat_id",id)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Api::send_voice(const std::string& id,const std::string& voice,const std::string& caption,const MessageOptions& o)const{auto f=form_field("chat_id",id)+"&"+form_field("voice",media_value(voice,config_->upload_root));if(!caption.empty())f+="&"+form_field("caption",caption);auto r=call("sendVoice",add_options(std::move(f),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())call("pinChatMessage",form_field("chat_id",id)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Api::send_location(const std::string& id,double lat,double lon,const MessageOptions& options)const{std::ostringstream a,b;a.precision(10);b.precision(10);a<<lat;b<<lon;auto form=form_field("chat_id",id)+"&latitude="+a.str()+"&longitude="+b.str();if(options.disable_notification)form+="&disable_notification="+std::string(*options.disable_notification?"true":"false");return call("sendLocation",form);}
std::string Api::send_poll(const std::string& id,const std::string& q,const std::vector<std::string>& opts,const MessageOptions& message_options)const{std::string j="[";for(std::size_t i=0;i<opts.size();++i){if(i)j+=",";j+="\""+json_escape(opts[i])+"\"";}j+="]";auto form=form_field("chat_id",id)+"&"+form_field("question",q)+"&"+form_field("options",j);if(!message_options.parse_mode.empty()){if(message_options.parse_mode!="HTML"&&message_options.parse_mode!="Markdown"&&message_options.parse_mode!="MarkdownV2")throw std::invalid_argument("parse mode must be HTML, Markdown, or MarkdownV2");form+="&"+form_field("question_parse_mode",message_options.parse_mode);}if(message_options.disable_notification)form+="&disable_notification="+std::string(*message_options.disable_notification?"true":"false");return call("sendPoll",form);}
std::string Api::send_keyboard(const std::string& id,const std::string& text,const std::vector<InlineButton>& buttons,const MessageOptions& o)const{std::string j="{\"inline_keyboard\":[[";for(std::size_t i=0;i<buttons.size();++i){if(i)j+=",";j+="{\"text\":\""+json_escape(buttons[i].text)+"\",\"callback_data\":\""+json_escape(buttons[i].callback_data)+"\"}";}j+="]]}";auto f=form_field("chat_id",id)+"&"+form_field("text",text)+"&"+form_field("reply_markup",j);auto r=call("sendMessage",add_options(std::move(f),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())call("pinChatMessage",form_field("chat_id",id)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Api::send_album(const std::string& id,const std::vector<MediaItem>& items,const MessageOptions& options)const{std::string j="[",uploads;for(std::size_t i=0;i<items.size();++i){if(i)j+=",";std::string media=items[i].media;const auto upload=media_value(media,config_->upload_root);if(is_file_reference(upload)){const auto path=file_reference_path(upload);media="attach://media"+std::to_string(i);uploads+="&"+form_field("media"+std::to_string(i),"file(\""+path+"\")");}j+="{\"type\":\""+json_escape(items[i].type)+"\",\"media\":\""+json_escape(media)+"\"";if(!items[i].caption.empty())j+=",\"caption\":\""+json_escape(items[i].caption)+"\"";j+="}";}j+="]";auto form=form_field("chat_id",id)+"&"+form_field("media",j)+uploads;if(options.disable_notification)form+="&disable_notification="+std::string(*options.disable_notification?"true":"false");return call("sendMediaGroup",form);}
std::string Api::edit_text(const std::string& text,const std::string& chat,std::int64_t mid,const MessageOptions& o)const{return call("editMessageText",add_options(form_field("text",text)+"&"+form_field("chat_id",chat)+"&message_id="+std::to_string(mid),o));}
std::string Api::edit_text(const std::string& text,std::int64_t mid,const std::string& chat,const MessageOptions& o)const{return edit_text(text,chat,mid,o);}
void Api::set_transport(ApiTransport t){transport_=std::move(t);}
void Api::reset_update_mode(){std::lock_guard<std::mutex> lock(state_mutex_);update_mode_=0;}
Context::Context(const Update& u,Api& a,std::string id,const Schema* schema):update_(u),api_(a),text_(update_text(u.payload)),chat_id_(id.empty()?extract_chat_id(u.payload):std::move(id)),schema_(schema){if(text_.empty()&&!message_update_type(update_type(u.payload)))text_=event_payload(u.payload);}
std::string Context::reply(const std::string& text)const{auto id=placeholder("message_id");auto form=form_field("chat_id",chat_id_)+"&"+form_field("text",expand(text));if(!id.empty())form+="&"+form_field("reply_parameters","{\"message_id\":"+id+"}");return api_.call("sendMessage",form);}
std::string Context::send(const std::string& text)const{return api_.send(chat_id_,text);}
std::string Context::send(const std::string& text,const MessageOptions& o)const{return api_.send_text(chat_id_,text,o);}std::string Context::send_keyboard(const std::string& text,const std::vector<InlineButton>& buttons,const MessageOptions& o)const{return api_.send_keyboard(chat_id_,text,buttons,o);}
std::string Context::reply(const std::string& text,const MessageOptions& o)const{auto id=placeholder("message_id");auto f=form_field("chat_id",chat_id_)+"&"+form_field("text",expand(text));if(!id.empty())f+="&"+form_field("reply_parameters","{\"message_id\":"+id+"}");auto r=api_.call("sendMessage",add_options(std::move(f),o));if(o.pin){auto mid=json_string(r,"message_id");if(!mid.empty())api_.call("pinChatMessage",form_field("chat_id",chat_id_)+"&"+form_field("message_id",mid)+(o.disable_notification&&*o.disable_notification?"&disable_notification=true":""));}return r;}
std::string Context::forward()const{auto msg=placeholder("message_id");auto from=extract_chat_id(update_.payload);if(msg.empty()||from.empty()||chat_id_.empty())throw std::invalid_argument("forward requires an update with message_id and chat_id");return api_.call("forwardMessage",form_field("chat_id",chat_id_)+"&"+form_field("from_chat_id",from)+"&"+form_field("message_id",msg));}
std::string Context::copy()const{auto msg=placeholder("message_id");auto from=extract_chat_id(update_.payload);if(msg.empty()||from.empty()||chat_id_.empty())throw std::invalid_argument("copy requires an update with message_id and chat_id");return api_.call("copyMessage",form_field("chat_id",chat_id_)+"&"+form_field("from_chat_id",from)+"&"+form_field("message_id",msg));}
std::string Context::photo(const std::string& caption,const std::string& media,const MessageOptions& o)const{return api_.send_photo(chat_id_,media,caption,o);}
std::string Context::document(const std::string& caption,const std::string& media,const MessageOptions& o)const{return api_.send_document(chat_id_,media,caption,o);}
std::string Context::location(double latitude,double longitude,const MessageOptions& options)const{return api_.send_location(chat_id_,latitude,longitude,options);}
std::string Context::poll(const std::string& question,const std::vector<std::string>& options)const{return api_.send_poll(chat_id_,question,options);}
std::string Context::album(const std::vector<MediaItem>& items,const MessageOptions& options)const{return api_.send_album(chat_id_,items,options);}
std::string Context::edit(const std::string& text,const std::string& first,const std::string& second,const MessageOptions& o)const{
  if(second.empty())return api_.call("editMessageText",add_options(form_field("text",text)+"&"+form_field("inline_message_id",first),o));
  auto positive=[](const std::string& s){try{std::size_t n=0;auto v=std::stoll(s,&n);return n==s.size()&&v>0;}catch(...){return false;}};
  if(positive(first)&&positive(second)){const auto a=std::stoll(first),b=std::stoll(second);return a>b?api_.edit_text(text,first,b,o):api_.edit_text(text,second,a,o);}
  if(positive(first)&&second.size()>1&&second.front()=='@')return api_.edit_text(text,std::stoll(first),second,o);
  if(positive(second))return api_.edit_text(text,first,std::stoll(second),o);
  throw std::invalid_argument("edit requires chat_id and message_id, or an inline message ID");
}
std::string Context::action(const std::string& action_route,const std::vector<std::string>& values)const{
  std::string route=action_route;if(!route.empty()&&route.front()=='/')route.erase(route.begin());
  std::vector<std::string> expanded_values;expanded_values.reserve(values.size());for(const auto& value:values)expanded_values.push_back(expand(value));
  auto split=[](const std::string& input){std::vector<std::string> out;std::string item;bool quoted=false,escape=false;for(char c:input){if(escape){item+=c;escape=false;continue;}if(c=='\\'&&quoted){escape=true;continue;}if(c=='"'){quoted=!quoted;continue;}if(c==','&&!quoted){auto v=trim(item);if(!v.empty())out.push_back(v);item.clear();}else item+=c;}auto v=trim(item);if(!v.empty())out.push_back(v);return out;};
  auto method_for_route=[&]() -> const Schema::Method* {
    if(!schema_)return nullptr;
    static const std::map<std::string,std::string> preferred={
      {"sendMessage","send"},{"sendPhoto","photo"},{"sendDocument","document"},
      {"sendLocation","location"},{"sendPoll","poll"},{"editMessageText","edit"},
      {"sendMediaGroup","album"},{"forwardMessage","forward"},{"copyMessage","copy"},
      {"getUpdates","updates"},{"setWebhook","webhook"},{"deleteWebhook","off"},
      {"banChatMember","ban"},{"getChatMemberCount","count"}
    };
    static const std::set<std::string> action_prefixes={
      "add","answer","approve","ban","close","convert","copy","create","decline",
      "delete","edit","export","forward","get","gift","hide","leave","log","open",
      "pin","post","promote","read","refund","remove","reopen","replace","repost",
      "restrict","revoke","save","send","set","stop","transfer","unban","unhide",
      "unpin","upgrade","upload","verify"
    };
    std::map<std::string,std::string> candidates;
    std::map<std::string,std::size_t> counts;
    for(const auto& item:schema_->methods()){
      if(item.first=="answerCallbackQuery"||item.first=="answerInlineQuery")continue;
      std::string full;bool previous_lower_or_digit=false;
      for(char c:item.first){
        if(std::isupper(static_cast<unsigned char>(c))){if(previous_lower_or_digit)full+='-';full+=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));previous_lower_or_digit=false;}
        else{full+=c;previous_lower_or_digit=std::islower(static_cast<unsigned char>(c))||std::isdigit(static_cast<unsigned char>(c));}
      }
      auto forced=preferred.find(item.first);std::string candidate;
      if(forced!=preferred.end())candidate=forced->second;
      else{
        const auto separator=full.find('-');std::size_t prefix_length=0;
        while(prefix_length<item.first.size()&&item.first[prefix_length]>='a'&&item.first[prefix_length]<='z')++prefix_length;
        if(separator!=std::string::npos&&separator+1<full.size()&&action_prefixes.count(full.substr(0,separator))&&prefix_length)candidate=full.substr(separator+1);
        else candidate=full;
      }
      candidates[item.first]=candidate;++counts[candidate];
    }
    for(const auto& item:candidates){
      const auto forced=preferred.find(item.first);
      const auto canonical=forced!=preferred.end()||counts[item.second]==1?item.second:[&]{
        std::string full;bool previous_lower_or_digit=false;
        for(char c:item.first){if(std::isupper(static_cast<unsigned char>(c))){if(previous_lower_or_digit)full+='-';full+=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));previous_lower_or_digit=false;}else{full+=c;previous_lower_or_digit=std::islower(static_cast<unsigned char>(c))||std::isdigit(static_cast<unsigned char>(c));}}
        return full;
      }();
      if(canonical==route)return schema_->method(item.first);
    }
    return nullptr;
  };
  const Schema::Method* schema_method=method_for_route();
  if(!schema_method&&schema_&&route=="location")schema_method=schema_->method("sendLocation");
  if(!schema_method&&schema_&&route=="album")schema_method=schema_->method("sendMediaGroup");
  const bool message_shortcut=route=="text"||route=="send"||route=="pin"||route=="help"||route=="reply";
  std::size_t primary_count=message_shortcut?1:0;
  if(route=="photo"||route=="document"||route=="video"||route=="audio"||route=="voice"||route=="location"||route=="poll")primary_count=2;
  else if(route=="album")primary_count=1;
  else if(route=="edit")primary_count=3;
  else if(schema_method){for(const auto& field:schema_method->fields)if(field.required&&field.name!="chat_id")++primary_count;}
  MessageOptions options;std::vector<std::string> args;bool pin=false;
  std::map<std::string,std::string> compact_options;
  auto has_field=[&](const std::string& name){return schema_method&&std::any_of(schema_method->fields.begin(),schema_method->fields.end(),[&](const Schema::Field& field){return field.name==name;});};
  for(std::size_t value_index=0;value_index<expanded_values.size();++value_index){
    const auto& value=expanded_values[value_index];
    std::string modifier=value;
    std::transform(modifier.begin(),modifier.end(),modifier.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    const bool builtin_modifier=value_index>=primary_count&&(message_shortcut||route=="poll"||route=="photo"||route=="document"||route=="video"||route=="audio"||route=="voice"||route=="edit");
    std::string compact_field,compact_value;
    if(modifier=="html"||modifier=="markdown"||modifier=="markdownv2"){
      const std::string parse_field=(route=="poll"?"question_parse_mode":"parse_mode");
      if(builtin_modifier) {compact_field=parse_field;compact_value=modifier=="html"?"HTML":modifier=="markdown"?"Markdown":"MarkdownV2";}
      else if(value_index>=primary_count){const std::string candidate=has_field("parse_mode")?"parse_mode":has_field("question_parse_mode")?"question_parse_mode":"";if(!candidate.empty()){compact_field=candidate;compact_value=modifier=="html"?"HTML":modifier=="markdown"?"Markdown":"MarkdownV2";}}
    } else if(modifier=="mute"||modifier=="silent"||modifier=="quiet"||modifier=="unmute"||modifier=="notify"){
      if(builtin_modifier|| (value_index>=primary_count&&has_field("disable_notification"))){compact_field="disable_notification";compact_value=(modifier=="mute"||modifier=="silent"||modifier=="quiet")?"true":"false";}
    } else if(modifier=="pin"&&builtin_modifier){pin=true;continue;}
    if(!compact_field.empty()){
      compact_options[compact_field]=compact_value;
      if(compact_field=="parse_mode")options.parse_mode=compact_value;
      if(compact_field=="question_parse_mode")options.parse_mode=compact_value;
      if(compact_field=="disable_notification")options.disable_notification=compact_value=="true";
    }else args.push_back(value);
  }
  auto required=[&](std::size_t n){if(args.size()<n)throw std::invalid_argument("not enough positional values for /"+route);};
  options.pin=pin;
  if(route=="text"){required(1);return reply(args.front(),options);}
  if(route=="send"||route=="pin"||route=="help"){
    required(1);if(args.size()>1&&args[1].size()>=2&&args[1].front()=='['&&args[1].back()==']'){
      auto atom=[](const std::string& raw){auto value=trim(raw);if(value.size()<2||value.front()!='"'||value.back()!='"')return value;std::string decoded;for(std::size_t i=1;i+1<value.size();++i){if(value[i]=='\\'&&i+2<value.size())++i;decoded+=value[i];}return decoded;};
      std::vector<std::string> items;const auto input=args[1].substr(1,args[1].size()-2);std::size_t start=0;bool quoted=false,escaped=false;
      for(std::size_t i=0;i<input.size();++i){const char c=input[i];if(quoted){if(escaped)escaped=false;else if(c=='\\')escaped=true;else if(c=='"')quoted=false;}else if(c=='"')quoted=true;else if(c==','){items.push_back(trim(input.substr(start,i-start)));start=i+1;}}
      items.push_back(trim(input.substr(start)));std::vector<InlineButton> buttons;
      for(const auto& item:items){quoted=false;escaped=false;std::size_t colon=std::string::npos;for(std::size_t i=0;i<item.size();++i){const char c=item[i];if(quoted){if(escaped)escaped=false;else if(c=='\\')escaped=true;else if(c=='"')quoted=false;}else if(c=='"')quoted=true;else if(c==':'){colon=i;break;}}if(colon==std::string::npos)throw std::invalid_argument("keyboard items use label:callback_data");auto label=atom(item.substr(0,colon)),callback=atom(item.substr(colon+1));if(label.empty()||callback.empty())throw std::invalid_argument("keyboard labels and callback_data must not be empty");buttons.push_back({std::move(label),std::move(callback)});}
      return send_keyboard(args[0],buttons,options);
    }if(route=="pin")options.pin=true;return send(args[0],options);
  }
  if(route=="reply"){required(1);return reply(args[0],options);}
  if(route=="forward"){return forward();}if(route=="copy"){return copy();}
  if(route=="photo"||route=="document"){
    required(1);const std::string caption=args.size()>1?args[0]:std::string{},media=args.size()>1?args[1]:args[0];
    if(args.size()>1){const auto& first=args[0];const std::filesystem::path candidate(first);if(first.rfind("http://",0)==0||first.rfind("https://",0)==0||first.rfind("attach://",0)==0||first.rfind("file_id:",0)==0||candidate.is_absolute()||candidate.has_parent_path()||candidate.has_extension()||first.rfind(".",0)==0)throw std::invalid_argument("media shortcuts require caption before media");}
    return route=="photo"?photo(caption,media,options):document(caption,media,options);
  }
  if(route=="video"||route=="audio"||route=="voice"){
    required(1);const std::string caption=args.size()>1?args[0]:std::string{},media=args.size()>1?args[1]:args[0];
    if(args.size()>1){const auto& first=args[0];const std::filesystem::path candidate(first);if(first.rfind("http://",0)==0||first.rfind("https://",0)==0||first.rfind("attach://",0)==0||first.rfind("file_id:",0)==0||candidate.is_absolute()||candidate.has_parent_path()||candidate.has_extension()||first.rfind(".",0)==0)throw std::invalid_argument("media shortcuts require caption before media");}
    if(route=="video")return api_.send_video(chat_id_,media,caption,options);
    if(route=="audio")return api_.send_audio(chat_id_,media,caption,options);
    return api_.send_voice(chat_id_,media,caption,options);
  }
  if(route=="location"){required(2);auto number=[](const std::string& s){std::size_t n=0;double v=0;try{v=std::stod(s,&n);}catch(...){throw std::invalid_argument("location requires numeric latitude and longitude");}if(n!=s.size())throw std::invalid_argument("location requires numeric latitude and longitude");return v;};return location(number(args[0]),number(args[1]),options);}
  if(route=="poll"){required(2);auto labels=args[1];if(labels.size()>=2&&labels.front()=='['&&labels.back()==']')labels=labels.substr(1,labels.size()-2);return api_.send_poll(chat_id_,args[0],split(labels),options);}
  if(route=="album"){
    required(1);auto list=args[0];if(list.size()>=2&&list.front()=='['&&list.back()==']')list=list.substr(1,list.size()-2);std::vector<MediaItem> media;for(auto& v:split(list)){auto colon=v.find(':');if(colon==std::string::npos)throw std::invalid_argument("album items use type:media");auto value=trim(v.substr(colon+1));auto caption_at=value.find_first_of(" \t");auto item_media=caption_at==std::string::npos?value:value.substr(0,caption_at);auto caption=caption_at==std::string::npos?std::string{}:trim(value.substr(caption_at+1));media.push_back({v.substr(0,colon),item_media,caption});}return album(media,options);
  }
  if(route=="edit"){required(2);return edit(args[0],args[1],args.size()>2?args[2]:std::string{},options);}
  if(route=="updates")return api_.call("getUpdates");
  if(route=="webhook"){required(1);return api_.call("setWebhook",form_field("url",args[0]));}
  if(route=="off")return api_.call("deleteWebhook");
  if(route=="ban"){required(1);return api_.call("banChatMember",form_field("chat_id",chat_id_)+"&"+form_field("user_id",args[0]));}
  if(route=="count"){auto target=args.empty()?chat_id_:args[0];return api_.call("getChatMemberCount",form_field("chat_id",target));}
  if(route=="callback_query"){required(1);auto id=placeholder("callback_query_id");if(id.empty())throw std::invalid_argument("callback_query action requires a callback query update");auto form=form_field("callback_query_id",id)+"&"+form_field("text",args[0]);const bool alert=std::any_of(args.begin(),args.end(),[](std::string value){std::transform(value.begin(),value.end(),value.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});return value=="alert";});if(alert)form+="&show_alert=true";return api_.call("answerCallbackQuery",form);}
  if(route=="inline_query"){auto id=placeholder("inline_query_id");if(id.empty())throw std::invalid_argument("inline_query action requires an inline query update");const auto result=args.empty()?std::string("[]"):args[0];return api_.call("answerInlineQuery",form_field("inline_query_id",id)+"&"+form_field("results",result));}
  // Prefer upstream field ordering for generic API aliases. Hand-written
  // shortcuts above keep their documented lazygram argument overrides.
  if(schema_method){std::string form;std::size_t index=0;for(std::size_t i=0;i<schema_method->fields.size();++i){const auto& field=schema_method->fields[i];std::string value;const auto compact=compact_options.find(field.name);if(compact!=compact_options.end())value=compact->second;else if(field.name=="chat_id"&&!chat_id_.empty())value=chat_id_;else{std::size_t required_after=0;for(std::size_t j=i+1;j<schema_method->fields.size();++j)if(schema_method->fields[j].required&&schema_method->fields[j].name!="chat_id")++required_after;if(index<args.size()&&(field.required||args.size()-index>required_after))value=args[index++];}if(field.required&&value.empty())throw std::invalid_argument("not enough positional values for /"+route+" (missing "+field.name+")");if(!value.empty())form+=(form.empty()?"":"&")+form_field(field.name,value);}if(index!=args.size())throw std::invalid_argument("too many positional values for /"+route);return api_.call(schema_method->name,form);}
  // Generated-schema positional profiles for catalog routes outside the
  // hand-written shortcuts above. The table is intentionally local and
  // bounded: normal parsing never fetches a schema or executes arbitrary
  // method metadata. A context chat_id is inferred for chat-bound methods,
  // while all remaining values follow the generated parameter order.
  struct GeneratedArg { const char* name; bool required; bool context_chat; };
  struct GeneratedRoute { const char* method; std::vector<GeneratedArg> args; };
  static const std::map<std::string,GeneratedRoute> generated = {
    {"contact", {"sendContact", {{"chat_id", true, true}, {"phone_number", true, false}, {"first_name", true, false}, {"last_name", false, false}, {"vcard", false, false}}}},
    {"dice", {"sendDice", {{"chat_id", true, true}, {"emoji", false, false}}}},
    {"create-forum-topic", {"createForumTopic", {{"chat_id", true, true}, {"name", true, false}, {"icon_color", false, false}, {"icon_custom_emoji_id", false, false}}}},
    {"chat-description", {"setChatDescription", {{"chat_id", true, true}, {"description", false, false}}}},
    {"chat-action", {"sendChatAction", {{"chat_id", true, true}, {"action", true, false}}}},
    {"get-chat", {"getChat", {{"chat_id", true, true}}}},
    {"get-chat-member", {"getChatMember", {{"chat_id", true, true}, {"user_id", true, false}}}},
    {"get-chat-member-count", {"getChatMemberCount", {{"chat_id", true, true}}}},
    {"ban-chat-sender-chat", {"banChatSenderChat", {{"chat_id", true, true}, {"sender_chat_id", true, false}}}},
    {"unban-chat-sender-chat", {"unbanChatSenderChat", {{"chat_id", true, true}, {"sender_chat_id", true, false}}}},
    {"delete-messages", {"deleteMessages", {{"chat_id", true, true}, {"message_ids", true, false}}}},
    {"delete-chat-photo", {"deleteChatPhoto", {{"chat_id", true, true}}}},
    {"chat-administrators", {"getChatAdministrators", {{"chat_id", true, true}}}},
    {"chat-title", {"setChatTitle", {{"chat_id", true, true}, {"title", true, false}}}},
    {"chat-description", {"setChatDescription", {{"chat_id", true, true}, {"description", true, false}}}},
    {"leave-chat", {"leaveChat", {{"chat_id", true, true}}}},
    {"stop-poll", {"stopPoll", {{"chat_id", true, true}, {"message_id", true, false}, {"reply_markup", false, false}}}},
    {"delete-message-reaction", {"deleteMessageReaction", {{"chat_id", true, true}, {"message_id", true, false}, {"user_id", false, false}}}},
    {"user-chat-boosts", {"getUserChatBoosts", {{"user_id", true, false}}}},
    {"my-name", {"setMyName", {{"name", true, false}, {"language_code", false, false}}}},
    {"my-description", {"setMyDescription", {{"description", true, false}, {"language_code", false, false}}}},
    {"my-short-description", {"setMyShortDescription", {{"short_description", true, false}, {"language_code", false, false}}}},
    {"me", {"getMe", {}}},
    {"webhook-info", {"getWebhookInfo", {}}},
    {"file", {"getFile", {{"file_id", true, false}}}},
    {"get-sticker-set", {"getStickerSet", {{"name", true, false}}}},
    {"sticker-set-title", {"setStickerSetTitle", {{"name", true, false}, {"title", true, false}}}},
    {"copy-messages", {"copyMessages", {{"chat_id", true, true}, {"from_chat_id", true, false}, {"message_ids", true, false}}}},
    {"forward-messages", {"forwardMessages", {{"chat_id", true, true}, {"from_chat_id", true, false}, {"message_ids", true, false}}}},
    {"send-gift", {"sendGift", {{"user_id", true, false}, {"gift_id", true, false}, {"pay_for_upgrade", false, false}, {"text", false, false}}}},
    {"delete-message", {"deleteMessage", {{"chat_id", true, true}, {"message_id", true, false}}}},
    {"pin-chat-message", {"pinChatMessage", {{"chat_id", true, true}, {"message_id", true, false}, {"disable_notification", false, false}}}},
    {"unpin-chat-message", {"unpinChatMessage", {{"chat_id", true, true}, {"message_id", false, false}}}},
    {"unpin-all-chat-messages", {"unpinAllChatMessages", {{"chat_id", true, true}}}},
    {"unban-chat-member", {"unbanChatMember", {{"chat_id", true, true}, {"user_id", true, false}, {"only_if_banned", false, false}}}},
    {"restrict-chat-member", {"restrictChatMember", {{"chat_id", true, true}, {"user_id", true, false}, {"permissions", true, false}, {"use_independent_chat_permissions", false, false}, {"until_date", false, false}}}},
    {"promote-chat-member", {"promoteChatMember", {{"chat_id", true, true}, {"user_id", true, false}, {"is_anonymous", false, false}, {"can_manage_chat", false, false}, {"can_delete_messages", false, false}, {"can_manage_video_chats", false, false}, {"can_restrict_members", false, false}, {"can_promote_members", false, false}, {"can_change_info", false, false}, {"can_invite_users", false, false}, {"can_post_stories", false, false}, {"can_edit_stories", false, false}, {"can_delete_stories", false, false}, {"can_post_messages", false, false}, {"can_edit_messages", false, false}, {"can_pin_messages", false, false}, {"can_manage_topics", false, false}}}},
    {"set-chat-permissions", {"setChatPermissions", {{"chat_id", true, true}, {"permissions", true, false}, {"use_independent_chat_permissions", false, false}}}},
    {"set-chat-sticker-set", {"setChatStickerSet", {{"chat_id", true, true}, {"sticker_set_name", true, false}}}},
    {"delete-chat-sticker-set", {"deleteChatStickerSet", {{"chat_id", true, true}}}},
    {"get-chat-menu-button", {"getChatMenuButton", {{"chat_id", false, true}}}},
    {"set-chat-menu-button", {"setChatMenuButton", {{"chat_id", false, true}, {"menu_button", false, false}}}},
    {"get-my-commands", {"getMyCommands", {{"scope", false, false}, {"language_code", false, false}}}},
    {"delete-my-commands", {"deleteMyCommands", {{"scope", false, false}, {"language_code", false, false}}}},
    {"set-my-default-administrator-rights", {"setMyDefaultAdministratorRights", {{"rights", false, false}, {"for_channels", false, false}}}},
    {"get-my-default-administrator-rights", {"getMyDefaultAdministratorRights", {{"for_channels", false, false}}}},
#include "api_positional_routes.inc"
  };
  auto generated_route = generated.find(route);
  if (generated_route != generated.end()) {
    std::string form;
    std::size_t value_index = 0;
    for (std::size_t field_index = 0; field_index < generated_route->second.args.size(); ++field_index) {
      const auto& field = generated_route->second.args[field_index];
      std::string value;
      if (field.context_chat) {
        value = chat_id_;
        if (value.empty() && field.required) throw std::invalid_argument("/"+route+" requires a chat_id in the update context");
      } else if (field.required && value_index < args.size()) {
        value = args[value_index++];
      } else if (field.required) {
        throw std::invalid_argument("not enough positional values for /"+route+" (missing "+field.name+")");
      } else {
        std::size_t required_after = 0;
        for (std::size_t next = field_index + 1; next < generated_route->second.args.size(); ++next) {
          const auto& later = generated_route->second.args[next];
          if (later.required && !later.context_chat) ++required_after;
        }
        if (args.size() - value_index > required_after) value = args[value_index++];
      }
      if (field.required && value.empty()) {
        throw std::invalid_argument("not enough positional values for /"+route+" (missing "+field.name+")");
      }
      if (!value.empty()) form += (form.empty() ? "" : "&") + form_field(field.name, value);
    }
    if (value_index != args.size()) throw std::invalid_argument("too many positional values for /"+route);
    return api_.call(generated_route->second.method, form);
  }
  throw std::invalid_argument("unknown compact native action /"+route);
}
std::string Context::placeholder(const std::string& name)const{if(name=="text")return text_;if(name=="chat_id")return chat_id_;if(name=="update_id")return json_string(update_.payload,"update_id").empty()?std::to_string(update_.id):json_string(update_.payload,"update_id");auto kind=update_type(update_.payload),e=event_object(update_.payload,kind);if(name=="callback_query_id"||name=="inline_query_id"||name=="shipping_query_id"||name=="pre_checkout_query_id"){auto prefix=name.substr(0,name.size()-3);return json_string(event_object(update_.payload,prefix),"id");}if(name=="message_id"){auto v=json_string(e,name);if(!v.empty())return v;auto m=e.find("\"message\"");return m==std::string::npos?std::string{}:json_string(e.substr(m),name);}if(name=="event_id")return json_string(e,"id");if(name=="data"||name=="query"||name=="invoice_payload"||name=="user_id"||name=="id"){auto v=json_string(e,name);if(!v.empty())return v;if(name=="user_id"){auto f=e.find("\"from\"");if(f!=std::string::npos)return json_string(e.substr(f),"id");auto u=e.find("\"user\"");if(u!=std::string::npos)return json_string(e.substr(u),"id");}return {};}if(name.size()>3&&name.substr(name.size()-3)=="_id"){auto prefix=name.substr(0,name.size()-3);return json_string(event_object(update_.payload,prefix),"id");}return {};}

std::string Context::expand(const std::string& templ)const{std::string out;for(std::size_t p=0;p<templ.size();){if(templ[p]=='{'){auto e=templ.find('}',p+1);if(e!=std::string::npos){const auto name=templ.substr(p+1,e-p-1);const bool identifier=!name.empty()&&std::all_of(name.begin(),name.end(),[](unsigned char c){return std::isalnum(c)||c=='_';});if(identifier){const auto v=placeholder(name);if(v.empty()&&!empty_placeholder_present(update_,name))throw std::invalid_argument("placeholder is not present in update: {"+name+"}");out+=v;p=e+1;continue;}}}out+=templ[p++];}return out;}
std::string Context::call(const std::string& method,const std::string& form)const{return api_.call(method,form);}

bool Schema::fetch(const std::string& url,std::string* error){
  auto fail=[&](const std::string& why){if(error)*error=why;return false;};
  if(url.empty())return fail("schema URL must not be empty");
  std::string cmd="curl --fail --silent --show-error --location --max-time 20 "+shell_quote(url);
  FILE* pipe=popen(cmd.c_str(),"r");if(!pipe)return fail("curl is unavailable");
  std::string body;char buf[4096];while(fgets(buf,sizeof(buf),pipe)){body+=buf;if(body.size()>32*1024*1024){pclose(pipe);return fail("remote schema exceeds 32 MiB limit");}}
  const int rc=pclose(pipe);if(rc!=0||body.empty())return fail("remote schema fetch failed");
  if(!complete_json(body,'{'))return fail("remote schema is not a complete JSON object");
  if(json_top_level_value(body,"version").empty())return fail("remote schema has no version");
  const auto methods=json_top_level_value(body,"methods");
  if(methods.size()<3||methods.front()!='{')return fail("remote schema methods must be an object");
  std::map<std::string,Method> parsed;std::size_t p=1;
  auto skip=[&](std::size_t& i){while(i<methods.size()&&std::isspace(static_cast<unsigned char>(methods[i])))++i;};
  while(p<methods.size()){
    skip(p);if(p<methods.size()&&methods[p]=='}')break;if(p>=methods.size()||methods[p++]!='"')return fail("malformed method key");
    std::string key;while(p<methods.size()&&methods[p]!='"'){if(methods[p]=='\\'&&p+1<methods.size())++p;key+=methods[p++];}if(p>=methods.size())return fail("malformed method key");++p;skip(p);if(p>=methods.size()||methods[p++]!=':')return fail("malformed method entry");skip(p);
    const auto begin=p;std::vector<char> close;if(p>=methods.size()||methods[p]!='{')return fail("method entry must be an object");close.push_back('}');++p;bool quote=false,escape=false;
    for(;p<methods.size()&&!close.empty();++p){char c=methods[p];if(quote){if(escape)escape=false;else if(c=='\\')escape=true;else if(c=='"')quote=false;continue;}if(c=='"'){quote=true;continue;}if(c=='{')close.push_back('}');else if(c=='[')close.push_back(']');else if(c=='}'||c==']'){if(close.back()!=c)return fail("malformed method object");close.pop_back();}}
    if(!close.empty()) return fail("unterminated method object");
    const auto obj=methods.substr(begin,p-begin);auto name=key;
    if(name.empty()||name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")!=std::string::npos)return fail("invalid method name in schema");
    Method method;method.name=name;
    auto fp=obj.find("\"fields\"");if(fp!=std::string::npos){auto colon=obj.find(':',fp);auto a=colon==std::string::npos?std::string::npos:obj.find_first_not_of(" \t\r\n",colon+1);if(a==std::string::npos)return fail("invalid method fields");if(obj.compare(a,4,"null")==0){}else {if(obj[a]!='[')return fail("method fields must be an array or null");std::size_t e=a;int depth=0;bool q=false,esc=false;for(;e<obj.size();++e){char c=obj[e];if(q){if(esc)esc=false;else if(c=='\\')esc=true;else if(c=='"')q=false;continue;}if(c=='"'){q=true;continue;}if(c=='[')++depth;else if(c==']'&&--depth==0){++e;break;}}std::vector<std::string> entries;if(e>a&&!json_array(obj.substr(a,e-a),&entries))return fail("invalid method fields array");for(const auto& entry:entries){Field field;field.name=json_member(entry,"name");if(field.name.empty())return fail("field has no name");const auto req=json_top_level_value(entry,"required");field.required=req=="true";const auto tv=json_top_level_value(entry,"types");if(!tv.empty()&&!json_array(tv,&field.types))return fail("field types must be an array");for(auto& type:field.types)if(type.size()>=2&&type.front()=='"'&&type.back()=='"')type=type.substr(1,type.size()-2);method.fields.push_back(std::move(field));}}}
    if(!parsed.emplace(name,std::move(method)).second) return fail("duplicate method in schema");
    skip(p);if(p<methods.size()&&methods[p]==',')++p;else if(p<methods.size()&&methods[p]!='}')return fail("malformed methods map");
  }
  if(parsed.empty())return fail("remote schema did not contain methods");
  methods_=std::move(parsed);loaded_=true;if(error)error->clear();return true;
}
bool Schema::has_method(const std::string& m)const{return methods_.count(m)!=0;}
const Schema::Method* Schema::method(const std::string& m)const{auto i=methods_.find(m);return i==methods_.end()?nullptr:&i->second;}

DurableQueue::DurableQueue(std::size_t c,std::string s,std::string d):capacity_(std::max<std::size_t>(1,c)),spool_(std::move(s)),dlq_(std::move(d)){replay();}
DurableQueue::~DurableQueue(){stop();}
bool DurableQueue::same_update(const Update&a,const Update&b){return a.id==b.id&&a.attempts==b.attempts&&a.payload==b.payload;}
bool DurableQueue::append(char tag,const Update&u,const std::string&path){if(path.empty()||u.payload.size()>std::numeric_limits<std::uint32_t>::max())return false;int fd=open(path.c_str(),O_WRONLY|O_CREAT|O_APPEND,0600);if(fd<0)return false;const std::uint32_t n=static_cast<std::uint32_t>(u.payload.size());auto write_all=[&](const char*data,std::size_t size){while(size){ssize_t written=write(fd,data,size);if(written<0&&errno==EINTR)continue;if(written<=0)return false;data+=written;size-=static_cast<std::size_t>(written);}return true;};bool ok=write_all(&tag,sizeof(tag))&&write_all(reinterpret_cast<const char*>(&u.id),sizeof(u.id))&&write_all(reinterpret_cast<const char*>(&u.attempts),sizeof(u.attempts))&&write_all(reinterpret_cast<const char*>(&n),sizeof(n))&&write_all(u.payload.data(),n);if(ok&&fsync(fd)!=0)ok=false;if(close(fd)!=0)ok=false;return ok;}
void DurableQueue::replay(){std::ifstream f(spool_,std::ios::binary);if(!f)return;char tag;while(true){Update u;std::uint32_t n;if(!f.read(&tag,1)||!f.read(reinterpret_cast<char*>(&u.id),sizeof(u.id))||!f.read(reinterpret_cast<char*>(&u.attempts),sizeof(u.attempts))||!f.read(reinterpret_cast<char*>(&n),sizeof(n)))break;if(n>64*1024*1024)break;u.payload.resize(n);if(!f.read(u.payload.data(),n))break;auto remove=[&]{auto it=std::find_if(items_.begin(),items_.end(),[&](const Update&x){return x.id==u.id&&x.payload==u.payload;});if(it!=items_.end())items_.erase(it);};if(tag=='P')items_.push_back(std::move(u));else if(tag=='F'){remove();items_.push_back(std::move(u));}else if(tag=='A'){remove();if(u.id>0){completed_ids_.insert(u.id);completed_order_.push_back(u.id);}}else if(tag=='D')remove();}while(completed_order_.size()>100000){completed_ids_.erase(completed_order_.front());completed_order_.pop_front();}}
bool DurableQueue::push(Update u){std::lock_guard<std::mutex>l(mutex_);if(stopped_)return false;auto exists=[&](const Update&x){return u.id>0&&x.id==u.id;};if((u.id>0&&completed_ids_.count(u.id))||std::find_if(items_.begin(),items_.end(),exists)!=items_.end()||std::find_if(in_flight_.begin(),in_flight_.end(),exists)!=in_flight_.end())return true;if(items_.size()+in_flight_.size()>=capacity_||(!spool_.empty()&&!append('P',u,spool_)))return false;items_.push_back(std::move(u));cv_.notify_one();return true;}
bool DurableQueue::pop(Update*u){std::unique_lock<std::mutex>l(mutex_);cv_.wait(l,[this]{return stopped_||!items_.empty();});if(items_.empty())return false;*u=std::move(items_.front());items_.pop_front();in_flight_.push_back(*u);return true;}
bool DurableQueue::ack(const Update&u){std::lock_guard<std::mutex>l(mutex_);auto it=std::find_if(in_flight_.begin(),in_flight_.end(),[&](const Update&x){return same_update(x,u);});if(it==in_flight_.end()||(!spool_.empty()&&!append('A',u,spool_)))return false;in_flight_.erase(it);if(u.id>0){completed_ids_.insert(u.id);completed_order_.push_back(u.id);if(completed_order_.size()>100000){completed_ids_.erase(completed_order_.front());completed_order_.pop_front();}}return true;}
void DurableQueue::fail(Update u,unsigned max){std::lock_guard<std::mutex>l(mutex_);auto it=std::find_if(in_flight_.begin(),in_flight_.end(),[&](const Update&x){return same_update(x,u);});if(it==in_flight_.end())return;++u.attempts;const bool spool_ok=spool_.empty()||append('F',u,spool_);if(u.attempts<=max){if(spool_ok){in_flight_.erase(it);items_.push_back(std::move(u));cv_.notify_one();}}else if((spool_.empty()||append('D',u,spool_))&&(dlq_.empty()||append('D',u,dlq_))){in_flight_.erase(it);}}
std::size_t DurableQueue::replay_dead_letters(){std::lock_guard<std::mutex>l(mutex_);if(stopped_||dlq_.empty())return 0;std::ifstream f(dlq_,std::ios::binary);if(!f)return 0;std::vector<Update> replayed;char tag;while(true){Update u;std::uint32_t n;if(!f.read(&tag,1)||!f.read(reinterpret_cast<char*>(&u.id),sizeof(u.id))||!f.read(reinterpret_cast<char*>(&u.attempts),sizeof(u.attempts))||!f.read(reinterpret_cast<char*>(&n),sizeof(n)))break;if(tag!='D'||n>64*1024*1024)break;u.payload.resize(n);if(!f.read(u.payload.data(),n))break;if(u.id>0&&std::find_if(items_.begin(),items_.end(),[&](const Update&x){return x.id==u.id;})!=items_.end())continue;if(items_.size()+in_flight_.size()+replayed.size()>=capacity_)break;replayed.push_back(std::move(u));}std::size_t count=0;for(auto&u:replayed)if(spool_.empty()||append('P',u,spool_)){items_.push_back(std::move(u));++count;}if(count)cv_.notify_all();return count;}
void DurableQueue::stop(){std::lock_guard<std::mutex>l(mutex_);stopped_=true;cv_.notify_all();}
void DurableQueue::resume(){std::lock_guard<std::mutex>l(mutex_);stopped_=false;if(!items_.empty())cv_.notify_all();}
std::size_t DurableQueue::size()const{std::lock_guard<std::mutex>l(mutex_);return items_.size()+in_flight_.size();}

PolicyRateLimiter::PolicyRateLimiter(Clock clock):clock_(std::move(clock)){
  if(!clock_)clock_=[] {return std::chrono::steady_clock::now();};
}
void PolicyRateLimiter::set_clock(Clock clock){
  if(!clock)clock=[] {return std::chrono::steady_clock::now();};
  const auto now=clock();
  std::lock_guard<std::mutex>l(mutex_);
  clock_=std::move(clock);
  for(auto& entry:buckets_)entry.second.updated_at=now;
}
void PolicyRateLimiter::set_bucket(const std::string& name,std::uint64_t capacity,double refill_per_second){
  if(name.empty())throw std::invalid_argument("policy bucket name must not be empty");
  if(capacity==0)throw std::invalid_argument("policy bucket capacity must be positive");
  if(!std::isfinite(refill_per_second)||refill_per_second<=0)throw std::invalid_argument("policy bucket refill rate must be finite and positive");
  std::lock_guard<std::mutex>l(mutex_);
  const auto now=clock_();
  Bucket bucket;
  bucket.tokens=static_cast<long double>(capacity);
  bucket.capacity=capacity;
  bucket.refill_per_second=static_cast<long double>(refill_per_second);
  bucket.updated_at=now;
  buckets_[name]=bucket;
}
bool PolicyRateLimiter::allow(const PolicyDecision& decision){
  if(!decision.allow||decision.cost<0)return false;
  if(decision.bucket.empty())return true;
  std::lock_guard<std::mutex>l(mutex_);
  auto bucket=buckets_.find(decision.bucket);
  if(bucket==buckets_.end())return false;
  std::chrono::steady_clock::time_point now;
  try{now=clock_();}catch(...){return false;}
  auto& state=bucket->second;
  if(now>state.updated_at){
    const auto elapsed=std::chrono::duration<long double>(now-state.updated_at).count();
    state.tokens=std::min(static_cast<long double>(state.capacity),state.tokens+elapsed*state.refill_per_second);
    state.updated_at=now;
  }
  const auto cost=static_cast<long double>(decision.cost);
  if(cost>state.tokens)return false;
  state.tokens-=cost;
  return true;
}

Runtime::Runtime(Config c,std::shared_ptr<Storage> storage):config_(std::move(c)),queue_(config_.queue_capacity,config_.spool_path,config_.dead_letter_path),storage_(std::move(storage)){config_.workers=std::clamp<std::size_t>(config_.workers,1,9);}
Runtime::~Runtime(){stop();}
bool Runtime::load_polling_offset(std::int64_t* offset,std::string* error)const{
  if(!offset){if(error)*error="polling offset output is null";return false;}
  *offset=0;
  if(config_.polling_offset_path.empty())return true;
  const int fd=::open(config_.polling_offset_path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
  if(fd<0){if(errno==ENOENT)return true;if(error)*error="cannot read polling offset file";return false;}
  struct stat info{};
  if(::fstat(fd,&info)!=0||!S_ISREG(info.st_mode)||info.st_size!=20){::close(fd);if(error)*error="invalid polling offset file";return false;}
  std::string data(20,'\0');std::size_t read_count=0;
  while(read_count<data.size()){
    const auto n=::read(fd,&data[read_count],data.size()-read_count);
    if(n<0&&errno==EINTR)continue;
    if(n<=0){::close(fd);if(error)*error="invalid polling offset file";return false;}
    read_count+=static_cast<std::size_t>(n);
  }
  ::close(fd);
  if(data.compare(0,4,"LGO1")!=0){if(error)*error="invalid polling offset file";return false;}
  auto u32=[&](std::size_t at){std::uint32_t v=0;for(std::size_t i=0;i<4;++i)v=(v<<8)|static_cast<unsigned char>(data[at+i]);return v;};
  std::uint32_t crc=0xffffffffU;
  for(std::size_t i=0;i<12;++i){crc^=static_cast<unsigned char>(data[i]);for(int bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320U&static_cast<std::uint32_t>(-static_cast<std::int32_t>(crc&1U)));}
  crc=~crc;
  if(crc!=u32(12)){if(error)*error="polling offset checksum mismatch";return false;}
  std::uint64_t value=0;for(std::size_t i=4;i<12;++i)value=(value<<8)|static_cast<unsigned char>(data[i]);
  if(value>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())){if(error)*error="polling offset is outside signed integer range";return false;}
  *offset=static_cast<std::int64_t>(value);if(error)error->clear();return true;
}
bool Runtime::save_polling_offset(std::int64_t offset)const{
  if(config_.polling_offset_path.empty())return true;
  if(offset<0)return false;
  namespace fs=std::filesystem;
  const fs::path path(config_.polling_offset_path);
  std::error_code ec;
  if(!path.parent_path().empty())fs::create_directories(path.parent_path(),ec);
  if(ec)return false;
  std::string data(20,'\0');data.replace(0,4,"LGO1");const auto value=static_cast<std::uint64_t>(offset);
  for(std::size_t i=0;i<8;++i)data[4+i]=static_cast<char>(value>>(56-8*i));
  std::uint32_t crc=0xffffffffU;
  for(std::size_t i=0;i<12;++i){crc^=static_cast<unsigned char>(data[i]);for(int bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320U&static_cast<std::uint32_t>(-static_cast<std::int32_t>(crc&1U)));}
  crc=~crc;
  for(std::size_t i=0;i<4;++i)data[12+i]=static_cast<char>(crc>>(24-8*i));
  const std::string temporary=config_.polling_offset_path+".tmp."+std::to_string(::getpid());
  const int fd=::open(temporary.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
  if(fd<0)return false;
  std::size_t written=0;bool ok=true;
  while(written<data.size()){
    const auto n=::write(fd,data.data()+written,data.size()-written);
    if(n<0&&errno==EINTR)continue;
    if(n<=0){ok=false;break;}
    written+=static_cast<std::size_t>(n);
  }
  if(ok&&::fsync(fd)!=0)ok=false;
  if(::close(fd)!=0)ok=false;
  if(ok&&::rename(temporary.c_str(),config_.polling_offset_path.c_str())!=0)ok=false;
  if(!ok){(void)::unlink(temporary.c_str());return false;}
  const auto parent=path.parent_path().empty()?fs::path("."):path.parent_path();
  const int dirfd=::open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
  if(dirfd<0)return false;
  const bool synced=::fsync(dirfd)==0;
  ::close(dirfd);
  return synced;
}
bool Runtime::start(Handler h,std::string* error){
  if(storage_&&storage_closed_.load()){if(error)*error="storage is already closed";return false;}
  if(running_.exchange(true))return false;
  if(config_.api_retry_attempts>3||config_.api_retry_max_delay_seconds>60){if(error)*error="API retry attempts must be 0..3 and max delay must be 0..60 seconds";running_=false;return false;}
  if(config_.mode!="webhook"&&config_.mode!="polling"){if(error)*error="mode must be webhook or polling";running_=false;return false;}
  if(config_.webhook_path.empty()||config_.webhook_path.front()!='/'){if(error)*error="webhook_path must start with /";running_=false;return false;}
  if(config_.mode=="polling"){
    if(!config_.polling_offset_path.empty()&&config_.spool_path.empty()){if(error)*error="polling_offset_path requires durable spool_path";running_=false;return false;}
    if(config_.polling_limit==0||config_.polling_limit>100||config_.polling_timeout_seconds>60){if(error)*error="polling_limit must be 1..100 and polling_timeout_seconds must be at most 60";running_=false;return false;}
    if(!load_polling_offset(&polling_offset_,error)){running_=false;return false;}
  }
  {std::lock_guard<std::mutex>l(handler_mutex_);handler_=std::move(h);}
  const bool leased_poller=config_.mode=="polling"&&static_cast<bool>(poller_lease_);
  if(leased_poller&&poller_lease_->ttl()<=std::chrono::seconds(45)){
    if(error)*error="poller lease TTL must exceed 45 seconds";
    running_=false;return false;
  }
  if(leased_poller&&!poller_lease_->acquire(std::chrono::system_clock::now())){
    if(error)*error="poller lease unavailable";
    running_=false;return false;
  }
  poller_lease_held_=leased_poller;
  if(!schema_.fetch(config_.schema_url,error)){
    if(leased_poller){(void)poller_lease_->release();poller_lease_held_=false;}
    running_=false;return false;
  }
  queue_.resume();
  started_at_=std::chrono::steady_clock::now();
  for(std::size_t i=0;i<config_.workers;++i)workers_.emplace_back(&Runtime::worker,this);
  if(leased_poller)lease_thread_=std::thread(&Runtime::lease_loop,this);
  if(config_.mode=="polling")polling_thread_=std::thread(&Runtime::polling_loop,this);
  ready_=true;return true;
}
void Runtime::worker(){
  while(running_){
    Update update;
    if(!queue_.pop(&update))break;
    Middleware middleware;Handler handler;AuditHook audit;
    {std::lock_guard<std::mutex> lock(handler_mutex_);middleware=middleware_;handler=handler_;audit=audit_hook_;}
    bool allowed=true;
    try{allowed=!middleware||middleware(update);}catch(...){allowed=false;}
    if(!allowed){
      if(queue_.ack(update)){metrics_.rejected++;if(audit)try{audit(update,"rejected");}catch(...){}}
      continue;
    }
    bool succeeded=false;
    try{succeeded=handler&&handler(update);}catch(...){succeeded=false;}
    if(succeeded&&queue_.ack(update)){
      metrics_.processed++;
      if(audit)try{audit(update,"processed");}catch(...){}
      continue;
    }
    metrics_.failed++;
    const unsigned next_attempt=update.attempts+1;
    const bool retry=next_attempt<=config_.max_retries;
    if(retry&&config_.retry_base_seconds>0){
      const unsigned shift=std::min<unsigned>(update.attempts,6);
      const auto seconds=std::min<std::uint64_t>(static_cast<std::uint64_t>(config_.retry_base_seconds)*(1ULL<<shift),60);
      const auto delay=std::chrono::seconds(seconds);
      std::unique_lock<std::mutex> wait_lock(lease_wait_mutex_);
      if(lease_wait_cv_.wait_for(wait_lock,delay,[this]{return !running_.load();}))break;
    }
    queue_.fail(update,config_.max_retries);
    if(retry){metrics_.retried++;if(audit)try{audit(update,"retry");}catch(...){}}
    else{metrics_.dead_letters++;if(audit)try{audit(update,"dead-letter");}catch(...){}}
  }
}
void Runtime::polling_loop(){
  unsigned backoff_seconds=1;
  bool webhook_cleared=!config_.polling_clear_webhook;
  while(running_){
    if(poller_lease_&&(!poller_lease_held_.load()||!poller_lease_->valid())){
      poller_lease_held_=false;
      std::unique_lock<std::mutex> wait_lock(lease_wait_mutex_);
      lease_wait_cv_.wait_for(wait_lock,std::chrono::milliseconds(100),[this]{return !running_.load();});
      continue;
    }
    metrics_.polling_requests++;
    bool fail_closed=false;
    try{
      if(!webhook_cleared){
        const auto cleared=telegram_request_response(Config(config_),"deleteWebhook","drop_pending_updates=false");
        if(!cleared.transport_error.empty()||cleared.http_status>=400||json_top_level_value(cleared.body,"ok")!="true"){
          fail_closed=true;
          throw std::runtime_error("Telegram deleteWebhook failed before polling");
        }
        webhook_cleared=true;
      }
      const auto limit=std::clamp<unsigned>(config_.polling_limit,1,100);
      auto response=telegram_request_response(Config(config_),"getUpdates","offset="+std::to_string(polling_offset_)+"&limit="+std::to_string(limit)+"&timeout="+std::to_string(config_.polling_timeout_seconds));
      const auto& body=response.body;
      if(!response.transport_error.empty()||response.http_status>=400||json_top_level_value(body,"ok")!="true"){
        const auto code=integer_value(json_top_level_value(body,"error_code"));
        const auto parameters=json_top_level_value(body,"parameters");
        const auto api_delay=integer_value(json_top_level_value(parameters,"retry_after"));
        const auto delay=api_delay>0?api_delay:retry_after_header(response.headers);
        if(code==429||response.http_status==429){
          if(delay>0&&delay<=static_cast<std::int64_t>(config_.api_retry_max_delay_seconds))backoff_seconds=static_cast<unsigned>(delay);
          else if(delay>static_cast<std::int64_t>(config_.api_retry_max_delay_seconds))fail_closed=true;
        }
        auto description=json_string(body,"description");
        throw std::runtime_error(description.empty()?"Telegram getUpdates returned an invalid response":description);
      }
      for(const auto& payload:json_updates(body)){
        const auto raw_id=json_string(payload,"update_id");
        std::int64_t id=0;
        try{std::size_t used=0;id=std::stoll(raw_id,&used);if(used!=raw_id.size()||id<0)continue;}catch(...){continue;}
        if(id<polling_offset_)continue;
        if(!enqueue({id,payload}))break;
        const auto next=id+1;
        if(!save_polling_offset(next))throw std::runtime_error("could not persist polling offset");
        polling_offset_=next;
      }
      backoff_seconds=1;
      if(config_.polling_timeout_seconds==0){
        std::unique_lock<std::mutex> wait_lock(lease_wait_mutex_);
        lease_wait_cv_.wait_for(wait_lock,std::chrono::milliseconds(100),[this]{return !running_.load();});
      }
    }catch(...){
      metrics_.polling_errors++;
      std::unique_lock<std::mutex> wait_lock(lease_wait_mutex_);
      lease_wait_cv_.wait_for(wait_lock,std::chrono::seconds(backoff_seconds),[this]{return !running_.load();});
      if(fail_closed)break;
      backoff_seconds=std::min<unsigned>(backoff_seconds*2,30);
    }
  }
}
void Runtime::lease_loop(){
  auto interval=poller_lease_->ttl()/3;
  if(interval<std::chrono::milliseconds(1))interval=std::chrono::milliseconds(1);
  while(running_){
    std::unique_lock<std::mutex> wait_lock(lease_wait_mutex_);
    if(lease_wait_cv_.wait_for(wait_lock,interval,[this]{return !running_.load();}))break;
    wait_lock.unlock();
    bool held=poller_lease_->renew(std::chrono::system_clock::now());
    if(!held)held=poller_lease_->acquire(std::chrono::system_clock::now());
    poller_lease_held_=held&&poller_lease_->valid();
  }
}
bool Runtime::stop(){
  const bool was_running=running_.exchange(false);ready_=false;lease_wait_cv_.notify_all();
  if(was_running){
    queue_.stop();
    for(auto&t:workers_)if(t.joinable())t.join();
    if(polling_thread_.joinable())polling_thread_.join();
    if(lease_thread_.joinable())lease_thread_.join();
    workers_.clear();
  }
  if(poller_lease_&&poller_lease_held_.exchange(false))(void)poller_lease_->release();
  if(storage_&&!storage_closed_.exchange(true))storage_close_ok_=storage_->close();
  return storage_close_ok_;
}
bool Runtime::set_poller_lease(std::shared_ptr<LeaseCoordinator> lease){
  if(running_.load())return false;
  poller_lease_=std::move(lease);
  poller_lease_held_=false;
  return true;
}
bool Runtime::enqueue(Update u){PolicyHook policy;AuditHook audit;{std::lock_guard<std::mutex>l(handler_mutex_);policy=policy_hook_;audit=audit_hook_;}if(policy){bool allowed=false;try{allowed=policy_rate_limiter_.allow(policy(u));}catch(...){allowed=false;}if(!allowed){metrics_.rejected++;metrics_.policy_rejected++;if(audit){try{audit(u,"rejected");}catch(...){}}return false;}}if(!queue_.push(std::move(u))){metrics_.rejected++;return false;}metrics_.enqueued++;return true;}
void Runtime::set_middleware(Middleware middleware){std::lock_guard<std::mutex>l(handler_mutex_);middleware_=std::move(middleware);}
void Runtime::set_audit_hook(AuditHook hook){std::lock_guard<std::mutex>l(handler_mutex_);audit_hook_=std::move(hook);}
void Runtime::set_policy_hook(PolicyHook hook){std::lock_guard<std::mutex>l(handler_mutex_);policy_hook_=std::move(hook);}
void Runtime::set_policy_bucket(const std::string& name,std::uint64_t capacity,double refill_per_second){policy_rate_limiter_.set_bucket(name,capacity,refill_per_second);}
void Runtime::set_policy_clock(PolicyRateLimiter::Clock clock){policy_rate_limiter_.set_clock(std::move(clock));}
std::string Runtime::health()const{return running_?"ok":"stopped";}
std::string Runtime::readiness()const{return ready_?"ready":"not-ready";}
std::string Runtime::metrics()const{
  const auto uptime=started_at_==std::chrono::steady_clock::time_point{}?0.0:std::chrono::duration<double>(std::chrono::steady_clock::now()-started_at_).count();
  std::ostringstream out;
  out<<"# TYPE llcpp_queue_depth gauge\nllcpp_queue_depth "<<queue_.size()<<"\n"
     <<"# TYPE llcpp_ready gauge\nllcpp_ready "<<(ready_.load()?1:0)<<"\n"
     <<"# TYPE llcpp_uptime_seconds gauge\nllcpp_uptime_seconds "<<uptime<<"\n"
     <<"# TYPE llcpp_enqueued_total counter\nllcpp_enqueued_total "<<metrics_.enqueued.load()<<"\n"
     <<"# TYPE llcpp_processed_total counter\nllcpp_processed_total "<<metrics_.processed.load()<<"\n"
     <<"# TYPE llcpp_failed_total counter\nllcpp_failed_total "<<metrics_.failed.load()<<"\n"
     <<"# TYPE llcpp_rejected_total counter\nllcpp_rejected_total "<<metrics_.rejected.load()<<"\n"
     <<"# TYPE llcpp_retried_total counter\nllcpp_retried_total "<<metrics_.retried.load()<<"\n"
     <<"# TYPE llcpp_dead_letters_total counter\nllcpp_dead_letters_total "<<metrics_.dead_letters.load()<<"\n"
     <<"# TYPE llcpp_webhook_requests_total counter\nllcpp_webhook_requests_total "<<metrics_.webhook_requests.load()<<"\n"
     <<"# TYPE llcpp_webhook_accepted_total counter\nllcpp_webhook_accepted_total "<<metrics_.webhook_accepted.load()<<"\n"
     <<"# TYPE llcpp_webhook_rejected_total counter\nllcpp_webhook_rejected_total "<<metrics_.webhook_rejected.load()<<"\n"
     <<"# TYPE llcpp_polling_requests_total counter\nllcpp_polling_requests_total "<<metrics_.polling_requests.load()<<"\n"
     <<"# TYPE llcpp_polling_errors_total counter\nllcpp_polling_errors_total "<<metrics_.polling_errors.load()<<"\n"
     <<"# TYPE llcpp_policy_rejected_total counter\nllcpp_policy_rejected_total "<<metrics_.policy_rejected.load()<<"\n";
  return out.str();
}
bool Runtime::reload(Handler h){std::lock_guard<std::mutex>l(handler_mutex_);handler_=std::move(h);return true;}
Bot::Bot(Config c):config_(std::move(c)),runtime_(config_),api_(config_){} Bot::~Bot(){stop();}
bool Bot::every(std::chrono::milliseconds interval, IntervalScheduler::Callback callback){return scheduler_.add(interval,std::move(callback));}
void Bot::add_route(Route route){if(!route.handler)throw std::invalid_argument("route handler must not be empty");if(std::find_if(routes_.begin(),routes_.end(),[&](const Route& existing){return existing.kind==route.kind&&existing.key==route.key;})!=routes_.end())throw std::invalid_argument("duplicate canonical route registration");routes_.push_back(std::move(route));}
Bot& Bot::route(const std::string& pattern,ContextHandler h){if(pattern=="text")return text(std::move(h));if(!pattern.empty()&&pattern[0]=='/')return command(pattern,std::move(h));auto colon=pattern.find(':');if(colon==std::string::npos){if(pattern.empty())throw std::invalid_argument("event route must not be empty");add_route({"event",pattern,std::move(h)});}else{if(colon==0||colon+1==pattern.size())throw std::invalid_argument("event filter requires an event and payload");const auto filter=pattern.substr(colon+1);if(filter.size()>=2&&filter.front()=='/'&&filter.back()=='/'){try{(void)std::regex(filter.substr(1,filter.size()-2));}catch(const std::regex_error&){throw std::invalid_argument("invalid event payload regular expression");}add_route({"event_regex",pattern,std::move(h)});}else add_route({"event_filter",pattern,std::move(h)});}return *this;}
Bot& Bot::command(const std::string&n,ContextHandler h){auto key=!n.empty()&&n[0]=='/'?n.substr(1):n;if(key.empty())throw std::invalid_argument("command route must not be empty");add_route({"command",key,std::move(h)});return *this;}
Bot& Bot::on_command(const std::string&n,ContextHandler h){return command(n,std::move(h));}
Bot& Bot::text(ContextHandler h){add_route({"text",{},std::move(h)});return *this;}
Bot& Bot::on_text(ContextHandler h){return text(std::move(h));}
Bot& Bot::event(const std::string&t,ContextHandler h){return route(t,std::move(h));}
Bot& Bot::on_event(const std::string&t,ContextHandler h){return event(t,std::move(h));}
bool Bot::dispatch(const Update&u){auto type=update_type(u.payload),body=update_text(u.payload),payload=event_payload(u.payload);const bool command_like=!body.empty()&&body.front()=='/';std::string cmd;if(command_like&&body.find_first_of(" \t\r\n") == std::string::npos)cmd=body.substr(1);const bool message_text=type=="message"||type=="edited_message"||type=="channel_post"||type=="edited_channel_post"||type=="business_message"||type=="edited_business_message";for(auto&r:routes_){const auto colon=r.key.find(':');const bool event_regex=r.kind=="event_regex"&&colon!=std::string::npos&&r.key.substr(0,colon)==type&&std::regex_search(payload,std::regex(r.key.substr(colon+2,r.key.size()-colon-3)));if((r.kind=="event"&&r.key==type)||(r.kind=="event_filter"&&colon!=std::string::npos&&r.key.substr(0,colon)==type&&r.key.substr(colon+1)==payload)||event_regex||(r.kind=="command"&&!cmd.empty()&&r.key==cmd)||(r.kind=="text"&&message_text&&!body.empty()&&!command_like)){Context c(u,api_,{},&runtime_.schema());return r.handler(c);}}return true;}
bool Bot::start(std::string*e){if(!runtime_.start([this](const Update&u){return dispatch(u);},e))return false;try{if(!scheduler_.start()){runtime_.stop();if(e)*e="scheduler is already running";return false;}}catch(...){runtime_.stop();if(e)*e="unable to start interval scheduler";return false;}return true;}void Bot::stop(){scheduler_.stop();runtime_.stop();}bool Bot::reload(){return runtime_.reload([this](const Update&u){return dispatch(u);});}
Config load_config(const std::string& path) {
  Config c;
  std::ifstream f(path);
  if (f) {
    std::stringstream buffer;
    buffer << f.rdbuf();
    const auto settings = parse_toml_settings(buffer.str());
    auto value = [&](const char* key, std::initializer_list<const char*> nested = {}) -> std::string {
      auto flat=settings.find(key); if(flat!=settings.end())return flat->second;
      for(const char* candidate:nested){auto it=settings.find(candidate);if(it!=settings.end())return it->second;}
      return {};
    };
    auto str = [&](const char* key, std::string& target, std::initializer_list<const char*> nested = {}) {auto v=value(key,nested);if(!v.empty())target=v;};
    auto size = [&](const char* key, std::size_t& target, std::initializer_list<const char*> nested = {}) {auto v=value(key,nested);if(!v.empty()&&!parse_size(v,&target))throw std::runtime_error(std::string("invalid integer setting: ")+key);};
    auto uint = [&](const char* key, unsigned& target, std::initializer_list<const char*> nested = {}) {auto v=value(key,nested);if(!v.empty()&&!parse_uint(v,&target))throw std::runtime_error(std::string("invalid integer setting: ")+key);};
    auto boolean = [&](const char* key, bool& target, std::initializer_list<const char*> nested = {}) {auto v=value(key,nested);if(!v.empty()){if(v!="true"&&v!="false")throw std::runtime_error(std::string("invalid boolean setting: ")+key);target=v=="true";}};
    str("token",c.token,{"telegram.token"}); str("mode",c.mode,{"telegram.mode"}); str("listen",c.listen);
    str("webhook_path",c.webhook_path,{"telegram.webhook_path"}); str("webhook_secret",c.webhook_secret,{"security.webhook_secret"}); str("metrics_path",c.metrics_path,{"runtime.metrics_path"});
    str("spool_path",c.spool_path,{"queue_spool_path","runtime.spool_path"}); str("dead_letter_path",c.dead_letter_path,{"runtime.dead_letter_path"}); str("upload_root",c.upload_root,{"security.upload_root"});
    str("polling_offset_path",c.polling_offset_path,{"telegram.polling_offset_path"});
    str("schema_url",c.schema_url,{"telegram.schema_url"}); str("cert",c.cert,{"security.cert"}); str("key",c.key,{"security.key"}); str("ca",c.ca,{"security.ca","security.CA"});
    size("queue_capacity",c.queue_capacity); size("workers",c.workers);
    uint("max_retries",c.max_retries,{"runtime.max_retries"}); uint("retry_base_seconds",c.retry_base_seconds,{"runtime.retry_base_seconds"}); uint("polling_timeout_seconds",c.polling_timeout_seconds,{"telegram.polling_timeout_seconds"}); uint("polling_limit",c.polling_limit,{"telegram.polling_limit"}); uint("api_rate_limit_per_second",c.api_rate_limit_per_second,{"telegram.api_rate_limit_per_second"});
    uint("api_retry_attempts",c.api_retry_attempts,{"telegram.api_retry_attempts"}); uint("api_retry_max_delay_seconds",c.api_retry_max_delay_seconds,{"telegram.api_retry_max_delay_seconds"});
    boolean("tls",c.tls,{"security.tls"}); boolean("mtls",c.mtls,{"security.mtls"});
    boolean("verify_client",c.verify_client,{"security.verify_client","security.verify-client"}); boolean("verify-client",c.verify_client,{"security.verify-client"});
    boolean("polling_clear_webhook",c.polling_clear_webhook,{"telegram.polling_clear_webhook"});
  }
  if(c.api_retry_attempts>3||c.api_retry_max_delay_seconds>60)throw std::runtime_error("API retry attempts must be 0..3 and max delay must be 0..60 seconds");
  const char* env_token = std::getenv("TELEGRAM_BOT_TOKEN");
  if (env_token && *env_token) c.token = env_token;
  return c;
}
ApiResponse telegram_request_response(const Config&c,const std::string&m,const std::string&form){
  const auto timeout=m=="getUpdates"?std::max<unsigned long long>(30,static_cast<unsigned long long>(c.polling_timeout_seconds)+5):30;
  const std::string url="https://api.telegram.org/bot"+c.token+"/"+m;
  std::string cmd="curl --silent --show-error --include --max-time "+std::to_string(timeout)+" -X POST";
  const auto fields=parse_form(form);bool multipart=false;for(const auto& kv:fields)multipart=multipart||is_file_reference(kv.second);
  if(multipart){for(const auto& kv:fields){std::string item=kv.first+"=";if(is_file_reference(kv.second))item+="@"+resolve_upload_path(c.upload_root,file_reference_path(kv.second));else item+=kv.second;cmd+=" -F "+shell_quote(item);}}
  else cmd+=" --data "+shell_quote(form);
  cmd+=" --write-out "+shell_quote("\n__LLCPP_HTTP_STATUS__%{http_code}")+" "+shell_quote(url);
  FILE* pipe=popen(cmd.c_str(),"r");if(!pipe)return {{},0,{},"could not start curl"};
  std::string wire;char buffer[4096];while(fgets(buffer,sizeof(buffer),pipe))wire+=buffer;
  const int raw_status=pclose(pipe);
  ApiResponse result;
  const std::string marker="\n__LLCPP_HTTP_STATUS__";
  const auto marker_at=wire.rfind(marker);
  if(marker_at!=std::string::npos){const auto raw=wire.substr(marker_at+marker.size());result.http_status=static_cast<int>(integer_value(raw));wire.resize(marker_at);}
  while(wire.rfind("HTTP/",0)==0){
    const auto split=wire.find("\r\n\r\n");if(split==std::string::npos)break;
    std::istringstream headers(wire.substr(0,split));std::string line;std::getline(headers,line);
    if(!line.empty()&&line.back()=='\r')line.pop_back();
    std::istringstream status_line(line);std::string protocol;int status=0;status_line>>protocol>>status;if(status)result.http_status=status;
    std::map<std::string,std::string> block;
    while(std::getline(headers,line)){if(!line.empty()&&line.back()=='\r')line.pop_back();const auto colon=line.find(':');if(colon==std::string::npos)continue;const auto key=lowercase(trim(line.substr(0,colon)));const auto value=trim(line.substr(colon+1));if(!key.empty())block[key]=value;}
    result.headers=std::move(block);wire.erase(0,split+4);
    if(wire.rfind("HTTP/",0)!=0)break;
  }
  result.body=std::move(wire);
  if(raw_status==-1||!WIFEXITED(raw_status)||WEXITSTATUS(raw_status)!=0){
    const int exit_code=raw_status!=-1&&WIFEXITED(raw_status)?WEXITSTATUS(raw_status):-1;
    result.transport_error="curl transport failed"+(exit_code>=0?" (exit="+std::to_string(exit_code)+")":std::string{});
  }
  if(result.http_status==0&&result.transport_error.empty())result.transport_error="curl returned no HTTP response";
  return result;
}
std::string telegram_request(const Config&c,const std::string&m,const std::string&form){return telegram_request_response(c,m,form).body;}
int run_http(Runtime&runtime,const Config&config){
  const bool use_tls=config.tls||config.mtls;
  SSL_CTX* tls_ctx=nullptr;
  if(use_tls){
    if(config.cert.empty()||config.key.empty()||((config.mtls||config.verify_client)&&config.ca.empty()))return 2;
    OPENSSL_init_ssl(0,nullptr); tls_ctx=SSL_CTX_new(TLS_server_method());
    if(!tls_ctx||SSL_CTX_use_certificate_chain_file(tls_ctx,config.cert.c_str())!=1||SSL_CTX_use_PrivateKey_file(tls_ctx,config.key.c_str(),SSL_FILETYPE_PEM)!=1||SSL_CTX_check_private_key(tls_ctx)!=1){if(tls_ctx)SSL_CTX_free(tls_ctx);return 2;}
    if(config.mtls||config.verify_client){if(SSL_CTX_load_verify_locations(tls_ctx,config.ca.c_str(),nullptr)!=1){SSL_CTX_free(tls_ctx);return 2;}SSL_CTX_set_verify(tls_ctx,SSL_VERIFY_PEER|(config.mtls?SSL_VERIFY_FAIL_IF_NO_PEER_CERT:0),nullptr);}
    SSL_CTX_set_min_proto_version(tls_ctx,TLS1_2_VERSION);
  }
  auto cleanup=[&]{if(tls_ctx)SSL_CTX_free(tls_ctx);};
  auto colon=config.listen.rfind(':');if(colon==std::string::npos){cleanup();return 2;}int port;try{port=std::stoi(config.listen.substr(colon+1));}catch(...){cleanup();return 2;}
  int fd=socket(AF_INET,SOCK_STREAM,0);if(fd<0){cleanup();return 2;}int yes=1;setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(port);addr.sin_addr.s_addr=inet_addr(config.listen.substr(0,colon).c_str());if(bind(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0||listen(fd,16)<0){close(fd);cleanup();return 2;}
  for(;;){int c=accept(fd,nullptr,nullptr);if(c<0)break;SSL* ssl=nullptr;if(use_tls){ssl=SSL_new(tls_ctx);if(!ssl){close(c);continue;}SSL_set_fd(ssl,c);if(SSL_accept(ssl)<=0){SSL_free(ssl);close(c);continue;}}
    auto receive=[&](char*buf,std::size_t n)->ssize_t{return use_tls?SSL_read(ssl,buf,static_cast<int>(n)):read(c,buf,n);};auto send_data=[&](const char*buf,std::size_t n)->ssize_t{return use_tls?SSL_write(ssl,buf,static_cast<int>(n)):write(c,buf,n);};
    std::string req;char b[4096];ssize_t n;while((n=receive(b,sizeof(b)))>0){req.append(b,n);auto sep=req.find("\r\n\r\n");if(sep!=std::string::npos){auto cl=header_value(req,"content-length");std::size_t want=0;try{want=std::stoul(cl);}catch(...){ }if(req.size()>=sep+4+want)break;}if(req.size()>4*1024*1024+16*1024)break;}auto line=req.substr(0,req.find("\r\n"));std::istringstream first(line);std::string method,path,version;first>>method>>path>>version;auto sep=req.find("\r\n\r\n");std::string body=sep==std::string::npos?std::string{}:req.substr(sep+4);auto cl=header_value(req,"content-length");std::size_t want=0;try{want=std::stoul(cl);}catch(...){ }if(body.size()>want)body.resize(want);int code=404;std::string text="not found";if(method=="GET"&&path=="/health"){code=200;text=runtime.health();}else if(method=="GET"&&path=="/ready"){code=runtime.readiness()=="ready"?200:503;text=runtime.readiness();}else if(method=="GET"&&path==config.metrics_path){code=200;text=runtime.metrics();}else if(method=="POST"&&path==config.webhook_path&&(!config.webhook_secret.empty()?secret_equal(header_value(req,"x-telegram-bot-api-secret-token"),config.webhook_secret):false)){if(want>4*1024*1024||body.size()!=want){code=want>4*1024*1024?413:400;text=want>4*1024*1024?"payload too large":"invalid content length";}else if(!valid_webhook_update(body)){code=400;text="invalid Telegram update";}else{auto raw_id=json_string(body,"update_id");std::int64_t update_id=0;try{update_id=std::stoll(raw_id);}catch(...){ }code=runtime.enqueue({update_id,body})?202:503;text=code==202?"accepted":"queue full";}}else if(path==config.webhook_path){code=method=="POST"?403:405;text=code==403?"forbidden":"method not allowed";}if(method=="POST"&&path==config.webhook_path){runtime.metrics_state().webhook_requests++;if(code==202)runtime.metrics_state().webhook_accepted++;else runtime.metrics_state().webhook_rejected++;}std::string status=code==200?"OK":code==202?"Accepted":code==400?"Bad Request":code==403?"Forbidden":code==404?"Not Found":code==405?"Method Not Allowed":code==413?"Payload Too Large":code==503?"Service Unavailable":"Internal Server Error";std::string resp="HTTP/1.1 "+std::to_string(code)+" "+status+"\r\nContent-Type: text/plain\r\nContent-Length: "+std::to_string(text.size())+"\r\nConnection: close\r\n\r\n"+text;const ssize_t written=send_data(resp.data(),resp.size());(void)written;if(ssl){SSL_shutdown(ssl);SSL_free(ssl);}close(c);}close(fd);cleanup();return 0;}
} // namespace llcpp
