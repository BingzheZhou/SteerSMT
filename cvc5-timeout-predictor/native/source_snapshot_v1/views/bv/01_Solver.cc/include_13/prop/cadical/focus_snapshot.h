// UNMEASURED V20. Used only while building an eligible MiniSat request.
#ifndef STEERSMT_FOCUS_SNAPSHOT_V20_H
#define STEERSMT_FOCUS_SNAPSHOT_V20_H
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <utility>
#include <vector>
namespace steersmt::focus {
struct Variable {
  int variable=0;
  double activity=0;
  bool assigned=false,value=false;
};
struct Atom : Variable { std::string text; };
struct Selection {
  std::vector<Atom> atoms;
  size_t eligible_variable_pool=0,rendered_candidates_seen=0,assigned=0,unassigned=0;
  size_t invalid_activity=0,selected_finite_activity=0;
};
inline bool rankedBefore(const Variable& a,const Variable& b) noexcept {
  const bool af=std::isfinite(a.activity),bf=std::isfinite(b.activity);
  if(af!=bf)return af;
  if(af&&a.activity!=b.activity)return a.activity>b.activity;
  return a.variable<b.variable;
}
template<class Resolve>
Selection select(std::vector<Variable> pool,Resolve&& resolve) {
  Selection out;out.eligible_variable_pool=pool.size();
  for(const auto& atom:pool)if(!std::isfinite(atom.activity))++out.invalid_activity;
  std::sort(pool.begin(),pool.end(),rankedBefore);
  for(const auto& atom:pool) {
    if(out.assigned==30&&out.unassigned==50)break;
    if((atom.assigned&&out.assigned>=30)||(!atom.assigned&&out.unassigned>=50))continue;
    ++out.rendered_candidates_seen;
    std::string text;
    if(!resolve(atom.variable,text)||text.empty()||text.size()>2000)continue;
    bool duplicate=false;
    for(const auto& selected:out.atoms)if(selected.text==text){duplicate=true;break;}
    if(duplicate)continue;
    if(atom.assigned)++out.assigned;else++out.unassigned;
    if(std::isfinite(atom.activity))++out.selected_finite_activity;
    out.atoms.push_back(Atom{atom,std::move(text)});
  }
  return out;
}
}
#endif
