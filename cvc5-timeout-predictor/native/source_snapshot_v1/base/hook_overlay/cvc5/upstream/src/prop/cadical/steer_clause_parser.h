#ifndef CVC5_PROP_CADICAL_STEER_CLAUSE_PARSER_H
#define CVC5_PROP_CADICAL_STEER_CLAUSE_PARSER_H
#include <cctype>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
namespace cvc5::internal::prop::steer {
struct SExpr {
  std::string atom;
  std::vector<SExpr> children;
  bool list = false;
  std::string str() const {
    if (!list) return atom;
    std::string out = "(";
    for (size_t i=0;i<children.size();++i) { if(i)out+=' ';out+=children[i].str(); }
    return out+")";
  }
};
inline SExpr parseAt(const std::string& s,size_t& p,unsigned depth=0) {
  if(depth>64)throw std::runtime_error("depth");
  while(p<s.size()&&std::isspace(static_cast<unsigned char>(s[p])))++p;
  if(p==s.size())throw std::runtime_error("empty");
  SExpr out;
  if(s[p]=='(') {
    ++p;out.list=true;
    while(true) {
      while(p<s.size()&&std::isspace(static_cast<unsigned char>(s[p])))++p;
      if(p==s.size())throw std::runtime_error("unclosed");
      if(s[p]==')'){++p;break;}
      out.children.push_back(parseAt(s,p,depth+1));
    }
  } else {
    size_t begin=p;
    if(s[p]=='|'||s[p]=='"') {
      char q=s[p++];bool closed=false;
      while(p<s.size()) {
        if(s[p++]==q) {
          if(q=='"'&&p<s.size()&&s[p]=='"'){++p;continue;}
          closed=true;break;
        }
      }
      if(!closed)throw std::runtime_error("quote");
    } else {
      while(p<s.size()&&!std::isspace(static_cast<unsigned char>(s[p]))&&s[p]!='('&&s[p]!=')') {
        if(s[p]==';')throw std::runtime_error("comment");
        ++p;
      }
    }
    if(begin==p)throw std::runtime_error("token");
    out.atom=s.substr(begin,p-begin);
  }
  return out;
}
inline SExpr parse(const std::string& s) {
  if(s.size()>32768)throw std::runtime_error("length");
  size_t p=0;auto out=parseAt(s,p);
  while(p<s.size()&&std::isspace(static_cast<unsigned char>(s[p])))++p;
  if(p!=s.size())throw std::runtime_error("trailing");
  return out;
}
// Only exact displayed atoms or their negations are accepted. No new atoms.
inline std::vector<int> clause(const std::string& text,const std::map<std::string,int>& atoms) {
  try {
    auto e=parse(text);std::vector<SExpr> ls;
    if(e.list&&!e.children.empty()&&e.children[0].atom=="or")
      ls.assign(e.children.begin()+1,e.children.end());
    else ls.push_back(e);
    if(ls.empty()||ls.size()>4)return {};
    std::set<int> seen;std::vector<int> out;
    for(auto x:ls) {
      bool neg=x.list&&x.children.size()==2&&x.children[0].atom=="not";
      auto it=atoms.find((neg?x.children[1]:x).str());
      if(it==atoms.end())return {};
      int lit=neg?-it->second:it->second;
      if(seen.count(-lit))return {};
      if(!seen.insert(lit).second)return {};
      out.push_back(lit);
    }
    return out;
  }catch(const std::exception&){return {};}
}
}
#endif
