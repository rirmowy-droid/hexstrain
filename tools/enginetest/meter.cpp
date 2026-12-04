#include "engine.h"
#include <fstream>
#include <sstream>
#include <cstdio>
#include <cmath>
#include <vector>
namespace hex { struct Meter { double pk = 0, ss = 0; long n = 0; void add(double); }; extern Meter MET[20]; extern const char* METN[20]; }
using namespace std;
int main(int c,char**v){ifstream f(v[1]);stringstream s;s<<f.rdbuf();int R=48000;double secs=atof(v[2]);
 hex::Engine e(R);e.post("STATE "+s.str());e.post("PLAY");vector<float>L(512),Rr(512);
 long N=(long)(secs*R);for(long i=0;i<N;i+=512)e.render(L.data(),Rr.data(),512);
 for(int i=0;i<20;i++){auto&m=hex::MET[i];if(i==17){printf("%-16s %ld samples >1\n",hex::METN[i],m.n);continue;}if(!m.n)continue;double rms=sqrt(m.ss/m.n);
  printf("%-16s peak %6.1f dB  rms %6.1f dB  crest %5.1f\n",hex::METN[i],20*log10(m.pk+1e-12),20*log10(rms+1e-12),20*log10((m.pk+1e-12)/(rms+1e-12)));}}
