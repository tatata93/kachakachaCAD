#include "kachakacha/exporters/PatternMarks.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <string_view>

namespace kachakacha::v2::exporters {
namespace {
using Marks = std::vector<PatternCurve>;
using Result = base::Result<Marks>;
using Owner = std::optional<std::size_t>;
constexpr double margin = 5.0;
constexpr double clearance = 1.0;

struct Box {
    double left, bottom, right, top;
};

void Enclose(geometry::Bounds3& box, const geometry::CurveSegment& curve)
{
    // The line and spline control hulls are conservative. Pad arc chords by
    // their maximum sagitta so no label can cover an unsampled extremum.
    if (curve.Kind() != geometry::CurveKind::CircularArc && curve.Kind() != geometry::CurveKind::Circle) {
        for (const auto& p : curve.ControlPoints()) box.Add(p);
        return;
    }
    constexpr int count = 64;
    const double half = std::abs(curve.SweepAngleRad()) / (2 * count);
    const double pad = curve.Radius() * (1.0 - std::cos(half));
    for (int i = 0; i <= count; ++i) {
        const auto p = curve.Evaluate(double(i) / count);
        box.Add({p.x-pad,p.y-pad,0});
        box.Add({p.x+pad,p.y+pad,0});
    }
}

bool Fits(const PatternPage& page, const std::vector<Box>& used, const Box& r)
{
    if (r.left < margin || r.bottom < margin || r.right > page.widthMm - margin
        || r.top > page.heightMm - margin) return false;
    return std::none_of(used.begin(), used.end(), [&](const Box& b) {
        return b.left < r.right + clearance && b.right + clearance > r.left
            && b.bottom < r.top + clearance && b.top + clearance > r.bottom;
    });
}

// A small single-stroke alphabet in a 4 by 6 grid, also available to DXF
// readers without fonts. Each pair of digits is an x,y position in the grid.
std::string_view Glyph(char c)
{
    switch (c) {
    case '0': return "100105163645413010";
    case '1': return "042620 0040";
    case '2': return "05163645440040";
    case '3': return "063645443342413000 1333";
    case '4': return "3036 360242";
    case '5': return "460603334241301001";
    case '6': return "4536160501103041423303";
    case '7': return "064610";
    case '8': return "13040516364544331302011030414233";
    case '9': return "011030414536160504133343";
    case 'B': return "00063645443342413000 0333";
    case 'P': return "00063645443303";
    case 'm': return "0004 03142320 23344340";
    default: return {};
    }
}

void Stroke(Marks& marks, Owner owner, const std::string& label,
    double x, double y, double u, double v)
{
    const auto line = CurveSegment::MakeLine({x,y,0},{u,v,0});
    marks.push_back({PatternLine::Annotation, line.Value(), false, label, owner});
}

void Text(Marks& marks, Owner owner, const std::string& label, double x, double y, double step)
{
    for (const char c : label) {
        std::optional<Point2> prev;
        const auto glyph = Glyph(c);
        for (std::size_t i = 0; i < glyph.size();) {
            if (glyph[i] == ' ') {
                prev.reset();
                ++i;
                continue;
            }
            const Point2 p{x + (glyph[i]-'0') * step, y + (glyph[i+1]-'0') * step};
            if (prev) Stroke(marks,owner,label,prev->u,prev->v,p.u,p.v);
            prev = p;
            i += 2;
        }
        x += 6 * step;
    }
}

std::string Number(char prefix, int n)
{
    return std::string(1,prefix) + (n < 10 ? "0" : "") + std::to_string(n);
}

bool AddLabel(const PatternPage& page, std::vector<Box>& used, Marks& marks,
    std::size_t owner, const Box& part, int number)
{
    const auto name = Number('P',number);
    constexpr double step = .55;
    const double w = (6 * name.size() - 2) * step, h = 6 * step;
    const double x = std::max(margin, std::min(page.widthMm-margin-w, (part.left+part.right-w)/2));
    const double y = std::max(margin, std::min(page.heightMm-margin-h, (part.bottom+part.top-h)/2));
    const Point2 anchors[] = {{x,part.top+1.6}, {part.right+1.6,y},
        {x,part.bottom-h-1.6}, {part.left-w-1.6,y}};
    for (const auto p : anchors) {
        const Box r{p.u,p.v,p.u+w,p.v+h};
        if (!Fits(page,used,r)) continue;
        used.push_back(r);
        Text(marks,owner,name,p.u,p.v,step);
        return true;
    }
    return false;
}

bool AddScale(const PatternPage& page, const std::vector<Box>& used, Marks& marks, int sheet)
{
    for (const int mm : {50,20}) {
        const double span = mm + 6.0;
        const double x0 = page.widthMm-margin-span, y0 = page.heightMm-margin-span;
        // Search from the upper right. Never resize or move a cutting outline.
        for (int row=0; row<6; ++row) for (int col=0; col<6; ++col) {
            const double x=x0-(x0-margin)*col/5, y=y0-(y0-margin)*row/5;
            if (!Fits(page,used,{x,y,x+span,y+span})) continue;
            const double u=x+3+mm,v=y+3+mm;
            const std::string label=std::to_string(mm)+"mm";
            Stroke(marks,{},label,u-mm,v,u,v);
            Stroke(marks,{},label,u,v-mm,u,v);
            for (int i=0; i<=mm; i+=10) {
                const double r=(i==0||i==mm)?1.8:.9;
                Stroke(marks,{},label,u-i,v-r,u-i,v+r);
                Stroke(marks,{},label,u-r,v-i,u+r,v-i);
            }
            Text(marks,{},label,u-mm,v-7,.55);
            Text(marks,{},label,u-15,v-mm,.55);
            Text(marks,{},Number('B',sheet),x+1,v-14,.72);
            return true;
        }
    }
    return false;
}
} // namespace

base::Result<std::vector<PatternCurve>> PatternPrintMarks(
    const PatternPage& page, int sheetNumber, const std::vector<int>& partNumbers)
{
    const auto invalid=[] {
        return Result::Failure(base::MakeError("EXP-P007","紙番号と部品番号を確認してください。",
            "番号は1〜9999の整数です。部品番号は重複せず、元の部材順に指定してください。"));
    };
    if (sheetNumber<1 || sheetNumber>9999 || page.curves.empty()) return invalid();
    std::set<int> unique;
    for (const int n : partNumbers)
        if (n<1 || n>9999 || !unique.insert(n).second) return invalid();

    std::map<std::size_t,geometry::Bounds3> bounds;
    for (const auto& c : page.curves) {
        if (!c.ownerPanelIndex || *c.ownerPanelIndex>=partNumbers.size()) return invalid();
        Enclose(bounds[*c.ownerPanelIndex],c.segment);
    }
    Marks marks;
    std::vector<Box> used;
    for (const auto& [owner,b] : bounds) {
        if (b.empty) return invalid();
        used.push_back({b.minimum.x,b.minimum.y,b.maximum.x,b.maximum.y});
    }
    std::size_t i=0;
    for (const auto& entry : bounds) {
        const auto owner=entry.first;
        const auto box=used[i++];
        if (!AddLabel(page,used,marks,owner,box,partNumbers[owner]))
            return Result::Failure(base::MakeError("EXP-P008",
                Number('P',partNumbers[owner])+"のそばに番号を置けません。",
                "配置の間隔を広げるか、番号と検尺線をオフにしてください。"));
    }
    if (!AddScale(page,used,marks,sheetNumber))
        return Result::Failure(base::MakeError("EXP-P009","紙番号と検尺線の空きがありません。",
            "部材を別の用紙に分けるか、番号と検尺線をオフにしてください。"));
    return Result::Success(std::move(marks));
}

} // namespace kachakacha::v2::exporters
