/* ===========================================================================
   VRAC - Variable Ratio Audio Codec                         single-file C99
   ---------------------------------------------------------------------------
   Compresses PCM WAV (or headerless PCM) to any ratio you ask for.

   LOSSY     signal-adaptive MDCT (block length chosen per passage by a
             best-basis search) -> psychoacoustic noise shaping -> per-band
             adaptive stereo rotation -> rate-distortion optimised
             quantisation -> context-mixing arithmetic coder. A search on one
             global quality value lands the file on the requested ratio.
   LOSSLESS  recursive least squares stereo predictor -> cascade of long
             adaptive (NLMS) filters -> the same context-mixing coder.

   Build     MSVC :  cl /O2 /fp:precise vrac.c
             gcc  :  gcc -O2 -ffp-contract=off -o vrac vrac.c -lm
   The decoder has to repeat the encoder's floating-point arithmetic exactly,
   so never build with /fp:fast, -ffast-math or fused multiply-add.
   =========================================================================== */
#ifdef __FAST_MATH__
#error "Do not build with -ffast-math: decoder and encoder would disagree."
#endif
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#pragma fp_contract(off)
#pragma float_control(precise, on)
#endif
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <time.h>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define USE_SSE 1
#endif
#ifdef _MSC_VER
#include <intrin.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t i64;
#define PI 3.14159265358979323846
#define MINI(a,b) ((a)<(b)?(a):(b))
#define MAXI(a,b) ((a)>(b)?(a):(b))

static void die(const char *m){ fprintf(stderr,"vrac: %s\n",m); exit(1); }
static void *xcalloc(size_t n,size_t s){ void *p=calloc(n?n:1,s); if(!p) die("out of memory"); return p; }
static int bitlen(u32 v){            /* number of significant bits, 0 for 0 */
#ifdef _MSC_VER
    unsigned long i; return _BitScanReverse(&i,v)?(int)i+1:0;
#else
    return v?32-__builtin_clz(v):0;
#endif
}
/* Progress for a front end: "--progress" prints "@p fraction" lines to stdout. */
static int    progOn; static double progBase=0,progSpan=1,progLast=-1;
static void progress(double f){
    if(!progOn) return; f=progBase+progSpan*f; if(f<progLast+0.004) return;
    progLast=f; printf("@p %.3f\n",f); fflush(stdout);
}
static FILE *openFile(const char *name,const char *mode){    /* names are UTF-8, also on Windows */
#ifdef _WIN32
    wchar_t w[4096],m[8]; if(!MultiByteToWideChar(CP_UTF8,0,name,-1,w,4096)||!MultiByteToWideChar(CP_UTF8,0,mode,-1,m,8)) return 0;
    return _wfopen(w,m);
#else
    return fopen(name,mode);
#endif
}
static u32 crcTab[256];
static u32 crc32(u32 c,const u8 *p,size_t n){
    if(!crcTab[1]) for(u32 i=0;i<256;i++){ u32 r=i; for(int k=0;k<8;k++) r=(r&1)?0xEDB88320u^(r>>1):r>>1; crcTab[i]=r; }
    c=~c; while(n--) c=crcTab[(c^*p++)&255]^(c>>8); return ~c;
}

/* ===========================================================================
   1. Entropy coder: binary arithmetic coding of logistically mixed, adaptive
      context predictions. Only + - * / on IEEE floats is used, which is
      exactly reproducible across compilers.
   =========================================================================== */
#define NODES 128              /* binary decisions per context */
#define NIN   8                /* mixer inputs: up to 7 contexts + bias */
#define SQN   8192

static float  STR[4096], SQ[SQN+1];
static int    RATE[1024];
static double detExp(double x){ double y=x/1024,t=1,s=1; for(int i=1;i<12;i++){ t=t*y/i; s+=t; } for(int i=0;i<10;i++) s*=s; return s; }
static double detLn(double x){ double k=0; while(x>1.5){x/=2;k+=1;} while(x<0.75){x*=2;k-=1;}
    double z=(x-1)/(x+1),z2=z*z,t=z,s=0; for(int i=1;i<40;i+=2){ s+=t/i; t*=z2; } return 2*s+k*0.69314718055994530942; }
static void initTables(void){
    for(int i=0;i<4096;i++) STR[i]=(float)detLn((i+0.5)/(4095.5-i));
    for(int i=0;i<=SQN;i++) SQ[i]=(float)(1.0/(1.0+detExp(-(i*(24.0/SQN)-12.0))));
    for(int i=0;i<1024;i++) RATE[i]=(int)(65536.0/(i+1.6));
}
static float squash(float x){ if(x>11.99f)x=11.99f; if(x<-11.99f)x=-11.99f; return SQ[(int)((x+12.0f)*(SQN/24.0f)+0.5f)]; }

typedef struct {
    int dec; u32 x1,x2,xc; u8 *buf; size_t n,cap;          /* arithmetic coder */
    int nctx,limit; float lr;
    u32 *t[NIN]; u32 size[NIN]; u32 ix[NIN];               /* context tables   */
    float *w[2]; int sel[2],nsel[2];                       /* mixer weights    */
} Coder;

static void coderInit(Coder *c,int nctx,const u32 *sizes,int s0,int s1,int limit,float lr){
    memset(c,0,sizeof *c); c->nctx=nctx; c->limit=limit; c->lr=lr; c->x2=0xffffffffu;
    for(int i=0;i<nctx;i++){
        size_t n=(size_t)sizes[i]*NODES; c->size[i]=sizes[i];
        c->t[i]=(u32*)xcalloc(n,4); for(size_t k=0;k<n;k++) c->t[i][k]=1u<<31;
    }
    c->nsel[0]=s0; c->nsel[1]=s1;
    for(int m=0;m<2;m++){ size_t n=(size_t)c->nsel[m]*NODES*NIN; c->w[m]=(float*)xcalloc(n,4);
        for(size_t k=0;k<n;k++) c->w[m][k]=(int)(k%NIN)<nctx?1.15f/nctx:0.0f; }
}
static void coderFree(Coder *c){ for(int i=0;i<c->nctx;i++) free(c->t[i]); free(c->w[0]); free(c->w[1]); }

/* The raw bit coder is shared between several models, so it lives in "io". */
static void putByte(Coder *io,u8 b){
    if(io->n==io->cap){ io->cap=io->cap*2+65536; io->buf=(u8*)realloc(io->buf,io->cap); if(!io->buf) die("out of memory"); }
    io->buf[io->n++]=b;
}
static u32 getByte(Coder *io){ size_t i=io->n++; return i<io->cap?io->buf[i]:0; }
static int acBit(Coder *io,u32 p16,int y){                 /* p16 = P(1)*65536 */
    u32 mid=io->x1+(u32)(((u64)(io->x2-io->x1)*p16)>>16);
    if(io->dec) y=io->xc<=mid;
    if(y) io->x2=mid; else io->x1=mid+1;
    while(((io->x1^io->x2)&0xff000000u)==0){
        if(io->dec) io->xc=(io->xc<<8)|getByte(io); else putByte(io,(u8)(io->x2>>24));
        io->x1<<=8; io->x2=(io->x2<<8)|255;
    }
    return y;
}
static void acFlush(Coder *io){ for(int i=0;i<4;i++){ putByte(io,(u8)(io->x1>>24)); io->x1=(io->x1<<8)|255; } }
static void acStartDecode(Coder *io,u8 *b,size_t n){ io->dec=1; io->buf=b; io->cap=n; io->n=0; io->x1=0; io->x2=0xffffffffu; for(int i=0;i<4;i++) io->xc=(io->xc<<8)|getByte(io); }
static u32 rawBits(Coder *io,int n,u32 v){ u32 r=0; while(n-->0) r=(r<<1)|(u32)acBit(io,32768,(v>>n)&1); return r; }

static float dot8(const float *a,const float *b){
#ifdef USE_SSE
    __m128 s=_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(a),_mm_loadu_ps(b)),_mm_mul_ps(_mm_loadu_ps(a+4),_mm_loadu_ps(b+4)));
    float r[4]; _mm_storeu_ps(r,s); return (r[0]+r[1])+(r[2]+r[3]);
#else
    float r[4]; for(int i=0;i<4;i++){ float u=a[i]*b[i],v=a[i+4]*b[i+4]; r[i]=u+v; } return (r[0]+r[1])+(r[2]+r[3]);
#endif
}
static void axpy8(float *w,const float *x,float g){
#ifdef USE_SSE
    __m128 G=_mm_set1_ps(g);
    _mm_storeu_ps(w,_mm_add_ps(_mm_loadu_ps(w),_mm_mul_ps(_mm_loadu_ps(x),G)));
    _mm_storeu_ps(w+4,_mm_add_ps(_mm_loadu_ps(w+4),_mm_mul_ps(_mm_loadu_ps(x+4),G)));
#else
    for(int i=0;i<8;i++){ float t=x[i]*g; w[i]=w[i]+t; }
#endif
}

/* code one modelled binary decision */
static int mbit(Coder *io,Coder *c,int node,int y){
    u32 *s[NIN]; float st[NIN]={0};
    for(int i=0;i<c->nctx;i++){ s[i]=c->t[i]+(size_t)c->ix[i]*NODES+node; st[i]=STR[*s[i]>>20]; }
    if(c->nctx<NIN) st[NIN-1]=0.4f;
    float *w0=c->w[0]+((size_t)c->sel[0]*NODES+node)*NIN, *w1=c->w[1]+((size_t)c->sel[1]*NODES+node)*NIN;
    float d0=dot8(w0,st), d1=dot8(w1,st);
    float p=squash((d0+d1)*0.5f);
    int P=(int)(p*65536.0f); if(P<24)P=24; if(P>65512)P=65512;
    y=acBit(io,(u32)P,y);
    axpy8(w0,st,((float)y-squash(d0))*c->lr); axpy8(w1,st,((float)y-squash(d1))*c->lr);
    for(int i=0;i<c->nctx;i++){
        u32 v=*s[i]; int n=v&1023; i64 pr=v>>10;
        pr+=((((i64)y<<22)-y-pr)*RATE[n])>>16; if(n<c->limit) n++;
        *s[i]=((u32)pr<<10)|(u32)n;
    }
    return y;
}
/* code a magnitude: bit-length relative to an expected one, then mantissa */
static u32 codeMag(Coder *io,Coder *c,int e0,u32 m){
    int e=bitlen(m),k;
    if(e0>32) e0=32;
    if(e0==0 || mbit(io,c,0,e>=e0)){ k=e0; while(k<32 && mbit(io,c,1+k,e>k)) k++; }
    else { k=e0-1; while(k>0 && mbit(io,c,36+k,e<k)) k--; }
    e=k; if(e<2) return (u32)e;
    int rem=e-1, c15=MINI(e,15); u32 v=1;
    rem--; int b1=mbit(io,c,72+c15,(m>>rem)&1); v=v*2+(u32)b1;
    if(rem>0){ rem--; v=v*2+(u32)mbit(io,c,88+c15*2+b1,(m>>rem)&1); }
    if(rem>0){ u32 lo=rawBits(io,rem,m&((1u<<rem)-1)); v=(v<<rem)|lo; }
    return v;
}
/* quantised log2 of a non-negative float, 4 levels per octave, 0..n-1 */
static int qlog(float x,int n){
    union{float f;u32 u;} v; v.f=x+0.0625f; int r=(int)(v.u>>21)-(123<<2);
    return r<0?0:r>=n?n-1:r;
}

