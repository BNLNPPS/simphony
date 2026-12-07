#pragma once

#include <string>
#include "QUDARAP_API_EXPORT.hh"
#include "plog/Severity.h"

struct dim3 ; 
struct NP ; 
template <typename T> struct QTex ; 
struct qscint ; 

struct QUDARAP_API QScint
{
    static const plog::Severity LEVEL ; 
    static const QScint*        INSTANCE ; 
    static const QScint*        Get(); 

    static QTex<float>* MakeScintTex(const NP* src, unsigned hd_factor);
    static qscint* MakeInstance(const QTex<float>* tex);

    const NP*    dsrc = nullptr;
    const NP*    src = nullptr;
    QTex<float>* tex = nullptr;
    qscint*      scint = nullptr;
    qscint*      d_scint = nullptr;

    QScint(const NP* icdf, unsigned hd_factor);
    ~QScint();
    QScint(const QScint&) = delete;
    QScint& operator=(const QScint&) = delete;

    void init(); 
    std::string desc() const ; 

    void configureLaunch( dim3& numBlocks, dim3& threadsPerBlock, unsigned width, unsigned height );

    void check();
    NP*  lookup();

    void lookup(float* lookup, unsigned num_lookup, unsigned width, unsigned height);
    void dump(float* lookup, unsigned num_lookup, unsigned edgeitems = 10);

  private:
    QScint() = default;
};


