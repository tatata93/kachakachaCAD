#include <QDialog>
#include <QObject>
#include <QString>
#include "V2OutputTool.h"
#include "V2OutputPreview.h"
#include "V2OutputMergeTarget.h"
#include "V2MainWindow.h"
#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QVBoxLayout>
#include <QElapsedTimer>
#include <iostream>
#include <algorithm>
using namespace kachakacha::v2;
void V2OutputAsset::OwnShape(modeling::KernelShapeHandle handle) {
    shape=handle;
    shapeOwner=std::shared_ptr<modeling::KernelShapeHandle>(new modeling::KernelShapeHandle(handle),
        [](auto* owned){kernel::ReleaseShape(*owned);delete owned;});
}
V2OutputTool* V2OutputTool::Open(V2MainWindow& window,int format) {
    QElapsedTimer total;total.start();
    window.EndArmedTools();
    if(qEnvironmentVariableIsSet("KACHACAD_OUTPUT_PERF_OUTPUT"))std::cout<<"output end tools"<<total.elapsed()<<std::endl;
    window.SelectTool(modeling::DrawingTool::Select);
    if(qEnvironmentVariableIsSet("KACHACAD_OUTPUT_PERF_OUTPUT"))std::cout<<"output select tool"<<total.elapsed()<<std::endl;
    for (auto* child : window.findChildren<QDialog*>()) {
        if (auto* active=dynamic_cast<V2OutputTool*>(child); active && active->isVisible()) {
            if (active->documentId_ != window.session_->GetDocument().Snapshot().id) {
                active->close(); continue;
            }
            active->ChooseFormat(format < 0 ? 2 : format);
            active->raise(); active->activateWindow();
            return active;
        }
    }
    auto* dialog=new V2OutputTool(window,format);
    if(qEnvironmentVariableIsSet("KACHACAD_OUTPUT_PERF_OUTPUT"))std::cout<<"output construct"<<total.elapsed()<<std::endl;
    dialog->TakeSelection();dialog->show();return dialog;
}
V2OutputTool::V2OutputTool(V2MainWindow& window,int format):QDialog(&window),window_(window) {
    setObjectName("selectionOutput");setWindowTitle(QStringLiteral("選択を出力・配置"));setAttribute(Qt::WA_DeleteOnClose);resize(1120,780);
    BuildUi(format);window_.viewport_->installEventFilter(this);
    QObject::connect(this,&QDialog::finished,this,[this]{if(pickRole_==1)window_.viewport_->CancelPointPick();pickRole_=0;});
}
void V2OutputTool::BuildUi(int format) {
    auto* root=new QVBoxLayout(this);auto* row=new QHBoxLayout();auto* settings=new QVBoxLayout();
    auto* take=new QPushButton(QStringLiteral("3D／左ペインの選択を取り込む"),this);take->setObjectName("outputTakeSelection");settings->addWidget(take);
    auto* scope=new QComboBox(this);scope->setObjectName("outputScope");scope->addItems({QStringLiteral("選択した物体全体"),QStringLiteral("選択した面・辺・点だけ")});settings->addWidget(scope);
    QObject::connect(scope,&QComboBox::currentIndexChanged,this,[this]{TakeSelection();});
    targets_=new QListWidget(this);targets_->setObjectName("outputTargets");targets_->setMaximumHeight(145);settings->addWidget(targets_);
    format_=new QComboBox(this);format_->setObjectName("outputFormat");format_->addItems({QStringLiteral("STL（面の近似三角形）"),QStringLiteral("STEP（立体・面・線）"),QStringLiteral("別KCD2（現在形状の独立コピー）"),QStringLiteral("同一KCD（現在形状の独立コピー）"),QStringLiteral("別のKCD2とまとめて新規保存")});
    format_->insertItem(PartStlArchiveFormat, QStringLiteral("部品ごとのSTL（ZIP）"));
    format_->setCurrentIndex(format<0?2:format);settings->addWidget(format_);
    stlDeflection_ = new QComboBox(this);
    stlDeflection_->setObjectName("outputStlDeflection");
    stlDeflection_->setAccessibleName(QStringLiteral("STLの分割の細かさ"));
    stlDeflection_->addItem(QStringLiteral("STL分割　標準（0.01 mm）"), 0.01);
    stlDeflection_->addItem(QStringLiteral("STL分割　細かい（0.001 mm）"), 0.001);
    stlDeflection_->addItem(QStringLiteral("STL分割　最も細かい（0.0001 mm）"), 0.0001);
    stlDeflection_->setToolTip(QStringLiteral(
        "曲面を三角形に分けるときのたわみの目安です。細かくすると出力時間と容量が増えます。"
        "元の形状と画面の下見は変わりません。"));
    settings->addWidget(stlDeflection_);
    const auto showStl = [this](int index) {
        stlDeflection_->setVisible(index == 0 || index == PartStlArchiveFormat);
    };
    showStl(format_->currentIndex());
    QObject::connect(format_, &QComboBox::currentIndexChanged, this, showStl);
    BuildPlacement(settings);
    mergeTarget_=new V2OutputMergeTarget(this,[this]{
        return window_.pathChooser_?window_.pathChooser_(false):QFileDialog::getOpenFileName(this,QStringLiteral("組み合わせる既存ファイル"),QString(),QStringLiteral("KCD2 (*.kcd2)"));
    },[this]{RefreshPreview();});settings->addWidget(mergeTarget_);mergeTarget_->setVisible(format_->currentIndex()==4);
    settings->addWidget(new QLabel(QStringLiteral("元への追従はしません。厚みのない面には厚みを追加しません。"),this));
    status_=new QLabel(this);status_->setObjectName("outputStatus");status_->setWordWrap(true);settings->addWidget(status_);settings->addStretch();
    row->addLayout(settings);auto* right=new QVBoxLayout();preview_=new V2OutputPreview(this);right->addWidget(preview_,1);
    right->addWidget(new QLabel(QStringLiteral("出力形状プレビュー：ドラッグで回転、中ドラッグで移動、ホイールで拡大"),this));
    auto* fit=new QPushButton(QStringLiteral("全体表示"),this);right->addWidget(fit);row->addLayout(right,1);root->addLayout(row,1);
    auto* actions=new QHBoxLayout();auto* cancel=new QPushButton(QStringLiteral("取消"),this);save_=new QPushButton(QStringLiteral("出力を確定…"),this);save_->setObjectName("outputConfirm");actions->addWidget(cancel);actions->addWidget(save_);root->addLayout(actions);
    QObject::connect(take,&QPushButton::clicked,this,[this]{TakeSelection();});
    QObject::connect(targets_,&QListWidget::itemChanged,this,[this]{if(!loading_)RefreshPreview();});
    QObject::connect(format_,&QComboBox::currentIndexChanged,this,[this]{RefreshPreview();});
    QObject::connect(fit,&QPushButton::clicked,preview_,[this]{preview_->Fit();});
    QObject::connect(cancel,&QPushButton::clicked,this,[this]{close();});
    QObject::connect(save_,&QPushButton::clicked,this,[this]{Run();});
}
void V2OutputTool::ChooseFormat(int format){format_->setCurrentIndex(format);}
void V2OutputTool::SetProblem(const QString& text){previewKey_.clear();preparedKey_.clear();status_->setText(text);save_->setEnabled(false);preview_->SetModels({});}
void V2OutputTool::TakeSelection() {
    generated_=false;
    if(!Capture(window_.viewport_->Selection().entityIds) || (findChild<QComboBox*>("outputScope")->currentIndex()==1 && !CaptureElements())){assets_.clear();loading_=true;targets_->clear();loading_=false;return;}
    revision_=window_.session_->GetDocument().Revision();documentId_=window_.session_->GetDocument().Snapshot().id;FillTargets();
}
void V2OutputTool::FillTargets() {
    previewKey_.clear();preparedKey_.clear();previewSourceMeshes_.clear();prepared_.clear();
    loading_=true;targets_->clear();
    for(const auto& asset:assets_){auto* item=new QListWidgetItem(QString::fromStdString(asset.entity.displayName)+QStringLiteral(" / ")+QString::fromUtf8(domain::EntityKindNameJa(asset.entity.kind).data()),targets_);item->setFlags(item->flags()|Qt::ItemIsUserCheckable);item->setCheckState(Qt::Checked);}
    loading_=false;RefreshPreview();preview_->Fit();
}
bool V2OutputTool::Capture(const std::vector<base::EntityId>& ids) {
    QElapsedTimer total;total.start();
    assets_.clear();if(ids.empty()){SetProblem(QStringLiteral("3Dビューまたは左ペインで出すものを選び、選択を取り込んでください。"));return false;}
    for(const auto& id:ids){const auto* entity=window_.session_->GetDocument().FindEntity(id);if(entity!=nullptr && entity->kind==domain::EntityKind::FabricationModel)return CaptureModels(ids);}
    const bool needsScene=std::any_of(ids.begin(),ids.end(),[&](const auto& id){
        const auto* e=window_.session_->GetDocument().FindEntity(id);
        return e&&(e->kind==domain::EntityKind::Wire||e->kind==domain::EntityKind::Point);});
    modeling::SnapScene scene;
    if(needsScene){auto snapshot=window_.session_->GetDocument().Snapshot();
        for(auto& entity:snapshot.entities)entity.visibility=domain::Visibility::Visible;
        // Explicit selection may include objects in hidden ancestor groups.
        // Reveal only this read-only scene snapshot; source states stay intact.
        for(auto& group:snapshot.groups)group.visible=true;
        scene=app::BuildSceneFromDocument(snapshot,*window_.ids_);}
    for(const auto& id:ids){const auto* entity=window_.session_->GetDocument().FindEntity(id);
        if(entity==nullptr){SetProblem(QStringLiteral("選んだ対象が文書にありません。"));return false;}
        if(entity->kind==domain::EntityKind::Image){SetProblem(QStringLiteral("画像はSTL/STEPの形状ではありません。画像を含む文書は『名前を付けて保存』でKCD保存してください。"));return false;}
        V2OutputAsset asset;asset.entity=*entity;
        if(entity->kind==domain::EntityKind::Part || entity->kind==domain::EntityKind::GuideSurface){
            const auto& shapes=entity->kind==domain::EntityKind::Part?window_.partShapes_:window_.guideShapes_;
            const auto found=shapes.find(id.ToString());if(found==shapes.end()){SetProblem(QString::fromStdString(entity->displayName)+QStringLiteral(": 実形状がありません。"));return false;}
            // Generated geometry is rolled back and rebuilt after capture. Own a copy.
            geometry::OutputPlacement copy;copy.keepPosition=false;
            QElapsedTimer timer;timer.start();
            const auto captured=kernel::PlaceOutputShape(found->second,copy);
            if(qEnvironmentVariableIsSet("KACHACAD_OUTPUT_PERF_OUTPUT")&&timer.elapsed()>100)
                std::cout<<"output capture asset"<<entity->displayName<<" ms="<<timer.elapsed()<<std::endl;
            if(!captured.HasValue()){SetProblem(QString::fromStdString(captured.FirstSummaryJa()));return false;}
            asset.OwnShape(captured.Value());
        }else if(entity->kind==domain::EntityKind::Wire){for(const auto& curve:scene.curves)if(curve.entityId==id)asset.curves.push_back(curve.segment);
            if(asset.curves.empty()){SetProblem(QString::fromStdString(entity->displayName)+QStringLiteral(": 曲線を評価できません。"));return false;}
        }else if(entity->kind==domain::EntityKind::Point){bool found=false;for(const auto& point:scene.points)if(point.entityId==id){asset.frame.origin=point.position;found=true;}if(!found){SetProblem(QStringLiteral("点を評価できません。"));return false;}
        }else if(entity->kind==domain::EntityKind::WorkPlane){const auto frame=window_.WorkPlaneFrameOf(id);if(!frame.has_value()){SetProblem(QStringLiteral("作業平面を評価できません。"));return false;}asset.frame={frame->origin,frame->normal,frame->uAxis};
        }else {SetProblem(QString::fromStdString(entity->displayName)+QStringLiteral(": 製作の生成で現在形状を取り出してから選んでください。"));return false;}
        assets_.push_back(std::move(asset));
    }
    if(qEnvironmentVariableIsSet("KACHACAD_OUTPUT_PERF_OUTPUT"))std::cout<<"output capture total"<<total.elapsed()<<std::endl;
    return true;
}
bool V2OutputTool::Prepare() {
    prepared_.clear();const auto placement=Placement();if(!placement.Valid()){SetProblem(QStringLiteral("配置の法線と面内方向は、長さ0や平行にできません。"));return false;}
    for(int i=0;i<targets_->count();++i){if(targets_->item(i)->checkState()!=Qt::Checked)continue;auto asset=assets_[static_cast<std::size_t>(i)];
        if(!asset.curves.empty()){const auto curves=kernel::PlaceOutputCurves(asset.curves,placement,1e-7);if(!curves.HasValue()){SetProblem(QString::fromStdString(curves.FirstSummaryJa()));return false;}asset.curves=curves.Value();}
        if(asset.entity.kind==domain::EntityKind::Part || asset.entity.kind==domain::EntityKind::GuideSurface){const auto shape=kernel::PlaceOutputShape(asset.shape,placement);if(!shape.HasValue()){SetProblem(QString::fromStdString(shape.FirstSummaryJa()));return false;}if(shape.Value().value!=asset.shape.value)asset.OwnShape(shape.Value());setProperty("outputNativePlacementBuilds",property("outputNativePlacementBuilds").toULongLong()+1);}
        asset.frame.origin=placement.Point(asset.frame.origin);asset.frame.normal=placement.Direction(asset.frame.normal);asset.frame.xDirection=placement.Direction(asset.frame.xDirection);prepared_.push_back(std::move(asset));
    }
    if(prepared_.empty()){SetProblem(QStringLiteral("出す対象にチェックしてください。"));return false;}return true;
}
void V2OutputTool::RefreshPreview() {
    if(loading_||status_==nullptr)return;
    const int format = format_->currentIndex();
    mergeTarget_->setVisible(format==4);
    if(window_.session_->GetDocument().Revision()!=revision_||window_.session_->GetDocument().Snapshot().id!=documentId_){SetProblem(QStringLiteral("文書が変更されています。対象を取り込み直してください。"));return;}
    if(!PreparePreview())return;
    QString notes;
    for(const auto& asset:prepared_) {
        if (format == PartStlArchiveFormat && asset.entity.kind != domain::EntityKind::Part) {
            status_->setText(QStringLiteral("部品ごとのSTLは閉じた立体部品を対象にします。選択を確認してください。"));
            save_->setEnabled(false);
            return;
        }
        if(asset.entity.kind==domain::EntityKind::GuideSurface)notes=QStringLiteral("厚みのない面を含みます。STLでも厚みはありません。");
        if(asset.entity.kind==domain::EntityKind::Part||asset.entity.kind==domain::EntityKind::GuideSurface)continue;
        QString error;
        if(format==0)error=QString::fromStdString(asset.entity.displayName)+QStringLiteral(": 線・点・作業平面はSTLにできません。対象を外すか形式を変更してください。");
        if(format==1&&asset.curves.empty())error=QString::fromStdString(asset.entity.displayName)+QStringLiteral(": STEPには形状のある対象を選んでください。");
        if(!error.isEmpty()){status_->setText(error);save_->setEnabled(false);return;}
    }
    if (format == PartStlArchiveFormat)
        notes = QStringLiteral("部品ごとに閉じたSTLを作り、1つのZIPに保存します。");
    else if (format == 0 && notes.isEmpty() && prepared_.size() > 1)
        notes = QStringLiteral("接する部品を個別に使う場合は「部品ごとのSTL（ZIP）」を選べます。");
    const bool merge=format==4;
    save_->setEnabled(!merge||mergeTarget_->Ready());
    save_->setText(merge?QStringLiteral("別名で組み合わせて保存…"):format==3?QStringLiteral("同一KCDへコピーを作成"):QStringLiteral("保存先を選んで出力…"));
    status_->setText(merge?(mergeTarget_->Ready()?QStringLiteral("%1へ%2個を追加して新規保存します。").arg(mergeTarget_->Description()).arg(prepared_.size()):QStringLiteral("組み合わせる既存KCD2を選んでください。")):QStringLiteral("%1個の出力形状。%2").arg(prepared_.size()).arg(notes));
}
QString V2OutputTool::ChooseDestination(const QString& extension, bool referenceOnly)
{
    QFileDialog dialog(this, referenceOnly ? QStringLiteral("参考専用のSTEPを保存（工作不可）")
                                           : QStringLiteral("出力先"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setNameFilter(referenceOnly ? QStringLiteral("参考専用・工作不可 (*.step)")
                                       : QStringLiteral("出力 (*.%1)").arg(extension));
    dialog.setDefaultSuffix(extension);
    if (referenceOnly) dialog.selectFile(QStringLiteral("参考専用_工作不可.step"));
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) return {};
    return dialog.selectedFiles().front();
}

void V2OutputTool::Run()
{
    const int format = format_->currentIndex();
    if (format == 1) {
        // Pick a filename once, after we know whether this STEP is reference-only.
        if (SaveOutput({}, true)) close();
        return;
    }
    if (format == 3) {
        if (SaveTo({})) close();
        return;
    }
    const auto extension = format == 0 ? QStringLiteral("stl")
        : format == PartStlArchiveFormat ? QStringLiteral("zip") : QStringLiteral("kcd2");
    const auto path = ChooseDestination(extension, false);
    if (!path.isEmpty() && SaveTo(path)) close();
}