/* ===========================================================================
   2. Transforms
   =========================================================================== */
typedef struct { int n; double *c,*s; int *rev; } Fft;
static void fftInit(Fft *f,int n){
    f->n=n; f->c=(double*)xcalloc(n,8); f->s=(double*)xcalloc(n,8); f->rev=(int*)xcalloc(n,4);
    for(int i=0;i<n;i++){ f->c[i]=cos(2*PI*i/n); f->s[i]=-sin(2*PI*i/n); }
    for(int i=1,j=0;i<n;i++){ int b=n>>1; for(;j&b;b>>=1) j^=b; j^=b; f->rev[i]=j; }
}
static void fftFree(Fft *f){ free(f->c); free(f->s); free(f->rev); }
static void fft(const Fft *f,double *re,double *im){
    int n=f->n;
    for(int i=0;i<n;i++){ int j=f->rev[i]; if(i<j){ double t=re[i];re[i]=re[j];re[j]=t; t=im[i];im[i]=im[j];im[j]=t; } }
    for(int i=0;i+1<n;i+=2){ double a=re[i+1],b=im[i+1]; re[i+1]=re[i]-a; im[i+1]=im[i]-b; re[i]+=a; im[i]+=b; }
    for(int h=2;h<n;h*=2){ int st=n/(2*h);
        for(int i=0;i<n;i+=2*h) for(int k=0;k<h;k++){
            double wr=f->c[k*st],wi=f->s[k*st],*r1=re+i+k,*i1=im+i+k,*r2=r1+h,*i2=i1+h;
            double a=*r2*wr-*i2*wi,b=*r2*wi+*i2*wr; *r2=*r1-a; *i2=*i1-b; *r1+=a; *i1+=b;
        } }
}
/* orthonormal DCT-IV (its own inverse), length n, in place */
typedef struct { int n; Fft f; double *c,*s,*re,*im; } Dct4;
static void dctInit(Dct4 *d,int n){
    d->n=n; fftInit(&d->f,n/2); d->c=(double*)xcalloc(n/2,8); d->s=(double*)xcalloc(n/2,8); d->re=(double*)xcalloc(n/2,8); d->im=(double*)xcalloc(n/2,8);
    for(int i=0;i<n/2;i++){ d->c[i]=cos(PI*(4*i+1)/(4.0*n)); d->s[i]=-sin(PI*(4*i+1)/(4.0*n)); }
}
static void dctFree(Dct4 *d){ fftFree(&d->f); free(d->c); free(d->s); free(d->re); free(d->im); }
static void dct4(Dct4 *d,float *x){
    int n=d->n,h=n/2; double *re=d->re,*im=d->im,g=sqrt(2.0/n);
    for(int i=0;i<h;i++){ double a=x[2*i],b=x[n-1-2*i]; re[i]=a*d->c[i]-b*d->s[i]; im[i]=a*d->s[i]+b*d->c[i]; }
    fft(&d->f,re,im);
    for(int i=0;i<h;i++){ double a=re[i]*d->c[i]-im[i]*d->s[i],b=re[i]*d->s[i]+im[i]*d->c[i]; x[2*i]=(float)(a*g); x[n-1-2*i]=(float)(-b*g); }
}
/* time-domain aliasing as an orthogonal rotation across a block boundary;
   fold + DCT-IV is an MDCT, and the inverse rotation undoes it exactly */
static float *winTab[20];
static const float *window(int v){            /* Kaiser-Bessel-derived/sine hybrid, half length v/2 pairs */
    int l=bitlen((u32)v); if(winTab[l]) return winTab[l];
    float *w=(float*)xcalloc(v,4);
    for(int i=0;i<v/2;i++){
        double t=(v/2+i+0.5)/v, a=sin(PI/2*t), p=sin(PI/2*a*a), mix=0.5;
        double ang=mix*asin(p)+(1-mix)*PI/2*t;  /* between power-sine and sine; still power complementary */
        w[2*i]=(float)sin(ang); w[2*i+1]=(float)cos(ang);
    }
    return winTab[l]=w;
}
static void fold(float *x,int v,int inverse){  /* x points at the boundary */
    const float *w=window(v);
    for(int i=0;i<v/2;i++){ float a=x[-1-i],b=x[i],c=w[2*i],s=inverse?-w[2*i+1]:w[2*i+1];
        x[i]=c*b+s*a; x[-1-i]=c*a-s*b; }
}

/* ===========================================================================
   3. Layout shared by lossy encoder and decoder
   =========================================================================== */
#define LEVELS 5                          /* block lengths N, N/2 ... N/16 */
#define MAXB   80
#define PRR 0.015f   /* learning rate of the magnitude predictor */
typedef struct { int nb; int e[MAXB+1]; int g[MAXB+1]; } Bands;   /* bin edges, long-band index of each edge */
typedef struct { int start,lev; } Block;
typedef struct {
    int rate,ch,N,H; Bands b[LEVELS]; double hz[MAXB+1];
    Dct4 d[LEVELS]; u8 *bandOf[LEVELS];
} Layout;
static double bark(double f){ return 13*atan(0.00076*f)+3.5*atan((f/7500)*(f/7500)); }
static void layoutInit(Layout *L,int rate,int ch){
    memset(L,0,sizeof *L); L->rate=rate; L->ch=ch;
    L->N=2048; while(L->N<32768 && rate>L->N*30) L->N*=2; while(L->N>256 && rate<L->N*11) L->N/=2;
    L->H=L->N>>(LEVELS-1);
    double bw=rate/2.0/L->N; Bands *b=&L->b[0]; int e=0; b->nb=0; b->e[0]=0;
    while(e<L->N){
        int k=e+4; while(k<L->N && bark(k*bw)-bark(e*bw)<0.5) k++;
        if(L->N-k<8 || b->nb==MAXB-1) k=L->N;
        e=k; b->e[++b->nb]=e;
    }
    for(int i=0;i<=b->nb;i++){ b->g[i]=i; L->hz[i]=b->e[i]*bw; }
    for(int l=1;l<LEVELS;l++){ Bands *q=&L->b[l]; q->nb=0; q->e[0]=0; q->g[0]=0; int n=L->N>>l;
        for(int i=1;i<=b->nb;i++){ int x=i==b->nb?n:(b->e[i]+(1<<l>>1))>>l;
            if(x-q->e[q->nb]>=4 && (n-x>=4||i==b->nb)){ q->nb++; q->e[q->nb]=x; q->g[q->nb]=i; } }
        if(q->e[q->nb]!=n){ q->e[q->nb]=n; q->g[q->nb]=b->nb; } }
    for(int l=0;l<LEVELS;l++){ dctInit(&L->d[l],L->N>>l); L->bandOf[l]=(u8*)xcalloc(L->N>>l,1);
        for(int i=0;i<L->b[l].nb;i++) for(int k=L->b[l].e[i];k<L->b[l].e[i+1];k++) L->bandOf[l][k]=(u8)i; }
}
static void layoutFree(Layout *L){ for(int l=0;l<LEVELS;l++){ dctFree(&L->d[l]); free(L->bandOf[l]); } }

static float stepOf(int sf){               /* 2^(sf/4), bit-exact everywhere */
    static const float f[4]={1.0f,1.189207115f,1.414213562f,1.681792831f};
    return ldexpf(f[sf&3],(sf-(sf&3))/4);
}

/* ===========================================================================
   4. Lossy bitstream. One routine serves encoder and decoder.
   =========================================================================== */
typedef struct {            /* everything transmitted for one block */
    int zero[2][MAXB];      /* band has no coded coefficients (noise substituted) */
    int sf[2][MAXB];        /* zero: noise level; otherwise: step size (1.5 dB units) */
    int silent[2][MAXB];
    int nf[2][MAXB];        /* level used to fill isolated zeros, 0..7 */
    int rot[MAXB];          /* stereo rotation angle, pi/16 units, 0 = L/R */
    int *q[2];
} BlockData;

typedef struct {
    Coder io,coef,side;
    int psf[2][MAXB],pns[2][MAXB],pz[2][MAXB],psil[2][MAXB],pnf[2][MAXB],prot[MAXB];   /* previous block, long-band resolution */
    float *h1[2],*h2[2],*cur[2],*tmp; int hn;                          /* amplitude history */
    int plev; int noNf;
    float W[2][LEVELS][12];                                            /* online magnitude predictor */
} Stream;

static void streamInit(Stream *s,const Layout *L){
    static const u32 cs[7]={64*16,64*16,64*40,12*12*16,64*16*3,64*16,64*64};
    static const u32 ss[5]={16*MAXB,16*64*2,16*64,16*LEVELS*32,16*128};
    memset(s,0,sizeof *s);
    coderInit(&s->coef,7,cs,16,LEVELS*2*8,(int)700,(float)0.006);
    coderInit(&s->side,5,ss,16,16*LEVELS,(int)250,(float)0.015);
    s->io.x2=0xffffffffu;
    for(int c=0;c<2;c++){ s->h1[c]=(float*)xcalloc(L->N+8,4); s->h2[c]=(float*)xcalloc(L->N+8,4); s->cur[c]=(float*)xcalloc(L->N+8,4);
        for(int b=0;b<MAXB;b++){ s->psf[c][b]=s->pns[c][b]=-40; s->pz[c][b]=1; } }
    s->tmp=(float*)xcalloc(L->N+8,4); s->hn=L->N;
    for(int c=0;c<2;c++) for(int l=0;l<LEVELS;l++){ static const float w0[12]={.12f,.10f,.06f,.05f,.05f,.12f,.12f,.08f,.12f,.0f,.0f,.0f}; memcpy(s->W[c][l],w0,sizeof w0); }
}
static void streamFree(Stream *s){ coderFree(&s->coef); coderFree(&s->side); for(int c=0;c<2;c++){ free(s->h1[c]); free(s->h2[c]); free(s->cur[c]); } free(s->tmp); }

