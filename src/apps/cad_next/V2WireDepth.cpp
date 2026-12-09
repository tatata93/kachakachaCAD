#include "V2WireDepth.h"
#include "kachakacha/view/ShapeShading.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

V2WireDepth::V2WireDepth(int width,int height)
    :width_(std::max(0,width)),height_(std::max(0,height)),
     depths_(std::size_t(width_)*height_,std::numeric_limits<double>::infinity()) {}

void V2WireDepth::Draw(const kachakacha::v2::modeling::MeshTriangle& triangle,
    const kachakacha::v2::geometry::ScreenMapping& mapping,
    const kachakacha::v2::geometry::Vector3& forward,bool closed)
{
    using namespace kachakacha::v2;
    if(width_==0||height_==0||triangle.normal==geometry::Vector3{}
        ||(closed&&view::BackFacing(triangle,forward)))return;
    struct Vertex {double x,y,z;};
    std::array<Vertex,3> v;
    const auto& m=mapping.matrix;
    for(std::size_t i=0;i<3;++i) {
        const auto& p=triangle.points[i];
        const auto screen=mapping.Project(p);
        const double w=m[12]*p.x+m[13]*p.y+m[14]*p.z+m[15];
        if(!screen||std::abs(w)<1e-12)return;
        v[i]={screen->x,screen->y,(m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11])/w};
        if(!std::isfinite(v[i].x+v[i].y+v[i].z))return;
    }
    const double determinant=(v[1].y-v[2].y)*(v[0].x-v[2].x)+(v[2].x-v[1].x)*(v[0].y-v[2].y);
    if(!std::isfinite(determinant)||std::abs(determinant)<1e-10)return;
    const int x0=int(std::clamp(std::floor(std::min({v[0].x,v[1].x,v[2].x})),0.,double(width_-1)));
    const int x1=int(std::clamp(std::ceil(std::max({v[0].x,v[1].x,v[2].x})),0.,double(width_-1)));
    const int y0=int(std::clamp(std::floor(std::min({v[0].y,v[1].y,v[2].y})),0.,double(height_-1)));
    const int y1=int(std::clamp(std::ceil(std::max({v[0].y,v[1].y,v[2].y})),0.,double(height_-1)));
    const double da=(v[1].y-v[2].y)/determinant,db=(v[2].y-v[0].y)/determinant;
    for(int y=y0;y<=y1;++y) {
        const double a0=((v[1].y-v[2].y)*(x0+.5-v[2].x)+(v[2].x-v[1].x)*(y+.5-v[2].y))/determinant;
        const double b0=((v[2].y-v[0].y)*(x0+.5-v[2].x)+(v[0].x-v[2].x)*(y+.5-v[2].y))/determinant;
        double low=x0,high=x1;
        const auto bound=[&](double value,double slope) {
            // Conservative row bounds only. Original barycentric arithmetic below
            // still decides every pixel, including the existing edge epsilon.
            if(std::abs(slope)<1e-12)return;
            const double at=x0+(-1e-9-value)/slope;
            if(slope>0)low=std::max(low,at-1);else high=std::min(high,at+1);
        };
        bound(a0,da);bound(b0,db);bound(1-a0-b0,-da-db);
        if(low>high)continue;
        for(int x=int(std::ceil(low));x<=int(std::floor(high));++x) {
            const double a=((v[1].y-v[2].y)*(x+.5-v[2].x)+(v[2].x-v[1].x)*(y+.5-v[2].y))/determinant;
            const double b=((v[2].y-v[0].y)*(x+.5-v[2].x)+(v[0].x-v[2].x)*(y+.5-v[2].y))/determinant;
            const double c=1-a-b;
            if(a< -1e-9||b< -1e-9||c< -1e-9)continue;
            auto& depth=depths_[std::size_t(y)*width_+x];
            depth=std::min(depth,a*v[0].z+b*v[1].z+c*v[2].z);
        }
    }
}
