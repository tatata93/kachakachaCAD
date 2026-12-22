#include "kachakacha/base/TestHarness.h"
#include "kachakacha/modeling/SpurGear.h"
#include <cmath>
#include <algorithm>

using namespace kachakacha::v2;
using namespace kachakacha::v2::modeling;
using test::Require;
using test::RequireNear;

KACHA_V2_TEST(gear, unshifted_involute_and_rolling_root)
{
    for (int i = 0; i < 30; ++i) {
        const double m = kSpurGearModules[i%15];
        const int z = 18 + 2*i;
        const WorkPlaneFrame frame = i%2 ? WorkPlaneFrame{{1,2,3},{0,1,0},{0,0,1},{1,0,0}} : WorkPlaneFrame{};
        const auto p = MakeSpurGear({m, z, i%3 ? m*3 : 0., 1.+i*.1},frame);
        Require(p.error.empty() && !p.outline.empty(),p.error);
        Require(p.outline.size()%z == 0 && p.bore.size()==(i%3?1u:0u),"tooth count and bore");
        RequireNear(p.pitch,z*m,1.e-9,"pitch");
        RequireNear(p.base,z*m*std::cos(std::acos(-1.)/9),1.e-9,"base");
        RequireNear(p.root,(z-2.5)*m,1.e-9,"root");
        RequireNear(p.outside,(z+2)*m,1.e-9,"tip");
        Require(p.rmsErrorMm <= p.maxErrorMm && p.maxErrorMm < .0001,"sample errors");
        for (std::size_t k=0;k<p.outline.size();++k) {
            const auto& c=p.outline[k];
            RequireNear(geometry::Distance(c.EndPoint(),p.outline[(k+1)%p.outline.size()].StartPoint()),0,1.e-8,"closed");
            const auto r=(c.Evaluate(.5)-frame.origin).Length();
            Require(r>=p.root*.5-.0001 && r<=p.outside*.5+.0001,"radial extent");
        }
        double phase=0;
        for (std::size_t k=0;k<p.outline.size()/z;++k) {
            const auto& c=p.outline[k];
            if ((c.StartPoint()-frame.origin).Length() > p.pitch*.5 ||
                (c.EndPoint()-frame.origin).Length() < p.pitch*.5) continue;
            double a=0,b=1;
            for (int j=0;j<40;++j) {
                const double t=(a+b)*.5;
                if ((c.Evaluate(t)-frame.origin).Length() < p.pitch*.5) a=t; else b=t;
            }
            const auto x=c.Evaluate(a);
            phase=std::abs(std::atan2(frame.CoordinateV(x),frame.CoordinateU(x)));
        }
        RequireNear(phase*p.pitch,std::acos(-1.)*m*.5,.00035,"measured tooth thickness");
    }
}
KACHA_V2_TEST(gear, reject_invalid_rack_and_unsupported_module)
{
    for (auto input : {SpurGearInput{.31,20}, SpurGearInput{1,17}, SpurGearInput{1,20,17.5},
             SpurGearInput{.3,20,-1}, SpurGearInput{.5,22,0,0}}) {
        const auto out=MakeSpurGear(input,{});
        Require(!out.error.empty() && out.outline.empty(),"no invented teeth");
    }
}
KACHA_V2_TEST_MAIN("spur_gear_tests")