static int sideNum(Stream *s,int kind,int v,int band,int c1,int c2,int c3,int lev){
    Coder *c=&s->side;
    c->ix[0]=kind*MAXB+band; c->ix[1]=(kind*64+(c1&63))*2+(c2&1); c->ix[2]=kind*64+(c2&63); c->ix[3]=(kind*LEVELS+lev)*32+(c3&31); c->ix[4]=kind*128+(c1&7)*16+(c3&15);
    c->sel[0]=kind; c->sel[1]=kind*LEVELS+lev;
    u32 m=codeMag(&s->io,c,0,(u32)abs(v));
    if(m) return mbit(&s->io,c,126,v<0)?-(int)m:(int)m;
    return 0;
}
static int cl(int v,int n){ return v<-n?0:v>n?2*n:v+n; }

static void resize(float *a,float *t,int from,int to){
    if(from==to) return;
    if(from>to){ int r=from/to; for(int i=0;i<to;i++){ float s=0; for(int k=0;k<r;k++) s+=a[i*r+k]; t[i]=s/(float)r; } }
    else { int r=to/from; for(int i=0;i<to;i++) t[i]=a[i/r]; }
    memcpy(a,t,sizeof(float)*(size_t)to); for(int i=0;i<4;i++) a[to+i]=0;
}

static void codeBlock(Stream *s,const Layout *L,int lev,BlockData *B){
    const Bands *b=&L->b[lev]; int n=L->N>>lev, nch=L->ch;
    /* --- side information --- */
    if(nch==2){ int last=0; for(int i=0;i<b->nb;i++){ int g=b->g[i],p=s->prot[g];
        int same=!sideNum(s,0,B->rot[i]!=p,i,last,p!=0,s->pz[0][g]+2*s->pz[1][g],lev);
        if(same) B->rot[i]=p; else B->rot[i]=(sideNum(s,1,(B->rot[i]-p)&15,i,p,0,0,lev)+p)&15;
        last=(last*2+!same)&7; for(int k=g;k<b->g[i+1];k++) s->prot[k]=B->rot[i]; } }
    else memset(B->rot,0,sizeof B->rot);
    for(int c=0;c<nch;c++){
        int z1=0,d1=0,d2=0,n1=0,n2=0,lastnf=0;
        for(int i=0;i<b->nb;i++){
            int g=b->g[i],ge=b->g[i+1], up=MINI(ge,b->g[b->nb]-1);
            int other=c?B->zero[0][i]:0;
            int z=sideNum(s,2+c,B->zero[c][i],i,s->pz[c][g]*8+(z1&3)*2+s->pz[c][up],other*4+s->pz[c][g]*2+(z1&1),MINI(i/2,31),lev); z=z!=0;
            B->zero[c][i]=z; z1=(z1*2+z)&3;
            if(!z){
                B->silent[c][i]=0; int p=s->psf[c][g]; if(s->pz[c][g]&&i) p+=d1;
                int od=c&&!B->zero[0][i];
                int d=sideNum(s,4+c,B->sf[c][i]-p,i,cl(d1,3)*7+cl(d2,3),s->pz[c][g]*2+od,MINI(i/2,31),lev);
                B->sf[c][i]=p+d; d2=d1; d1=s->pz[c][g]?d1:d;
                if(!s->noNf){ B->nf[c][i]=sideNum(s,6+c,B->nf[c][i],i,s->pnf[c][g],lastnf,MINI(i/2,31),lev)&7; lastnf=B->nf[c][i]; }
                else B->nf[c][i]=0;
                for(int k=g;k<ge;k++){ s->psf[c][k]=B->sf[c][i]; s->pnf[c][k]=B->nf[c][i]; }
            } else {
                int sil=sideNum(s,8+c,B->silent[c][i],i,s->psil[c][g]*2+(i?B->silent[c][i-1]:0),s->psil[c][up],0,lev)!=0;
                B->silent[c][i]=sil; for(int k=g;k<ge;k++) s->psil[c][k]=sil;
                if(!sil){
                    int p=s->pns[c][g]; if(!s->pz[c][g]) p=s->psf[c][g]-8; 
                    int d=sideNum(s,10+c,B->sf[c][i]-p,i,cl(n1,3)*7+cl(n2,3),s->pz[c][g],MINI(i/2,31),lev);
                    B->sf[c][i]=p+d; n2=n1; n1=d;
                    for(int k=g;k<ge;k++) s->pns[c][k]=B->sf[c][i];
                }
            }
            for(int k=g;k<ge;k++) s->pz[c][k]=z;
        }
    }
    /* --- coefficients --- */
    for(int c=0;c<nch;c++){
        Coder *m=&s->coef; resize(s->h1[c],s->tmp,s->hn,n); resize(s->h2[c],s->tmp,s->hn,n);
        float *p1=s->h1[c],*p2=s->h2[c],*a=s->cur[c],*o=s->cur[0],*W=s->W[c][lev];
        for(int i=0;i<b->nb;i++){
            int k0=b->e[i],k1=b->e[i+1],*q=B->q[c];
            if(B->zero[c][i]){ float v=B->silent[c][i]?0.0f:stepOf(B->sf[c][i])*0.8f; for(int k=k0;k<k1;k++){ a[k]=v; q[k]=0; } continue; }
            float st=stepOf(B->sf[c][i]), inv=stepOf(-B->sf[c][i]); int pos=MINI(b->g[i]/2,39);
            for(int k=k0;k<k1;k++){
                float x[12];
                x[0]=k>0?a[k-1]*inv:0; x[1]=k>1?a[k-2]*inv:x[0]; x[2]=k>2?a[k-3]*inv:x[1]; x[3]=k>3?a[k-4]*inv:x[2];
                x[4]=p1[k]*inv; x[5]=(k>0?p1[k-1]:p1[0])*inv; x[6]=p1[k+1]*inv; x[7]=((k>1?p1[k-2]:p1[0])+p1[k+2])*0.5f*inv;
                x[8]=p2[k]*inv; x[9]=((k>0?p2[k-1]:p2[0])+p2[k+1])*0.5f*inv;
                if(c){ x[10]=o[k]*inv; x[11]=((k>0?o[k-1]:o[0])+o[k+1])*0.5f*inv; } else x[10]=x[11]=0;
                float e1=(x[0]*2+x[1])*(1.0f/3), ew=(x[0]+x[1]+x[2]+x[3])*0.25f, e2=(x[4]*2+x[5]+x[6])*0.25f, e3=(x[10]+x[11])*0.5f;
                float pr=0.02f; for(int j=0;j<12;j++) pr+=W[j]*x[j];
                if(pr<0.0f) pr=0.0f;
                int lc=qlog(pr,64),l1=qlog(e1,64),l2=qlog(e2,64),lw=qlog(ew,64),l3=c?qlog(e3,64):qlog((x[6]+x[7])*0.5f,64);
                m->ix[0]=l1*16+(l2>>2); m->ix[1]=l2*16+(l1>>2); m->ix[2]=lc*40+pos;
                int qa=k>0?abs(q[k-1]):0,qb=k>1?abs(q[k-2]):0;
                m->ix[3]=(MINI(qa,11)*12+MINI(qb,11))*16+(l2>>2);
                m->ix[4]=(l3*16+(lc>>2))*3+(c?1+(B->rot[i]!=0):0);
                m->ix[5]=lw*16+(qlog(x[8]*0.5f+x[9]*0.5f,64)>>2); m->ix[6]=lc*64+l3;
                m->sel[0]=lc>>2; m->sel[1]=(lev*2+c)*8+MINI(l2>>2,7);
                int e0=bitlen((u32)(pr+0.35f));
                int v=q[k]; u32 mag=codeMag(&s->io,m,e0,(u32)abs(v));
                if(mag) v=acBit(&s->io,32768,v<0)?-(int)mag:(int)mag; else v=0;
                q[k]=v;
                float t=mag?(float)mag:0.28f; a[k]=t*st;
                /* sign-of-error style normalised update of the predictor */
                float en=0.5f; for(int j=0;j<12;j++) en+=x[j]*x[j];
                float g=(t-pr)*PRR/en; for(int j=0;j<12;j++) W[j]+=g*x[j];
            }
        }
        for(int i=0;i<4;i++) a[n+i]=0;
    }
    for(int c=0;c<nch;c++){ float *t=s->h2[c]; s->h2[c]=s->h1[c]; s->h1[c]=s->cur[c]; s->cur[c]=t; }
    s->hn=n;
}
/* partition of one frame as a binary tree */
static void codePartition(Stream *s,const Layout *L,int lev,int *pos,u8 *levAt){
    int split=0;
    if(lev<LEVELS-1){ split=levAt[*pos]>lev; split=sideNum(s,12,split,lev,s->plev,0,0,lev)!=0; }
    if(split){ codePartition(s,L,lev+1,pos,levAt); codePartition(s,L,lev+1,pos,levAt); }
    else { int n=16>>lev; memset(levAt+*pos,lev,(size_t)n); *pos+=n; s->plev=lev; }
}

/* ===========================================================================
   5. Lossy decoder synthesis (also used by the encoder's self test)
   =========================================================================== */
typedef struct { float d[3]; } Centroid;         /* pull-in of reconstruction points for |q|=1,2,3+ */
static void dequant(const Layout *L,int lev,const BlockData *B,const Centroid *C,float *out[2],u32 *seed){
    const Bands *b=&L->b[lev];
    for(int i=0;i<b->nb;i++){
        for(int c=0;c<L->ch;c++){ float st=stepOf(B->sf[c][i]);
            for(int k=b->e[i];k<b->e[i+1];k++){
                int q=B->q[c][k]; float v;
                if(q){ int a=abs(q); v=((float)a-C->d[MINI(a,3)-1])*st; if(q<0) v=-v; }
                else {
                    float r; *seed=*seed*1664525u+1013904223u; r=((float)(*seed>>8)*(1.0f/8388608.0f)-1.0f)*1.7320508f;
                    v=B->zero[c][i]?(B->silent[c][i]?0.0f:r*st):r*st*(float)B->nf[c][i]*(1.0f/16);
                }
                out[c][k]=v;
            } }
        if(L->ch==2&&B->rot[i]){ float cs=(float)cos(PI*B->rot[i]/16),sn=(float)sin(PI*B->rot[i]/16);
            for(int k=b->e[i];k<b->e[i+1];k++){ float p=out[0][k],q=out[1][k]; out[0][k]=cs*p-sn*q; out[1][k]=sn*p+cs*q; } }
    }
}

