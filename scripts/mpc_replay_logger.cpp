// Replay a gaggimate-logger CSV through BrewMpcEstimator and report the learned extra loss (W).
// Build: g++ -O2 -std=c++17 -I lib/GaggiMateController/src scripts/mpc_replay_logger.cpp -o mpc_replay
// Run: ./mpc_replay 2026-12-25.csv [flowPersistS]   (STEAMPAUSE=120 pauses learning at steam setpoints, TRACE=1 per-second)
// The CSV temperatures are shown minus temperatureOffset (6 on La Simona); this adds it back.
#include "mpc/BrewMpcEstimator.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sstream>
#include <fstream>
using namespace mpc;
int main(int argc,char**argv){
  std::ifstream in(argv[1]); std::string line; std::getline(in,line);
  BrewMpcModel m=BREW_MODEL_SILVIA;
  if(argc>2) m.flowPersistS=atof(argv[2]);
  BrewMpcEstimator *e=nullptr; long lastSec=-1, prevSec=0; float prevCt=0, prevHp=0; bool prevOn=false; double maxAbs=0,sumAbs=0; long n=0;
  std::vector<std::string> c;
  while(std::getline(in,line)){
    c.clear(); std::stringstream ss(line); std::string t; while(std::getline(ss,t,',')) c.push_back(t);
    if(c.size()<23||c[22].empty()) continue;
    long sec=atoll(c[1].c_str())/1000; if(sec==lastSec) continue; lastSec=sec;
    float ct=atof(c[2].c_str())+6, tt=atof(c[3].c_str()), hp=atof(c[4].c_str()), fl=atof(c[7].c_str());
    bool on=tt>0;
    if(!e){e=new BrewMpcEstimator(m); e->reset(ct, ct<60); prevSec=sec; prevCt=ct;}
    long gap=sec-prevSec; if(gap<1) gap=1; if(gap>600) gap=600;
    for(long g=1; g<gap; ++g) e->update(prevCt+(ct-prevCt)*g/gap, prevOn?prevHp/100.0f:0, 0);
    if(getenv("STEAMPAUSE") && tt+6>=110) e->pauseLearning(atof(getenv("STEAMPAUSE")));
    e->update(ct, on?hp/100.0f:0, fl>BrewMpcEstimator::MIN_FLOW_ML_S?fl:0);
    prevSec=sec; prevCt=ct; prevOn=on; prevHp=hp;
    if(on && tt<104){double a=fabs(e->extraLossW()); sumAbs+=a; n++; if(a>maxAbs)maxAbs=a;}
    if(getenv("TRACE")) printf("%s %s mode%s tt%.0f ct%.2f fl%.2f ml_log %s ml %.1f mw %.2f inn %.2f\n",c[0].c_str()+11,"",c[11].c_str(),tt,ct,fl,c[21].c_str(),e->extraLossW(),e->waterC(),e->innovation());
  }
  printf("%s mean|ml| %.1f max %.1f end %.1f\n",argv[1],n?sumAbs/n:0,maxAbs,e?e->extraLossW():0);
}
