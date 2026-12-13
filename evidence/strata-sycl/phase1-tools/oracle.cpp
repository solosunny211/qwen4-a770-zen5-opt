// Independent CPU audit for a real expert. Uses ggml's own dot and Q8 quantizers.
#include "strata/artifact/gguf_reader.hpp"
#include "strata/kernels/cpu/native_expert.hpp"
#include "strata/kernels/cpu/expert_layout.hpp"
#include "ggml.h"
#include "ggml-cpu.h"
#include <random>
#include <vector>
#include <cstdio>
#include <cmath>
#include <cstring>
namespace cpu = strata::kernels::cpu;
using F = std::vector<float>;
using B = std::vector<uint8_t>;
constexpr int H=2048, W=512, NT=3;
double rel(const F& a,const F& b) {
    double n=0,d=0;
    for(size_t i=0;i<a.size();++i){n+=std::abs(double(a[i])-b[i]);d+=std::abs(double(b[i]));}
    return n/(d+1e-30);
}
struct Matrix {
    const uint8_t* raw;
    int ni,no;
    ggml_type ty,act;
    size_t stride;
    F weights;
    Matrix(strata::GgufFile& file,int layer,int expert,std::string role) {
        auto* t=file.find("blk."+std::to_string(layer)+".ffn_"+role+"_exps.weight");
        if(!t || t->shape.size()!=3 || t->shape[2]!=256 || expert<0 || expert>=256) throw std::runtime_error("bad shape");
        ni=int(t->shape[0]); no=int(t->shape[1]);
        ty=ggml_type(t->type);
        stride=ggml_row_size(ty,ni);
        raw=file.tensor_data(*t)+expert*no*stride;
        act=ggml_get_type_traits_cpu(ty)->vec_dot_type;
        weights.resize(ni*no);
        for(int j=0;j<no;++j) ggml_get_type_traits(ty)->to_float(raw+stride*j,weights.data()+j*ni,ni);
    }
    B quant(const float* x) const {
        B q(ggml_row_size(act,ni));
        ggml_get_type_traits_cpu(act)->from_float(x,q.data(),ni);
        return q;
    }
    float dot(int j,const B& a) const {
        float z;
        ggml_get_type_traits_cpu(ty)->vec_dot(ni,&z,0,raw+j*stride,0,a.data(),0,1);
        return z;
    }
    double fp(int j,const float* x) const {
        double z=0;
        for(int i=0;i<ni;++i) z+=double(weights[j*ni+i])*x[i];
        return z;
    }
};
int main(int argc,char** argv) {
    if(argc<4 || argc%2) return 2;
    ggml_cpu_init();
    strata::GgufFile file(argv[1]);
    int failures=0;
    for(int arg=2;arg<argc;arg+=2){
        int l=std::atoi(argv[arg]), e=std::atoi(argv[arg+1]);
        Matrix g(file,l,e,"gate"),u(file,l,e,"up"),d(file,l,e,"down");
        if(g.ni!=H || g.no!=W || u.ni!=H || u.no!=W || d.ni!=W || d.no!=H) return 3;
        cpu::NativeFmt f;std::string err;
        if(!cpu::native_fmt_mixed(g.ty,u.ty,d.ty,H,W,f,err)) return 4;
        B blob;
        for(const Matrix* role : {&g,&u,&d}) blob.insert(blob.end(),role->raw,role->raw+role->no*role->stride);
        if(blob.size()!=f.bytes) return 5;
        std::mt19937 rng(11+l);std::normal_distribution<float> nd(0.f,1.f);
        F x(NT*H),ref(NT*H),gg(NT*H),native(NT*H),ff(NT*W),h(W),hg(W),solo(NT*H);
        for(auto& v:x) v=nd(rng);
        B aq[NT],hq[NT]; const void *a[NT],*b[NT];float *ffp[NT],*op[NT];
        int bad_in=0,bad_h=0;
        for(int k=0;k<NT;++k){
            auto* xi=x.data()+k*H;
            aq[k].resize(f.act_bytes);
            cpu::native_quant_act(f,xi,aq[k].data());
            a[k]=aq[k].data();ffp[k]=ff.data()+k*W;op[k]=native.data()+k*H;
            B xg=g.quant(xi), xu=u.quant(xi);
            bad_in+=std::memcmp(a[k],xg.data(),xg.size())!=0;
            bad_in+=std::memcmp(aq[k].data()+f.up_act_off,xu.data(),xu.size())!=0;
            for(int j=0;j<W;++j) {
                double gd=g.fp(j,xi), ud=u.fp(j,xi);
                h[j]=float(gd/(1.0+std::exp(-gd))*ud);
                float gf=g.dot(j,xg), uf=u.dot(j,xu);
                hg[j]=gf/(1.f+std::exp(-gf))*uf;
            }
            B gh=d.quant(hg.data());
            for(int j=0;j<H;++j) { ref[k*H+j]=float(d.fp(j,h.data()));gg[k*H+j]=d.dot(j,gh); }
        }
        cpu::native_gu_rows(f,blob.data(),a,NT,ffp,0,W);
        for(int k=0;k<NT;++k) {
            hq[k].resize(f.h_bytes); b[k]=hq[k].data();
            cpu::native_quant_h(f,ffp[k],hq[k].data());
            bad_h+=hq[k]!=d.quant(ffp[k]);
            float* out=solo.data()+k*H;
            cpu::native_down_rows(f,blob.data(),b+k,1,&out,0,H);
        }
        cpu::native_down_rows(f,blob.data(),b,NT,op,0,H);
        double delta=rel(native,gg);
        const int bits = std::memcmp(native.data(),gg.data(),gg.size()*sizeof(float)) == 0;
        std::printf("layer=%d expert=%d exact=%d native/float=%.8g ggml/float=%.8g native/ggml=%.8g quant_input_mismatch=%d quant_hidden_mismatch=%d grouped_down/single=%.8g\n",
            l,e,bits,rel(native,ref),rel(gg,ref),delta,bad_in,bad_h,rel(native,solo));
        if(!std::isfinite(delta) || !bits || bad_in || bad_h) ++failures;
    }
    return failures?1:0;
}