/* ===========================================================================
   6. Psychoacoustic model
   =========================================================================== */
typedef struct { int slots; float *thr[2]; } Psy;       /* allowed noise density per coefficient [slot][long band] */
static double athPower(double f){                       /* absolute threshold; full-scale sine = 96 dB SPL */
    double k=MAXI(f,20)/1000, a=3.64*pow(k,-0.8)-6.5*exp(-0.6*(k-3.3)*(k-3.3))+0.001*pow(k,3.6);
    if(a>110) a=110; return 0.5*pow(10,(a-96)/10);
}
static void psyInit(Psy *P,const Layout *L,float *x[2],i64 total){
    int H=L->H,W=L->N,nb=L->b[0].nb,S=(int)(total/H); P->slots=S; double fs=L->rate;
    Fft fl,fsx; fftInit(&fl,W); fftInit(&fsx,2*H);
    double *wl=(double*)xcalloc(W,8),*wsx=(double*)xcalloc(2*H,8),sl=0,ss=0;
    for(int i=0;i<W;i++){ wl[i]=0.5-0.5*cos(2*PI*(i+0.5)/W); sl+=wl[i]*wl[i]; }
    for(int i=0;i<2*H;i++){ wsx[i]=0.5-0.5*cos(PI*(i+0.5)/H); ss+=wsx[i]*wsx[i]; }
    double *re=(double*)xcalloc(W,8),*im=(double*)xcalloc(W,8);
    const Bands *sb=&L->b[LEVELS-1]; int ng=sb->nb;
    double z[MAXB],cb[MAXB],ath[MAXB],fc[MAXB]; static double spr[MAXB][MAXB];
    double slopeUp=12,slopeDn=27,tmn=16,nmt=5.5;
    for(int b=0;b<nb;b++){ fc[b]=(L->hz[b]+L->hz[b+1])/2; z[b]=bark(fc[b]); cb[b]=25+75*pow(1+1.4e-6*fc[b]*fc[b],0.69);
        ath[b]=1e30; for(int i=0;i<=8;i++) ath[b]=MINI(ath[b],athPower(L->hz[b]+(L->hz[b+1]-L->hz[b])*i/8)); }
    for(int b=0;b<nb;b++) for(int a=0;a<nb;a++){ double d=z[b]-z[a]; spr[b][a]=pow(10,-(d>0?slopeUp*d:-slopeDn*d)/10); }
    int G=4,SL=S/G+1; float *es[2],*tl=(float*)xcalloc((size_t)SL*nb,4);
    double *pw=(double*)xcalloc(W/2+2,8),*cl1=(double*)xcalloc(W/2+2,8),*cp=(double*)xcalloc(W/2+2,8),*ton=(double*)xcalloc(W/2+2,8);
    /* short-time band energies, both channels through one complex FFT */
    for(int c=0;c<2;c++) es[c]=(float*)xcalloc((size_t)S*ng,4);
    for(int s=0;s<S;s++){ i64 o=(i64)s*H+H/2-H; if(!(s&255)) progress(0.03*s/S);
        for(int i=0;i<2*H;i++){ i64 t=o+i; double a=t>=0&&t<total?x[0][t]:0,b=L->ch==2&&t>=0&&t<total?x[1][t]:0; re[i]=a*wsx[i]; im[i]=b*wsx[i]; }
        fft(&fsx,re,im);
        for(int g=0;g<ng;g++) for(int k=sb->e[g];k<sb->e[g+1];k++){ int j=(2*H-k)&(2*H-1);
            double ar=re[k]+re[j],ai=im[k]-im[j],br=im[k]+im[j],bi=re[j]-re[k];
            es[0][(size_t)s*ng+g]+=(float)((ar*ar+ai*ai)/4); es[1][(size_t)s*ng+g]+=(float)((br*br+bi*bi)/4); }
    }
    double hw[17],hs=0; for(int i=0;i<17;i++){ hw[i]=pow(cos(PI*(i-8)/18.0),4); hs+=hw[i]; }
    for(int c=0;c<L->ch;c++){
        for(int s=0;s<SL;s++){ i64 o=(i64)s*G*H+G*H/2-W/2; if(!(s&63)) progress(0.03+0.04*(c*(double)SL+s)/(L->ch*(double)SL));
            for(int i=0;i<W;i++){ i64 t=o+i; re[i]=t>=0&&t<total?x[c][t]*wl[i]:0; im[i]=0; }
            fft(&fl,re,im); double nr=2/(W*sl); int M=W/2;
            for(int k=0;k<M;k++) pw[k]=(re[k]*re[k]+im[k]*im[k])*nr+1e-18;
            cl1[0]=cp[0]=0; for(int k=0;k<M;k++){ cl1[k+1]=cl1[k]+log(pw[k]); cp[k+1]=cp[k]+pw[k]; }
            double E[MAXB],A[MAXB];
            for(int b=0;b<nb;b++){
                double f0=L->hz[b]/(fs/W),f1=L->hz[b+1]/(fs/W),e=0; int i0=(int)f0,i1=MINI((int)ceil(f1),M);
                for(int k=i0;k<i1;k++) e+=pw[k]*(MINI(f1,k+1)-MAXI(f0,k)); E[b]=e;
                int mid=(i0+i1)/2,hw2=MAXI((i1-i0+1)/2,4),a=MAXI(mid-hw2,0),d=MINI(mid+hw2,M);
                double sfm=((cl1[d]-cl1[a])/(d-a)-log((cp[d]-cp[a])/(d-a)))*4.342945; double al=(-sfm-3.5)/14; A[b]=al<0?0:al>1?1:al;
            }
            for(int b=0;b<nb;b++){ double m=0,ma=0; for(int a=0;a<nb;a++){ double v=spr[b][a]*E[a]; m+=v; ma+=v*A[a]; }
                ma/=m+1e-30; double off=ma*(tmn+z[b]*-0.2)+(1-ma)*nmt;
                double T=m*pow(10,-off/10); T=MAXI(T,ath[b]*1.0);
                tl[(size_t)s*nb+b]=(float)(T*(fs/2)/cb[b]); }
        }
        P->thr[c]=(float*)xcalloc((size_t)S*nb,4);
        float *mk=(float*)xcalloc((size_t)S*ng,4); double fwd=pow(10,-1.2*(H/(double)fs*375)/10),bwd=0.05;
        for(int g=0;g<ng;g++){ for(int s=0;s<S;s++){ double v=es[c][(size_t)s*ng+g],p=s?mk[(size_t)(s-1)*ng+g]*fwd:0; mk[(size_t)s*ng+g]=(float)MAXI(v,p); }
            for(int s=0;s+1<S;s++){ double v=es[c][(size_t)(s+1)*ng+g]*bwd; if(v>mk[(size_t)s*ng+g]) mk[(size_t)s*ng+g]=(float)v; } }
        for(int s=0;s<S;s++) for(int g=0;g<ng;g++){
            double e=0; for(int i=0;i<17;i++){ int t=s+i-8; if(t>=0&&t<S) e+=hw[i]*es[c][(size_t)t*ng+g]; } e=e/hs+1e-18;
            double r=mk[(size_t)s*ng+g]/e*1.6; if(r>1)r=1; 
            for(int b=sb->g[g];b<sb->g[g+1];b++){ double T=tl[(size_t)(s/G)*nb+b]*r, fl0=ath[b]*(fs/2)/cb[b]; P->thr[c][(size_t)s*nb+b]=(float)MAXI(T,fl0); }
        }
        free(mk);
    }
    free(es[0]);free(es[1]);free(tl);free(pw);free(cl1);free(cp);free(ton);free(re);free(im);free(wl);free(wsx);fftFree(&fl);fftFree(&fsx);
}
/* threshold for every band of one block: power mean over the time it spans */
static void blockThr(const Psy *P,const Layout *L,int start,int lev,float T[2][MAXB]){
    const Bands *b=&L->b[lev]; int H=L->H,n=L->N>>lev,nb=L->b[0].nb; double pm=0.7;
    int s0=(start-n/4)/H,s1=(start+n+n/4+H-1)/H; if(s0<0)s0=0; if(s1>P->slots)s1=P->slots; if(s1<=s0) s0=s1-1;
    for(int c=0;c<L->ch;c++){ double lt[MAXB];
        for(int i=0;i<nb;i++){ double a=0; for(int s=s0;s<s1;s++) a+=pow(P->thr[c][(size_t)s*nb+i],-pm); lt[i]=a/(s1-s0); }
        for(int i=0;i<b->nb;i++){ double a=0; for(int g=b->g[i];g<b->g[i+1];g++) a+=lt[g]; T[c][i]=(float)pow(a/(b->g[i+1]-b->g[i]),-1/pm); } }
}

/* ===========================================================================
   7. Lossy encoder
   =========================================================================== */
typedef struct {
    Layout L; Psy P; i64 total; int frames; float *x[2];
    float *spec[LEVELS][2];        /* MDCT of the current frame at each block length (for the search) */
    u8 *lev;                       /* chosen level per 1/16 frame */
    Block *blk; int nblk; float *coef[2]; float (*thr)[2][MAXB];
    double wantPart;
} Enc;

static void encInit(Enc *e,const float *const pcm[2],i64 n,int ch,int rate){
    memset(e,0,sizeof *e); layoutInit(&e->L,rate,ch); int N=e->L.N,H=e->L.H;
    e->frames=(int)((n+2*H+N-1)/N); e->total=(i64)e->frames*N;
    for(int c=0;c<ch;c++){ e->x[c]=(float*)xcalloc((size_t)e->total,4); memcpy(e->x[c]+H,pcm[c],(size_t)n*4); }
    psyInit(&e->P,&e->L,e->x,e->total);
    for(int l=0;l<LEVELS;l++) for(int c=0;c<ch;c++) e->spec[l][c]=(float*)xcalloc((size_t)N,4);
    e->lev=(u8*)xcalloc((size_t)e->frames*16,1); e->blk=(Block*)xcalloc((size_t)e->frames*16,sizeof(Block)); e->thr=(float(*)[2][MAXB])xcalloc((size_t)e->frames*16,sizeof *e->thr);
    for(int c=0;c<ch;c++) e->coef[c]=(float*)xcalloc((size_t)e->total,4);
}
static void encFree(Enc *e){ for(int c=0;c<e->L.ch;c++){ free(e->x[c]); free(e->coef[c]); free(e->P.thr[c]); for(int l=0;l<LEVELS;l++) free(e->spec[l][c]); } free(e->lev); free(e->blk); free(e->thr); layoutFree(&e->L); }

