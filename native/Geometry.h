#pragma once
#include <array>
#include <cmath>
#include <stdexcept>
namespace NativeMelee {
using Vec=std::array<float,3>;
using Matrix=std::array<float,12>;
inline Matrix Identity() { return {{1,0,0,0,0,1,0,0,0,0,1,0}}; }
inline Matrix Multiply(const Matrix& a,const Matrix& b) {
  Matrix c{};
  for (int r=0;r<3;++r) for (int col=0;col<4;++col) {
    for (int k=0;k<3;++k) c[r*4+col]+=a[r*4+k]*b[k*4+col];
    if (col==3) c[r*4+col]+=a[r*4+3];
  }
  return c;
}
inline Matrix SRT(Vec scale,Vec rotation,Vec position,const Vec& parent_scale) {
  const float sx=std::sin(rotation[0]),cx=std::cos(rotation[0]);
  const float sy=std::sin(rotation[1]),cy=std::cos(rotation[1]);
  const float sz=std::sin(rotation[2]),cz=std::cos(rotation[2]);
  Matrix m={{cz*cy,cz*sx*sy-cx*sz,cz*cx*sy+sx*sz,position[0],
             sz*cy,sz*sx*sy+cx*cz,sz*cx*sy-sx*cz,position[1],
             -sy,cy*sx,cy*cx,position[2]}};
  for (int r=0;r<3;++r) for (int c=0;c<3;++c) {
    if (std::abs(parent_scale[r])<1e-10f) throw std::runtime_error("Zero inherited scale");
    m[r*4+c]*=scale[c]*parent_scale[c]/parent_scale[r];
  }
  return m;
}
}
