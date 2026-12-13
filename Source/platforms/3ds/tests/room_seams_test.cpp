#include "d/d_native_room_seams.h"
#include <cassert>
#include <vector>
int main() {
    using dNativeRoom::closeSeams;
    float v[][3]={{-0.01f,10.98f,2},{0.01f,11.01f,2},{0.07f,11.01f,2},
                  {10,2,3},{10,2,3},{10,2,3.063f},{NAN,1,2}};
    assert(!closeSeams(nullptr,10) && !closeSeams(v,65536));
    assert(closeSeams(v,7)==1 && !std::memcmp(v[0],v[1],sizeof(v[0])));
    assert(v[2][0]==0.07f && v[5][2]==3.063f && std::isnan(v[6][0]));
    assert(!closeSeams(v,7));
    std::vector<float> p(65535*3);
    for(unsigned i=0;i<65535;++i) p[3*i]=float(i);
    p[p.size()-3]=0.001f;
    assert(closeSeams(p.data(),65535)==1 && p[p.size()-3]==0);
    return 0;
}