/* step size squared from masking threshold and global noise offset G (dB) */
static float stepSq(float T,double G){ return (float)(12*T*pow(10,G/10)); }

static double nodeCost(Enc *e,i64 start,int lev,double g){
    const Bands *b=&e->L.b[lev]; float T[2][MAXB]; blockThr(&e->P,&e->L,(int)start,lev,T); double cost=0;
    for(int i=0;i<b->nb;i++){
        double bits=0; for(int c=0;c<e->L.ch;c++){ float iv=(float)(1/(12*T[c][i]*g)); const float *x=e->spec[lev][c]+start%e->L.N; float pr=1; 
            for(int k=b->e[i];k<b->e[i+1];k++){ pr*=1+x[k]*x[k]*iv*4; if(pr>1e15f){ bits+=log2(pr); pr=1; } } bits+=log2(pr); }
        cost+=0.5*bits+1.5*e->L.ch;
    }
    return cost;
}
static double bestTree(Enc *e,i64 start,int lev,double g,u8 *out){
    double c=nodeCost(e,start,lev,g); int n=16>>lev;
    if(lev<LEVELS-1){ u8 t[16]; int h=n/2; i64 hs=e->L.N>>(lev+1);
        double s=bestTree(e,start,lev+1,g,t)+bestTree(e,start+hs,lev+1,g,t+h);
        if(s*1.03+4<c){ memcpy(out,t,(size_t)n); return s; } }
    memset(out,lev,(size_t)n); return c;
}
/* every block length's spectrum of frame f, as if the whole file used that length */
static void frameSpectra(Enc *e,int f){
    static float t[2*32768]; int N=e->L.N; i64 s0=(i64)f*N;
    for(int c=0;c<e->L.ch;c++) for(int l=0;l<LEVELS;l++){
        int m=N>>l,pre=f?m/2:0,post=f+1<e->frames?m/2:0; float *s=t+N/2;
        memcpy(s-pre,e->x[c]+s0-pre,(size_t)(pre+N+post)*4);
        for(int b=f?0:m;b<(post?N+1:N);b+=m) fold(s+b,m,0);
        for(int b=0;b<N;b+=m) dct4(&e->L.d[l],s+b);
        memcpy(e->spec[l][c],s,(size_t)N*4);
    }
}
static void encPartition(Enc *e,double G){
    double g=pow(10,G/10); int H=e->L.H,N=e->L.N;
    for(int f=0;f<e->frames;f++){ progress(0.07+0.03*f/e->frames); frameSpectra(e,f); bestTree(e,(i64)f*N,0,g,e->lev+f*16); }
    e->nblk=0; for(int p=0;p<e->frames*16;){ int l=e->lev[p]; e->blk[e->nblk].start=p*H; e->blk[e->nblk++].lev=l; p+=16>>l; }
    for(int c=0;c<e->L.ch;c++){ float *y=e->coef[c]; memcpy(y,e->x[c],(size_t)e->total*4);
        for(int i=1;i<e->nblk;i++) fold(y+e->blk[i].start,N>>MAXI(e->blk[i].lev,e->blk[i-1].lev),0);
        for(int i=0;i<e->nblk;i++) dct4(&e->L.d[e->blk[i].lev],y+e->blk[i].start); }
    for(int i=0;i<e->nblk;i++) blockThr(&e->P,&e->L,e->blk[i].start,e->blk[i].lev,e->thr[i]);
}

typedef struct { double num[3],den[3]; } CentStat;
/* quantise one band with rate-distortion optimisation; returns 0 if everything became zero */
static int quantBand(const float *x,int n,float st,int *q,double lam,CentStat *cs){
    float a[4096*2+2]; float iv=1/st; int any=0; double gain=0,bits=0;
    if(n>8192) die("internal: band too wide");
    for(int i=0;i<n;i++) a[i+1]=fabsf(x[i])*iv; a[0]=a[1]; a[n+1]=a[n];
    float run=0; for(int i=0;i<MINI(n,4);i++) run+=a[i+1]; run/=(float)MINI(n,4);
    for(int i=0;i<n;i++){
        float v=a[i+1],mu=0.5f*run+0.25f*(a[i]+a[i+2])+0.02f; run+=0.2f*(v-run);
        int m=(int)(v+0.5f);
        if(m>0){
            if(m<12){ float b=log2f(1+1/mu); if(m==1) b+=1.2f; if(2*(v-m)+1<lam*b) m--; if(m){ bits+=b*m*0.8+0.3; gain+=v*v-(v-m)*(v-m); any=1; } }
            else { any=1; gain+=v*v; }
        }
        q[i]=x[i]<0?-m:m;
    }
    if(any&&gain<lam*bits*1.0){ any=0; }
    if(!any){ for(int i=0;i<n;i++) q[i]=0; return 0; }
    if(cs) for(int i=0;i<n;i++) if(q[i]){ int m=abs(q[i]),j=MINI(m,3)-1; cs->num[j]+=m-a[i+1]; cs->den[j]++; }
    return 1;
}

static void encBlock(Enc *e,Stream *s,int bi,double G,BlockData *B,CentStat *cs){
    const Layout *L=&e->L; int lev=e->blk[bi].lev; i64 start=e->blk[bi].start; const Bands *b=&L->b[lev];
    static float y[2][32768]; double lam=0.16; int nch=L->ch;
    double nfg=G>-4?MINI((G+4)/8,1)*0.5:0, pnsg=0.7;
    for(int i=0;i<b->nb;i++){
        int k0=b->e[i],k1=b->e[i+1],n=k1-k0,g=b->g[i]; float D[2]; const float *x0=e->coef[0]+start,*x1=nch==2?e->coef[1]+start:0;
        for(int c=0;c<nch;c++) D[c]=stepSq(e->thr[bi][c][i],G);
        B->rot[i]=0;
        if(nch==2){
            double a=0,d=0,r=0; for(int k=k0;k<k1;k++){ a+=x0[k]*x0[k]; d+=x1[k]*x1[k]; r+=x0[k]*x1[k]; }
            int A=(int)floor(0.5*atan2(2*r,a-d)/PI*16+0.5)&15, cand[4]={0,A,s->prot[g],4}; double best=1e30; float Dm=MINI(D[0],D[1]);
            for(int t=0;t<4;t++){ int R=cand[t]; if(t&&R==0) continue;
                float cr=(float)cos(PI*R/16),sr=(float)sin(PI*R/16),i0=4/(R?Dm:D[0]),i1=4/(R?Dm:D[1]),pr=1; double bits=0;
                for(int k=k0;k<k1;k++){ float u=cr*x0[k]+sr*x1[k],v=cr*x1[k]-sr*x0[k]; pr*=(1+u*u*i0)*(1+v*v*i1); if(pr>1e12f){ bits+=log2(pr); pr=1; } }
                bits=0.5*(bits+log2(pr)); if(R!=s->prot[g]) bits+=5; if(bits<best){ best=bits; B->rot[i]=R; } }
            if(B->rot[i]) D[0]=D[1]=Dm;
            float cr=(float)cos(PI*B->rot[i]/16),sr=(float)sin(PI*B->rot[i]/16);
            for(int k=k0;k<k1;k++){ y[0][k]=cr*x0[k]+sr*x1[k]; y[1][k]=cr*x1[k]-sr*x0[k]; }
        } else memcpy(y[0]+k0,x0+k0,(size_t)n*4);
        for(int c=0;c<nch;c++){
            double want=2*log2(D[c]); int sf=(int)floor(want+0.5); if(!s->pz[c][g] && fabs(want-s->psf[c][g])<0.9) sf=s->psf[c][g];
            if(sf<-160) sf=-160; float st=stepOf(sf); int *q=B->q[c]+k0; B->silent[c][i]=0; B->nf[c][i]=0;
            int any=quantBand(y[c]+k0,n,st,q,lam,cs); B->zero[c][i]=!any;
            double en=0; int nz=0; for(int k=0;k<n;k++) if(!q[k]){ en+=y[c][k0+k]*y[c][k0+k]; nz++; }
            if(any){ B->sf[c][i]=sf; if(nfg>0&&nz){ int v=(int)(sqrt(en/nz)/st*nfg*16+0.5); B->nf[c][i]=MINI(v,7); } }
            else { double lv=sqrt(en/n)*pnsg; double w=lv>0?4*log2(lv):-999; 
                if(w<-72||L->hz[g]>20000||pnsg<=0||lv*lv<0.02*e->thr[bi][c][i]){ B->silent[c][i]=1; B->sf[c][i]=0; }
                else { int v=(int)floor(w+0.5); if(s->pz[c][g]&&!s->psil[c][g]&&fabs(w-s->pns[c][g])<1.6) v=s->pns[c][g]; B->sf[c][i]=v; } }
        }
    }
}
static u8 *encPass(Enc *e,double G,size_t *size,Centroid *C,int pass){
    const Layout *L=&e->L; Stream *s=(Stream*)xcalloc(1,sizeof *s); streamInit(s,L); s->noNf=G<=-4;
    BlockData *B=(BlockData*)xcalloc(1,sizeof *B); for(int c=0;c<2;c++) B->q[c]=(int*)xcalloc(L->N,4);
    CentStat cs; memset(&cs,0,sizeof cs); int bi=0;
    double done=1-pow(0.6,pass),todo=1-pow(0.6,pass+1)-done;   /* the number of passes is not known in advance */
    for(int f=0;f<e->frames;f++){ int p=0; u8 *lv=e->lev+f*16; progress(0.1+0.9*(done+todo*f/e->frames)); codePartition(s,L,0,&p,lv);
        for(p=0;p<16;p+=16>>lv[p],bi++){ encBlock(e,s,bi,G,B,&cs); codeBlock(s,L,lv[p],B); } }
    acFlush(&s->io); for(int i=0;i<3;i++){ double v=cs.den[i]>0?cs.num[i]/cs.den[i]:0; C->d[i]=(float)(floor(MINI(MAXI(v,-0.45),0.45)*256+0.5)/256); }
    u8 *out=s->io.buf; *size=s->io.n; free(B->q[0]); free(B->q[1]); free(B); streamFree(s); free(s); return out;
}

