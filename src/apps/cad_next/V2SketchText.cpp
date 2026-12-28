#include <QFont>
#include <QObject>
#include <QString>
#include "V2SketchText.h"
#include "V2PlanePreview.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "kachakacha/app/Selection.h"
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFontComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainterPath>
#include <QPushButton>
#include <QRawFont>
#include <QTextLayout>
#include <cmath>

namespace {
using namespace kachakacha::v2;
using namespace geometry;
using Loop=std::vector<CurveSegment>;
struct Frame { Vector3 p,x,y; };
struct Path {
    Loop curves;
    std::vector<double> lengths;
    double total=0.;
    bool closed=false;
    bool Init(Loop input,double tolerance)
    {
        for(auto& c:input) {
            if(!curves.empty() && Distance(curves.back().EndPoint(),c.StartPoint())>tolerance)return false;
            const double span=c.TotalLength(1.e-7);
            if(!(span>tolerance))return false;
            lengths.push_back(span);total+=span;curves.push_back(c);
        }
        if(curves.empty())return false;
        closed=Distance(curves.front().StartPoint(),curves.back().EndPoint())<=tolerance;
        return true;
    }
    std::optional<Frame> At(double distance,Vector3 normal,bool reverse) const
    {
        double s=reverse ? total-distance : distance;
        if(closed)s=std::fmod(std::fmod(s,total)+total,total);
        if(s<0 || s>total)return {};
        for(std::size_t i=0;i<curves.size();++i){
            if(s>lengths[i] && i+1<curves.size()){s-=lengths[i];continue;}
            const auto& c=curves[i];double a=0.,b=1.;
            for(int j=0;j<32;++j){
                const double t=(a+b)*.5;
                if(c.ArcLength(0,t,1.e-7)<s)a=t;else b=t;
            }
            const double t=(a+b)*.5;
            const auto dir=c.FirstDerivative(t)*(reverse?-1.:1.);
            if(Cross(normal,dir).Length()<1.e-10)return {};
            return Frame{c.Evaluate(t),Normalized(dir),Normalized(Cross(normal,dir))};
        }
        return {};
    }
};
bool GlyphLoops(const QPainterPath& path,const Frame& frame,double scale,double center,
    std::vector<Loop>& result)
{
    auto at=[&](int i){
        const auto e=path.elementAt(i);
        return frame.p+frame.x*((e.x-center)*scale)-frame.y*(e.y*scale);
    };
    Loop active;Vector3 start{},last{};
    auto line=[&](Vector3 p){
        if(Distance(last,p)<1.e-10)return true;
        const auto c=CurveSegment::MakeLine(last,p);
        if(!c.HasValue())return false;
        active.push_back(c.Value());last=p;return true;
    };
    auto finish=[&]{
        if(active.empty())return true;
        if(!line(start))return false;
        result.push_back(std::move(active));active.clear();return true;
    };
    for(int i=0;i<path.elementCount();++i){
        const auto e=path.elementAt(i);
        if(e.isMoveTo()){
            if(!finish())return false;
            start=last=at(i);
        }else if(e.isLineTo()){
            if(!line(at(i)))return false;
        }else if(e.isCurveTo() && i+2<path.elementCount()){
            auto curve=CurveSegment::MakeCubicBezier({last,at(i),at(i+1),at(i+2)});
            if(!curve.HasValue())return false;
            active.push_back(curve.Value());i+=2;last=at(i);
        }else return false;
    }
    return finish();
}
struct TextOptions {
    QString text;
    QFont font;
    double size,u,v,angle,offset;
    bool along,reverse;
};
QString MakeText(const TextOptions& opt,const modeling::WorkPlaneFrame& plane,const Path& path,
    std::vector<Loop>& loops)
{
    if(opt.text.trimmed().isEmpty())return QStringLiteral("輪郭にする文字を入力してください。");
    auto font=opt.font;font.setPixelSize(1024);font.setHintingPreference(QFont::PreferNoHinting);
    QTextLayout layout(opt.text,font);
    layout.beginLayout();auto line=layout.createLine();layout.endLayout();
    if(!line.isValid())return QStringLiteral("文字を配置できません。");
    const double scale=opt.size/1024.;
    if(opt.along && ((path.closed ? 0. : opt.offset)+line.naturalTextWidth()*scale>path.total+1.e-7))
        return QStringLiteral("文字列が線に収まりません。サイズか開始位置を調整してください。");
    const auto u=plane.uAxis*std::cos(opt.angle)+plane.vAxis*std::sin(opt.angle);
    const auto v=Cross(plane.normal,u);
    for(const auto& run:layout.glyphRuns()){
        const auto ids=run.glyphIndexes();const auto positions=run.positions();
        for(qsizetype i=0;i<ids.size();++i){
            if(!ids[i])return QStringLiteral("このフォントで表示できない文字があります。");
            const auto outline=run.rawFont().pathForGlyph(ids[i]);
            if(outline.isEmpty())continue;
            const double center=outline.boundingRect().center().x();
            const double x=(positions[i].x()+center)*scale;
            Frame f{plane.PointAt(opt.u,opt.v)+u*x,u,v};
            if(opt.along){
                const auto frame=path.At(opt.offset+x,plane.normal,opt.reverse);
                if(!frame)return QStringLiteral("線の長さと作業面に対する向きを確認してください。");
                f=*frame;
            }
            f.p=f.p+f.y*((line.ascent()-positions[i].y())*scale);
            if(!GlyphLoops(outline,f,scale,center,loops))return QStringLiteral("輪郭が閉じません。");
        }
    }
    return loops.empty()?QStringLiteral("輪郭を持つ文字がありません。"):QString();
}
}
void OpenSketchText(V2MainWindow& w,std::function<void()> refresh)
{
    using namespace kachakacha::v2;
    if(auto* old=w.findChild<QDialog*>("sketchText")){old->raise();return;}
    auto& view=w.Viewport();
    Path path;
    const auto revision=w.Session().GetDocument().Revision();
    const auto selected=app::SelectedCurves(view.Selection(),w.Session().Scene());
    const bool usable=path.Init(selected,w.Session().GetDocument().Snapshot().settings.tolerance.modelLinearMm);
    auto* d=new QDialog(&w,Qt::Tool);d->setAttribute(Qt::WA_DeleteOnClose);
    d->setObjectName("sketchText");d->setWindowTitle(QStringLiteral("文字をワイヤーに"));
    auto* form=new QFormLayout(d);
    auto* input=new QLineEdit(d);input->setObjectName("sketchTextValue");form->addRow(QStringLiteral("文字"),input);
    auto* font=new QFontComboBox(d);font->setObjectName("sketchFont");form->addRow(QStringLiteral("書体"),font);
    auto number=[&](const char* name,QString label,double value,double min=-100000.){
        auto* spin=new QDoubleSpinBox(d);spin->setObjectName(name);spin->setDecimals(4);
        spin->setRange(min,100000.);spin->setValue(value);form->addRow(label,spin);return spin;
    };
    auto* size=number("textSize",QStringLiteral("サイズ mm（全角）"),3.,.001);
    auto toggle=[&](const char* name,QString label){
        auto* b=new QCheckBox(label,d);b->setObjectName(name);form->addRow(b);return b;
    };
    auto* bold=toggle("textBold",QStringLiteral("太字"));
    auto* italic=toggle("textItalic",QStringLiteral("斜体"));
    auto* along=toggle("textAlong",usable ? QStringLiteral("選択ワイヤーに沿う") :
        QStringLiteral("線に沿うには連続する線を先に選択"));
    along->setEnabled(usable);along->setChecked(usable);
    auto* u=number("textU",QStringLiteral("開始点 U mm"),0.);
    auto* v=number("textV",QStringLiteral("開始点 V mm"),0.);
    auto* a=number("textAngle",QStringLiteral("向き °"),0.);
    auto* offset=number("textOffset",QStringLiteral("始端から mm"),0.,0.);
    auto* reverse=toggle("textReverse",QStringLiteral("反対の端から配置"));
    auto* status=new QLabel(d);status->setWordWrap(true);form->addRow(status);
    auto* ok=new QPushButton(QStringLiteral("輪郭を作成"),d);ok->setObjectName("textCreate");form->addRow(ok);
    auto build=[=,&w](bool save){
        const bool use=along->isChecked();
        for(auto* b:{u,v,a})form->setRowVisible(b,!use);
        form->setRowVisible(offset,use);reverse->setVisible(use);
        auto f=font->currentFont();f.setBold(bold->isChecked());f.setItalic(italic->isChecked());
        std::vector<Loop> loops;
        auto problem=MakeText({input->text(),f,size->value(),u->value(),v->value(),
            a->value()*std::acos(-1.)/180.,offset->value(),use,reverse->isChecked()},w.Viewport().WorkPlane(),path,loops);
        if(w.Session().GetDocument().Revision()!=revision)problem=QStringLiteral("図面が変わりました。文字を開き直してください。");
        ok->setEnabled(problem.isEmpty());
        if(!problem.isEmpty()){w.Viewport().HideToolPreview();status->setText(problem);return;}
        status->setText(QStringLiteral("閉じた輪郭 %1 本。作成後に押し出せます。").arg(loops.size()));
        if(!save){
            std::vector<std::vector<geometry::Vector3>> lines;
            for(const auto& loop:loops){
                auto& line=lines.emplace_back();line.push_back(loop.front().StartPoint());
                for(const auto& c:loop){
                    int steps=c.Kind()==geometry::CurveKind::Line?1:12;
                    for(int j=1;j<=steps;++j)line.push_back(c.Evaluate(double(j)/steps));
                }
            }
            w.Viewport().ShowToolPreview(std::move(lines));return;
        }
        document::Document::Transaction tx(w.Session().GetDocument(),"文字の輪郭");
        app::SelectionSet added;
        for(auto& loop:loops){
            auto id=w.AddPlainWire(std::move(loop),"文字の輪郭",false);
            if(id.IsNil()){status->setText(QStringLiteral("輪郭を保存できません。"));return;}
            added.entityIds.push_back(id);
        }
        if(!tx.Commit())return;
        d->accept();refresh();w.Viewport().SetSelection(added);
    };
    auto update=[build]{build(false);};
    V2PlanePreview::Watch(view,*d,update);
    QObject::connect(input,&QLineEdit::textChanged,d,update);
    QObject::connect(font,&QFontComboBox::currentFontChanged,d,update);
    for(auto* b:{bold,italic,along,reverse})QObject::connect(b,&QCheckBox::toggled,d,update);
    for(auto* n:{size,u,v,a,offset})QObject::connect(n,&QDoubleSpinBox::valueChanged,d,update);
    QObject::connect(ok,&QPushButton::clicked,d,[build]{build(true);});
    QObject::connect(d,&QDialog::finished,&view,[&view]{view.HideToolPreview();});
    update();d->show();input->setFocus();
}
