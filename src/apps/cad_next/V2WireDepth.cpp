#include "V2WireDepth.h"
#include "kachakacha/view/ShapeShading.h"
#include <QThread>
#include <algorithm>
#include <array>
#include <cmath>
#include <future>
#include <limits>
#include <optional>
#include <system_error>

namespace {
using namespace kachakacha::v2;
struct ProjectedTriangle {
    struct Vertex {double x,y,z;};
    std::array<Vertex,3> vertices;
    double determinant;
    int x0,x1,y0,y1;
};

std::optional<ProjectedTriangle> ProjectTriangle(const modeling::MeshTriangle& triangle,
    const geometry::ScreenMapping& mapping,const geometry::Vector3& forward,bool closed,
    int width,int height)
{
    if(triangle.normal==geometry::Vector3{}||(closed&&view::BackFacing(triangle,forward)))return {};
    ProjectedTriangle projected;
    auto& v=projected.vertices;
    const auto& m=mapping.matrix;
    for(std::size_t i=0;i<3;++i) {
        const auto& p=triangle.points[i];
        const auto screen=mapping.Project(p);
        const double w=m[12]*p.x+m[13]*p.y+m[14]*p.z+m[15];
        if(!screen||std::abs(w)<1e-12)return {};
        v[i]={screen->x,screen->y,(m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11])/w};
        if(!std::isfinite(v[i].x+v[i].y+v[i].z))return {};
    }
    const double determinant=(v[1].y-v[2].y)*(v[0].x-v[2].x)+(v[2].x-v[1].x)*(v[0].y-v[2].y);
    if(!std::isfinite(determinant)||std::abs(determinant)<1e-10)return {};
    projected.determinant=determinant;
    projected.x0=int(std::clamp(std::floor(std::min({v[0].x,v[1].x,v[2].x})),0.,double(width-1)));
    projected.x1=int(std::clamp(std::ceil(std::max({v[0].x,v[1].x,v[2].x})),0.,double(width-1)));
    projected.y0=int(std::clamp(std::floor(std::min({v[0].y,v[1].y,v[2].y})),0.,double(height-1)));
    projected.y1=int(std::clamp(std::ceil(std::max({v[0].y,v[1].y,v[2].y})),0.,double(height-1)));
    return projected;
}

void RasterRows(std::vector<double>& depths,int width,const ProjectedTriangle& triangle,
    int firstRow,int rowEnd)
{
    const auto& v=triangle.vertices;
    const int x0=triangle.x0,x1=triangle.x1;
    const double determinant=triangle.determinant;
    const double da=(v[1].y-v[2].y)/determinant,db=(v[2].y-v[0].y)/determinant;
    for(int y=std::max(triangle.y0,firstRow);y<std::min(triangle.y1+1,rowEnd);++y) {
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
            auto& depth=depths[std::size_t(y)*width+x];
            depth=std::min(depth,a*v[0].z+b*v[1].z+c*v[2].z);
        }
    }
}
}

V2WireDepth::V2WireDepth(int width,int height)
    :width_(std::max(0,width)),height_(std::max(0,height)),
     depths_(std::size_t(width_)*height_,std::numeric_limits<double>::infinity()) {}

void V2WireDepth::Draw(const modeling::MeshTriangle& triangle,const geometry::ScreenMapping& mapping,
    const geometry::Vector3& forward,bool closed)
{
    if(width_==0||height_==0)return;
    if(const auto projected=ProjectTriangle(triangle,mapping,forward,closed,width_,height_))
        RasterRows(depths_,width_,*projected,0,height_);
}

void V2WireDepth::DrawMeshes(std::span<const modeling::ShapeMesh* const> meshes,
    const geometry::ScreenMapping& mapping,const geometry::Vector3& forward)
{
    if(width_==0||height_==0)return;
    std::size_t count=0;
    for(const auto* mesh:meshes)count+=mesh->triangles.size();
    const int workers=std::clamp(QThread::idealThreadCount(),1,4);
    if(count<8192||height_<64||workers==1) {
        for(const auto* mesh:meshes)
            for(const auto& triangle:mesh->triangles)Draw(triangle,mapping,forward,mesh->closed);
        return;
    }

    // Project once. Each job writes disjoint rows and visits triangles in the original order.
    std::vector<ProjectedTriangle> projected;
    projected.reserve(count);
    constexpr int bandCount=16;
    const int rows=(height_+bandCount-1)/bandCount;
    std::array<std::vector<std::size_t>,bandCount> bands;
    for(const auto* mesh:meshes) {
        for(const auto& triangle:mesh->triangles) {
            const auto item=ProjectTriangle(triangle,mapping,forward,mesh->closed,width_,height_);
            if(!item)continue;
            for(int band=item->y0/rows;band<=item->y1/rows;++band)
                bands[band].push_back(projected.size());
            projected.push_back(*item);
        }
    }
    const auto rasterize=[&](int worker) {
        for(int band=worker;band<bandCount;band+=workers)
            for(const auto index:bands[band])
                RasterRows(depths_,width_,projected[index],band*rows,(band+1)*rows);
    };
    std::vector<std::future<void>> jobs;
    jobs.reserve(workers-1);
    for(int worker=1;worker<workers;++worker) {
        try {
            jobs.push_back(std::async(std::launch::async,rasterize,worker));
        } catch(const std::system_error&) {
            rasterize(worker);
        }
    }
    rasterize(0);
    for(auto& job:jobs)job.get();
}