static void lossyDecode(u8 *buf,size_t n,float *pcm[2],i64 len,int ch,int rate,const Centroid *C,int noNf){
    Layout L; layoutInit(&L,rate,ch); int N=L.N,H=L.H,frames=(int)((len+2*H+N-1)/N); i64 total=(i64)frames*N;
    Stream *s=(Stream*)xcalloc(1,sizeof *s); streamInit(s,&L); s->noNf=noNf; acStartDecode(&s->io,buf,n);
    BlockData *B=(BlockData*)xcalloc(1,sizeof *B); float *y[2]={0,0}; for(int c=0;c<2;c++) B->q[c]=(int*)xcalloc(N,4);
    for(int c=0;c<ch;c++) y[c]=(float*)xcalloc((size_t)total,4);
    u32 seed=1; int prev=-1;
    for(int f=0;f<frames;f++){ u8 lv[16]; int p=0; progress((double)f/frames); codePartition(s,&L,0,&p,lv);
        for(p=0;p<16;p+=16>>lv[p]){ i64 st=(i64)f*N+p*H; float *o[2]={y[0]+st,ch==2?y[1]+st:0};
            codeBlock(s,&L,lv[p],B); dequant(&L,lv[p],B,C,o,&seed);
            for(int c=0;c<ch;c++){ dct4(&L.d[lv[p]],o[c]); if(st) fold(o[c],N>>MAXI(lv[p],prev),1); }
            prev=lv[p]; } 
        if(s->io.n>n+64) die("file is truncated or corrupt"); }
    for(int c=0;c<ch;c++){ memcpy(pcm[c],y[c]+H,(size_t)len*4); free(y[c]); }
    free(B->q[0]); free(B->q[1]); free(B); streamFree(s); free(s); layoutFree(&L);
}

/* ===========================================================================
   8. Lossless coder
   =========================================================================== */
#ifndef OLSMAX
#define OLSMAX 32
#endif
typedef struct { int n,cnt; double w[OLSMAX],b[OLSMAX],x[OLSMAX],R[OLSMAX][OLSMAX]; } Ols;   /* recursive least squares by covariance tracking */
static double olsPredict(Ols *o){ double s0=0,s1=0; for(int i=0;i<o->n;i+=2){ s0+=o->w[i]*o->x[i]; s1+=o->w[i+1]*o->x[i+1]; } return s0+s1; }
static void olsUpdate(Ols *o,double y,double lambda,int every,double weight){
    int n=o->n; double g=(1-lambda)*weight;
    for(int i=0;i<n;i++){ double xi=o->x[i]*g,*R=o->R[i]; int j=0;
#ifdef USE_SSE
        __m128d X=_mm_set1_pd(xi),La=_mm_set1_pd(lambda); for(;j<=i;j+=2) _mm_storeu_pd(R+j,_mm_add_pd(_mm_mul_pd(_mm_loadu_pd(R+j),La),_mm_mul_pd(X,_mm_loadu_pd(o->x+j))));
#else
        for(;j<=(i|1);j++){ double a=R[j]*lambda,b=xi*o->x[j]; R[j]=a+b; }
#endif
        { double a=o->b[i]*lambda,b=xi*y; o->b[i]=a+b; } }
    if(++o->cnt<every) return; o->cnt=0;
    static double C[OLSMAX][OLSMAX]; const double reg=1e-2; double z[OLSMAX],inv[OLSMAX];
    for(int i=0;i<n;i++) for(int j=0;j<=i;j++){
        double s=o->R[i][j]; if(i==j) s+=reg; 
        double s0=0,s1=0; int k=0; for(;k+1<j;k+=2){ s0+=C[i][k]*C[j][k]; s1+=C[i][k+1]*C[j][k+1]; } if(k<j) s0+=C[i][k]*C[j][k]; s-=s0+s1;
        if(i==j){ if(!(s>1e-9)) return; C[i][i]=sqrt(s); inv[i]=1/C[i][i]; } else C[i][j]=s*inv[j]; }
    for(int i=0;i<n;i++){ double s=o->b[i]; for(int k=0;k<i;k++) s-=C[i][k]*z[k]; z[i]=s*inv[i]; }
    for(int i=n-1;i>=0;i--){ double s=z[i]; for(int k=i+1;k<n;k++) s-=C[k][i]*o->w[k]; o->w[i]=s*inv[i]; }
}
typedef struct { int n,pos; float mu,pw,*w,*h; } Nlms;     /* history kept twice so it is always contiguous */
static void nlmsInit(Nlms *f,int n,float mu){ f->n=n; f->pos=0; f->mu=mu; f->pw=0; f->w=(float*)xcalloc(n,4); f->h=(float*)xcalloc(2*n,4); }
static float nlmsPredict(const Nlms *f){ const float *h=f->h+f->pos; 
#ifdef USE_SSE
    __m128 s=_mm_setzero_ps(); for(int i=0;i<f->n;i+=4) s=_mm_add_ps(s,_mm_mul_ps(_mm_loadu_ps(f->w+i),_mm_loadu_ps(h+i))); float r[4]; _mm_storeu_ps(r,s);
#else
    float r[4]={0}; for(int i=0;i<f->n;i+=4) for(int k=0;k<4;k++){ float t=f->w[i+k]*h[i+k]; r[k]=r[k]+t; }
#endif
    return (r[0]+r[1])+(r[2]+r[3]); }
static void nlmsUpdate(Nlms *f,float x,float err){
    float *h=f->h+f->pos,g=f->mu*err/(f->pw+0.5f*(float)f->n);
#ifdef USE_SSE
    __m128 Gv=_mm_set1_ps(g); for(int i=0;i<f->n;i+=4) _mm_storeu_ps(f->w+i,_mm_add_ps(_mm_loadu_ps(f->w+i),_mm_mul_ps(Gv,_mm_loadu_ps(h+i))));
#else
    for(int i=0;i<f->n;i++){ float t=g*h[i]; f->w[i]=f->w[i]+t; }
#endif
    float old=h[f->n-1]; f->pos=f->pos?f->pos-1:f->n-1; f->h[f->pos]=x; f->h[f->pos+f->n]=x;
    { float a=x*x,b=old*old; f->pw=f->pw+a; f->pw=f->pw-b; if(f->pw<0) f->pw=0; }
}
#define CASC 4
typedef struct { Ols o; Nlms f[CASC]; double sc[CASC+1]; float a1,a2,a3; int l1,l2; } LsChan;

static void losslessCode(Coder *io,int32_t *pcm[2],i64 n,int ch,int bits,u32 gcd){
    static const u32 cs[7]={128*16,128*16,128*16,128*16,128*16,40*40,128*16}; Coder m; coderInit(&m,7,cs,32,256,(int)1000,(float)0.0015);
    static const int len[CASC]={1024,256,32,16}; const float mu[CASC]={(float)0.03,(float)0.03,(float)0.01,(float)0.01};
    LsChan *C=(LsChan*)xcalloc(2,sizeof *C); int own=ch==2?(int)16:OLSMAX,every=(int)4; double lambda=0.999;
    const i64 lo=-((i64)1<<(bits-1))/(i64)gcd,hi=(((i64)1<<(bits-1))-1)/(i64)gcd; double scale=(bits>16?1.0/(double)((i64)1<<(bits-16)):1.0)*(double)gcd;
    for(int c=0;c<ch;c++){ C[c].o.n=OLSMAX; for(int i=0;i<CASC;i++) nlmsInit(&C[c].f[i],len[i],mu[i]); for(int i=0;i<=CASC;i++) C[c].sc[i]=1; C[c].a1=C[c].a2=C[c].a3=64; }
    for(i64 t=0;t<n;t++) for(int c=0;c<ch;c++){
        if(!(t&4095)&&!c) progress((double)t/(double)n);
        if(io->dec&&io->n>io->cap+64) die("file is truncated or corrupt");
        LsChan *k=&C[c]; Ols *o=&k->o; int oc=1-c;
        for(int i=0;i<own;i++) o->x[i]=t-1-i>=0?pcm[c][t-1-i]*scale:0;
        for(int i=own;i<OLSMAX;i++){ i64 j=t-(i-own)-(c?0:1); o->x[i]=j>=0?pcm[oc][j]*scale:0; }
        double p0=olsPredict(o),P=p0; float fp[CASC];
        for(int i=0;i<CASC;i++){ fp[i]=nlmsPredict(&k->f[i]); P+=fp[i]; }
        double Pf=P/scale; i64 pi=(i64)floor(Pf+0.5); if(!(Pf>-4e9&&Pf<4e9)) pi=0; if(pi<lo)pi=lo; if(pi>hi)pi=hi;
        /* residual, with contexts from recent residual magnitudes */
        float oth=c?(float)abs(C[0].l1):C[1%ch].a1; int L2=qlog(k->a2,128),L1=qlog(k->a1,128),L3=qlog(k->a3,128),LO=qlog(oth,128),LZ=qlog((float)abs(k->l1),128);
        float mixv=k->a1*0.35f+k->a2*0.45f+k->a3*0.2f; int LC=qlog(mixv,128), LA=qlog(C[1%ch?oc:0].a2,128);
        #define REL(a,b) (MINI(MAXI(((a)-(b))/2+8,0),15))
        m.ix[0]=L2*16+REL(L1,L2); m.ix[1]=L3*16+REL(L2,L3); m.ix[2]=L1*16+REL(LZ,L1); m.ix[3]=LC*16+REL(LO,LA); m.ix[4]=LC*16+REL(L2,L3); m.ix[5]=MINI(bitlen((u32)abs(k->l1)),39)*40+MINI(bitlen((u32)abs(k->l2)),39); m.ix[6]=LO*16+REL(LC,LO);
        m.sel[0]=MINI(L2>>2,31); m.sel[1]=LC*2+c;
        int e0=bitlen((u32)(mixv*1.0f)); i64 r=io->dec?0:pcm[c][t]-pi; u32 mag=codeMag(io,&m,e0,(u32)(r<0?-r:r)); if(mag) r=acBit(io,32768,r<0)?-(i64)mag:(i64)mag; else r=0;
        i64 v=pi+r; if(io->dec) pcm[c][t]=(int32_t)v;
        float am=(float)mag; { float d=am-k->a1; k->a1+=d*0.12f; d=am-k->a2; k->a2+=d*0.03f; d=am-k->a3; k->a3+=d*0.004f; }
        k->l2=k->l1; k->l1=(int)MINI(mag,0x3fffffffu);
        double xv=(double)v*scale,res=xv-p0; { double q=(k->a2*0.7+k->a1*0.3)*scale+0.3; olsUpdate(o,xv,lambda,every,1/q); }
        for(int i=0;i<CASC;i++){ float in=(float)res,er=in-fp[i]; nlmsUpdate(&k->f[i],in,er); res=res-fp[i]; }
    }
    for(int c=0;c<ch;c++) for(int i=0;i<CASC;i++){ free(C[c].f[i].w); free(C[c].f[i].h); } free(C); coderFree(&m);
}

