#include "SnapFixture.h"

KACHA_V2_TEST(snap, spatial_extension_uses_pointer_ray_and_actual_plane_crossing)
{
    SceneBuilder builder;builder.AddLine({20,30,10},{40,40,5});
    const auto mapping=TopView();
    const auto hit=[&](Vector3 point,SnapSettings settings) {
        const auto chosen=ChooseSnap(CollectSnapCandidates(builder.scene,mapping,At(mapping,point),settings,Tolerance()),settings);
        Require(chosen && chosen->kind==SnapKind::Extension,"extension without a work plane");
        RequireNear((chosen->position-point).Length(),0,1.e-7,"true 3D position");
    };
    hit({60,50,0},{});hit({10,25,12.5},{});
    builder.EnablePlane();SnapSettings limited;limited.limitPlane=builder.scene.workPlane;
    hit({60,50,0},limited);
    Require(!HasKind(CollectSnapCandidates(builder.scene,mapping,At(mapping,{10,25,12.5}),limited,Tolerance()),
        SnapKind::Extension),"off plane extension not offered in plane-only mode");
}
KACHA_V2_TEST(snap, explicitly_aimed_extension_beats_remote_grid_not_endpoints)
{
    SceneBuilder builder;builder.AddLine({20,50.5,0},{50,50.5,0});
    builder.EnablePlane();builder.EnableGrid(10.,0);
    const auto map=TopView();
    auto choose=[&](Vector3 p){return ChooseSnap(CollectSnapCandidates(builder.scene,map,At(map,p),{},Tolerance()),{});};
    Require(choose({70,50.5,0})->kind==SnapKind::Extension,"direct extension");
    Require(choose({70,50,0})->kind==SnapKind::GridMajor,"direct lattice");
    Require(choose({50,50.5,0})->kind==SnapKind::Endpoint,"endpoint before extension");
}

KACHA_V2_TEST(snap, oblique_extensions_in_front_and_behind_both_ends)
{
    const auto mapping = TopView();
    for (int index = 0; index < 24; ++index) {
        const double angle = (index % 12 + .25) * .26;
        const Vector3 direction{std::cos(angle), std::sin(angle), (index - 10) * .08};
        const Vector3 origin{50, 50, 1.2};
        SceneBuilder builder;
        builder.AddLine(origin - direction * 9, origin + direction * 9);
        const auto expected = origin + direction * (index < 12 ? 20. : -25.);
        const auto snap = ChooseSnap(CollectSnapCandidates(builder.scene, mapping,
            At(mapping, expected), {}, Tolerance()), {});
        Require(snap && snap->kind == SnapKind::Extension, "extension");
        RequireNear((snap->position - expected).Length(), 0., 1.e-7, "depth at cursor");
    }
}