/* ===========================================================================
   9. WAV / raw PCM input and output
   =========================================================================== */
typedef struct { int ch,rate,bits,isFloat; i64 n; u8 *file; size_t fileLen; size_t off,dataLen; } Wav;
static u32 rd(const u8 *p,int n){ u32 v=0; for(int i=0;i<n;i++) v|=(u32)p[i]<<(8*i); return v; }
static void wr(u8 *p,int n,u64 v){ for(int i=0;i<n;i++) p[i]=(u8)(v>>(8*i)); }
static u8 *readFile(const char *fn,size_t *len){
    FILE *f=openFile(fn,"rb"); if(!f){ fprintf(stderr,"vrac: cannot open %s\n",fn); exit(1); }
    size_t cap=1<<20,n=0,k; u8 *b=(u8*)malloc(cap); if(!b) die("out of memory");
    while((k=fread(b+n,1,cap-n,f))>0){ n+=k; if(n==cap){ cap*=2; b=(u8*)realloc(b,cap); if(!b) die("out of memory"); } }
    fclose(f); *len=n; return b;
}
static void writeFile(const char *fn,const u8 *a,size_t na,const u8 *b,size_t nb,const u8 *c,size_t nc){
    FILE *f=openFile(fn,"wb"); if(!f){ fprintf(stderr,"vrac: cannot write %s\n",fn); exit(1); }
    if((na&&fwrite(a,1,na,f)!=na)||(nb&&fwrite(b,1,nb,f)!=nb)||(nc&&fwrite(c,1,nc,f)!=nc)||fclose(f)) die("write failed (disk full?)");
}
static void parseWav(Wav *w,const char *fn,int raw,int rrate,int rbits,int rch){
    memset(w,0,sizeof *w); w->file=readFile(fn,&w->fileLen); const u8 *b=w->file; size_t n=w->fileLen;
    if(raw){ w->rate=rrate; w->bits=rbits; w->ch=rch; w->off=0; w->dataLen=n; }
    else {
        if(n<12||memcmp(b,"RIFF",4)||memcmp(b+8,"WAVE",4)) die("input is not a WAV file (for headerless PCM use --raw RATE BITS CHANNELS)");
        size_t p=12; int tag=0;
        while(p+8<=n){ size_t sz=rd(b+p+4,4);
            if(!memcmp(b+p,"fmt ",4)&&sz>=16&&p+8+sz<=n){ tag=(int)rd(b+p+8,2); w->ch=(int)rd(b+p+10,2); w->rate=(int)rd(b+p+12,4); w->bits=(int)rd(b+p+22,2); if(tag==0xFFFE&&sz>=26) tag=(int)rd(b+p+32,2); }
            if(!memcmp(b+p,"data",4)){ w->off=p+8; w->dataLen=MINI(sz,n-w->off); break; }
            p+=8+sz+(sz&1); }
        if(!w->off) die("WAV file has no data chunk"); w->isFloat=tag==3; if(tag!=1&&tag!=3) die("WAV is not uncompressed PCM");
    }
    if(w->ch<1||w->ch>2) die("only mono and stereo are supported"); if(w->rate<8000||w->rate>768000) die("unsupported sample rate");
    if(w->isFloat?w->bits!=32:(w->bits!=8&&w->bits!=16&&w->bits!=24&&w->bits!=32)) die("unsupported sample format");
    int fs=w->ch*w->bits/8; w->n=(i64)(w->dataLen/(size_t)fs); w->dataLen=(size_t)w->n*(size_t)fs;
}
static int32_t getInt(const u8 *p,int bits){ if(bits==8) return (int32_t)p[0]-128; u32 v=rd(p,bits/8)<<(32-bits); return (int32_t)v>>(32-bits); }
static void putInt(u8 *p,int bits,i64 v){ if(bits==8) v+=128; wr(p,bits/8,(u64)v); }
static size_t makeHeader(u8 *h,int ch,int rate,int bits,int isFloat,u64 data){
    memcpy(h,"RIFF",4); wr(h+4,4,MINI(data+36,0xffffffffu)); memcpy(h+8,"WAVEfmt ",8); wr(h+16,4,16); wr(h+20,2,isFloat?3:1); wr(h+22,2,(u64)ch); wr(h+24,4,(u64)rate);
    wr(h+28,4,(u64)rate*(u64)ch*(u64)bits/8); wr(h+32,2,(u64)ch*(u64)bits/8); wr(h+34,2,(u64)bits); memcpy(h+36,"data",4); wr(h+40,4,MINI(data,0xffffffffu)); return 44;
}

/* ===========================================================================
   10. Container
   Header (40 bytes): "VRAC" ver mode ch bits | rate | samples(8) | payload(8)
                      crc | p0 p1 p2 flags | extra(4)
   mode 0 lossy, 1 lossless, 2 stored. Lossless keeps the WAV's other chunks.
   =========================================================================== */
#define HDR 40
typedef struct { int mode,ch,bits,rate,isFloat; i64 n; u64 payload; u32 crc; int8_t p[3]; u8 flags; u32 extra; } Head;
static void putHead(u8 *h,const Head *H){ memcpy(h,"VRAC",4); h[4]=1; h[5]=(u8)H->mode; h[6]=(u8)(H->ch|(H->isFloat<<4)); h[7]=(u8)H->bits; wr(h+8,4,(u32)H->rate); wr(h+12,8,(u64)H->n); wr(h+20,8,H->payload); wr(h+28,4,H->crc); for(int i=0;i<3;i++) h[32+i]=(u8)H->p[i]; h[35]=H->flags; wr(h+36,4,H->extra); }
static void getHead(const u8 *h,size_t len,Head *H){
    if(len<HDR||memcmp(h,"VRAC",4)) die("not a VRAC file"); if(h[4]!=1) die("file was made by a newer version");
    H->mode=h[5]; H->ch=h[6]&15; H->isFloat=h[6]>>4; H->bits=h[7]; H->rate=(int)rd(h+8,4); H->n=(i64)(rd(h+12,4)|(u64)rd(h+16,4)<<32); H->payload=rd(h+20,4)|(u64)rd(h+24,4)<<32; H->crc=rd(h+28,4);
    for(int i=0;i<3;i++) H->p[i]=(int8_t)h[32+i]; H->flags=h[35]; H->extra=rd(h+36,4);
    if(H->ch<1||H->ch>2||H->rate<8000||H->rate>768000||H->n<0||H->n>((i64)1<<33)||H->mode>1||(H->bits!=8&&H->bits!=16&&H->bits!=24&&H->bits!=32)) die("damaged header");
    if((u64)len<HDR+(u64)H->extra+H->payload) die("file is truncated");
}
static double now(void){ return (double)clock()/CLOCKS_PER_SEC; }
static int quiet; static double lastNoise;

static u8 *doLossless(const Wav *w,size_t *outLen,Head *H){
    const u8 *d=w->file+w->off; int B=w->bits/8; int32_t *x[2]={0,0};
    for(int c=0;c<w->ch;c++){ x[c]=(int32_t*)xcalloc((size_t)w->n,4); for(i64 i=0;i<w->n;i++) x[c][i]=getInt(d+(i*w->ch+c)*B,w->bits); }
    u32 g=0;                                  /* unused low bits or a fixed gain leave a common factor: divide it out */
    for(int c=0;c<w->ch;c++) for(i64 i=0;i<w->n&&g!=1;i++){ u32 a=x[c][i]<0?0u-(u32)x[c][i]:(u32)x[c][i]; while(a){ u32 t=g%a; g=a; a=t; } }
    if(g==0||g>0x7fffffffu) g=1;
    if(g>1) for(int c=0;c<w->ch;c++) for(i64 i=0;i<w->n;i++) x[c][i]/=(int32_t)g;
    Coder io; memset(&io,0,sizeof io); io.x2=0xffffffffu; losslessCode(&io,x,w->n,w->ch,w->bits,g); acFlush(&io); free(x[0]); free(x[1]);
    size_t tail=w->fileLen-w->off-w->dataLen, ex=w->off+tail; if(ex>0x7fffffff) die("metadata too large");
    u8 *e=(u8*)xcalloc(ex+8,1); wr(e,4,w->off); wr(e+4,4,g); memcpy(e+8,w->file,w->off); memcpy(e+8+w->off,d+w->dataLen,tail);
    H->mode=1; H->crc=crc32(0,d,w->dataLen); H->extra=(u32)(ex+8); H->payload=io.n;
    u8 *o=(u8*)xcalloc(HDR+ex+8+io.n,1); putHead(o,H); memcpy(o+HDR,e,ex+8); memcpy(o+HDR+ex+8,io.buf,io.n); *outLen=HDR+ex+8+io.n; free(e); free(io.buf); return o;
}
static u8 *doLossy(const Wav *w,double ratio,double G0,int fixedG,size_t *outLen,Head *H){
    const u8 *d=w->file+w->off; int B=w->bits/8; float *x[2]={0,0};
    for(int c=0;c<w->ch;c++){ x[c]=(float*)xcalloc((size_t)w->n,4); for(i64 i=0;i<w->n;i++){ const u8 *p=d+(i*w->ch+c)*B; float v; if(w->isFloat){ u32 u=rd(p,4); memcpy(&v,&u,4); if(!(v>-1e6f&&v<1e6f)) v=0; } else v=(float)(getInt(p,w->bits)/(double)((i64)1<<(w->bits-1))); x[c][i]=v; } }
    Enc e; const float *cx[2]={x[0],x[1]}; encInit(&e,cx,w->n,w->ch,w->rate); free(x[0]); free(x[1]);
    double target=w->dataLen/ratio-HDR, kbps=target*8/MAXI(w->n,1)*w->rate/1000;
    double G=fixedG?G0:MINI(MAXI(24-9*log2(MAXI(kbps,8)/24),-60),30),lo=-110,hi=60,flo=0,fhi=0; if(target<16) target=16;
    u8 *best=0; size_t bl=0; Centroid C={{0}},bc={{0}}; double bG=0,be=1e9; encPartition(&e,G); double partG=G;
    for(int it=0;it<16;it++){
        size_t n; u8 *o=encPass(&e,G,&n,&C,it); double err=log(n/target);
        if(!quiet&&!fixedG) fprintf(stderr,"  pass %d: noise %+6.2f dB vs masking -> %.3f:1\n",it+1,G,w->dataLen/(double)(n+HDR));
        double score=err>0?err*4:-err; if(fixedG||score<be||!best){ free(best); best=o; bl=n; bc=C; bG=G; be=score; } else free(o);
        if(fixedG||(err<=0.0005&&err>-0.004)) break;
        if(fabs(G-partG)>1.5&&it<8){ /* block choice depends on the operating point */
            double ng=G+err*(G>0?9:12); if(ng>hi)ng=(G+hi)/2; if(ng<lo)ng=(G+lo)/2; 
            if(fabs(err)<0.25){ encPartition(&e,ng); partG=ng; lo=-110; hi=60; flo=fhi=0; if(it) be=1e9; G=ng; continue; } }
        if(err>0){ lo=G; flo=err; } else { hi=G; fhi=err; }
        if(hi-lo<0.01) break;
        if(flo!=0&&fhi!=0){ double t=flo/(flo-fhi); t=MINI(MAXI(t,0.03),0.97); G=lo+(hi-lo)*t; }
        else { G+=(err+(err>0?0.01:-0.01))*(G>0?9:12); if(G>=hi) G=(lo+hi)/2; if(G<=lo) G=(lo+hi)/2; }
    }
    encFree(&e); H->mode=0; H->payload=bl; H->crc=crc32(0,best,bl); H->extra=0; for(int i=0;i<3;i++) H->p[i]=(int8_t)floor(bc.d[i]*256+0.5); H->flags=bG<=-4; lastNoise=bG;
    if(!quiet) fprintf(stderr,"  noise level %+.1f dB relative to estimated masking threshold%s\n",bG,bG<-3?" (model predicts inaudible)":bG<3?" (near the audibility limit)":"");
    u8 *o=(u8*)xcalloc(HDR+bl,1); putHead(o,H); memcpy(o+HDR,best,bl); free(best); *outLen=HDR+bl; return o;
}
/* returns PCM data bytes; header/trailer through pre/post */
static u8 *decodeAll(const u8 *f,size_t len,Head *H,size_t *dl){
    getHead(f,len,H); int B=H->bits/8; size_t n=(size_t)H->n*(size_t)H->ch*(size_t)B; u8 *d=(u8*)xcalloc(n+1,1); *dl=n; u8 *pay=(u8*)f+HDR+H->extra;
    if(H->mode==1){ int32_t *x[2]={0,0}; for(int c=0;c<H->ch;c++) x[c]=(int32_t*)xcalloc((size_t)H->n,4);
        Coder io; memset(&io,0,sizeof io); if(H->extra<8) die("damaged header"); u32 g=rd(f+HDR+4,4); if(g<1||g>0x7fffffffu) die("damaged header");
        acStartDecode(&io,pay,(size_t)H->payload); losslessCode(&io,x,H->n,H->ch,H->bits,g);
        for(int c=0;c<H->ch;c++){ for(i64 i=0;i<H->n;i++) putInt(d+(i*H->ch+c)*B,H->bits,(i64)x[c][i]*g); free(x[c]); }
        if(crc32(0,d,n)!=H->crc) die("checksum mismatch: file damaged, or built with unsafe floating-point options");
    } else {
        if(crc32(0,pay,(size_t)H->payload)!=H->crc) die("checksum mismatch: file is damaged");
        Centroid C; for(int i=0;i<3;i++) C.d[i]=H->p[i]/256.0f; float *x[2]={0,0}; for(int c=0;c<H->ch;c++) x[c]=(float*)xcalloc((size_t)H->n,4);
        lossyDecode(pay,(size_t)H->payload,x,H->n,H->ch,H->rate,&C,H->flags&1); double m=(double)((i64)1<<(H->bits-1));
        for(int c=0;c<H->ch;c++){ for(i64 i=0;i<H->n;i++){ u8 *p=d+(i*H->ch+c)*B; if(H->isFloat){ u32 u; memcpy(&u,&x[c][i],4); wr(p,4,u); } else { double v=floor(x[c][i]*m+0.5); if(v>m-1)v=m-1; if(v<-m)v=-m; putInt(p,H->bits,(i64)v); } } free(x[c]); }
    }
    return d;
}

static void usage(void){
    puts("VRAC - Variable Ratio Audio Codec\n\n"
         "  vrac -r RATIO  in.wav out.vrac     compress to RATIO:1, e.g. -r 8 (any value, 1.5 to 100)\n"
         "  vrac -b KBPS   in.wav out.vrac     compress to an average bit rate\n"
         "  vrac -q DB     in.wav out.vrac     constant quality: noise vs masking threshold, e.g. -q -6\n"
         "  vrac -l        in.wav out.vrac     lossless, bit-identical file back\n"
         "  vrac -d        in.vrac out.wav     decompress\n"
         "  vrac -i        in.vrac             show information\n\n"
         "  --raw RATE BITS CHANNELS           input is headerless little-endian PCM\n"
         "  --quiet                            no progress output\n"
         "  --progress                         machine-readable progress for front ends\n\n"
         "If lossless coding already reaches the ratio asked for, the file is stored losslessly.");
    exit(1);
}
int vracMain(int argc,char **argv){            /* argv is UTF-8 */
    char mode=0; double val=0; const char *fn[2]={0,0}; int nf=0,raw=0,rr=0,rb=0,rc=0; initTables();
    for(int i=1;i<argc;i++){ char *a=argv[i];
        if(!strcmp(a,"--quiet")) quiet=1;
        else if(!strcmp(a,"--progress")) quiet=progOn=1;
        else if(!strcmp(a,"--raw")){ if(i+3>=argc) usage(); raw=1; rr=atoi(argv[++i]); rb=atoi(argv[++i]); rc=atoi(argv[++i]); }
        else if(a[0]=='-'&&a[1]&&!a[2]&&strchr("rbqldi",a[1])&&!mode){ mode=a[1]; if(strchr("rbq",mode)){ char *end; if(++i>=argc) usage(); val=strtod(argv[i],&end); if(*end||end==argv[i]) usage(); } }
        else if(nf<2) fn[nf++]=a; else usage(); }
    if(!mode||nf<(mode=='i'?1:2)) usage();
    if(nf==2&&!strcmp(fn[0],fn[1])) die("input and output must be different files");
    double t0=now();
    if(mode=='i'||mode=='d'){
        size_t len,dl; u8 *f=readFile(fn[0],&len); Head H; getHead(f,len,&H);
        if(mode=='i'){ double raws=(double)H.n*H.ch*H.bits/8; printf("%s, %d Hz, %d channel%s, %d-bit%s, %.2f s\nratio %.3f:1, %.1f kbit/s\n",H.mode?"lossless":"lossy",H.rate,H.ch,H.ch>1?"s":"",H.bits,H.isFloat?" float":"",(double)H.n/H.rate,raws/len,len*8.0/MAXI(H.n,1)*H.rate/1000); return 0; }
        u8 *d=decodeAll(f,len,&H,&dl); u8 h[44]; const u8 *pre=h,*post=0; size_t np,nt=0;
        if(H.mode==1){ np=rd(f+HDR,4); if(np>H.extra-8) die("damaged header"); pre=f+HDR+8; post=pre+np; nt=H.extra-8-np; }
        else { np=(H.flags&2)?0:makeHeader(h,H.ch,H.rate,H.bits,H.isFloat,dl); static const u8 pad=0; if(np&&(dl&1)){ post=&pad; nt=1; } }
        writeFile(fn[1],pre,np,d,dl,post,nt); if(!quiet) fprintf(stderr,"decoded %.1f s of audio in %.1f s\n",(double)H.n/H.rate,now()-t0); return 0;
    }
    Wav w; parseWav(&w,fn[0],raw,rr,rb,rc); Head H; memset(&H,0,sizeof H); H.ch=w.ch; H.bits=w.bits; H.rate=w.rate; H.isFloat=w.isFloat; H.n=w.n;
    double pcmRate=(double)w.rate*w.ch*w.bits/1000; if(mode=='b'){ if(!(val>0)) die("bit rate must be positive"); val=pcmRate/val; mode='r'; }
    if(mode=='r'&&!(val>=1&&val<=1000)) die("ratio must be between 1 and 1000");
    u8 *o=0; size_t ol=0;
    if(mode=='l'||(mode=='r'&&val<=4&&!w.isFloat&&w.n)){ if(w.isFloat) die("lossless mode needs integer PCM"); if(mode=='r') progSpan=0.5; o=doLossless(&w,&ol,&H); if(mode=='r') progBase=0.5; if(mode=='r'&&w.dataLen/(double)ol<val){ free(o); o=0; } else if(mode=='r'&&!quiet) fprintf(stderr,"  lossless coding already reaches that ratio\n"); }
    if(!o){ H.flags=0; o=doLossy(&w,mode=='r'?val:10,mode=='q'?val:0,mode=='q'||!w.n,&ol,&H); if(raw) o[35]|=2; }
    writeFile(fn[1],o,ol,0,0,0,0);
    if(!quiet) fprintf(stderr,"%s: %.0f -> %.0f bytes, %.3f:1, %.1f kbit/s, %.1f s\n",H.mode?"lossless":"lossy",(double)w.dataLen,(double)ol,w.dataLen/(double)ol,ol*8.0/MAXI(w.n,1)*w.rate/1000,now()-t0);
    if(progOn) printf("@p 1\n@r %s %.0f %.0f %.1f\n",H.mode?"lossless":"lossy",(double)w.dataLen,(double)ol,H.mode?0.0:lastNoise);
    free(o); free(w.file); return 0;
}
#ifndef VRAC_NO_MAIN
#ifdef _WIN32
int wmain(int argc,wchar_t **wargv){           /* take Unicode file names from Windows as UTF-8 */
    char **argv=(char**)xcalloc((size_t)argc+1,sizeof *argv);
    for(int i=0;i<argc;i++){ int n=WideCharToMultiByte(CP_UTF8,0,wargv[i],-1,0,0,0,0); argv[i]=(char*)xcalloc((size_t)n+1,1); WideCharToMultiByte(CP_UTF8,0,wargv[i],-1,argv[i],n,0,0); }
    return vracMain(argc,argv);
}
#else
int main(int argc,char **argv){ return vracMain(argc,argv); }
#endif
#endif
