#include "V2SpurGear.h"
#include "V2PlanePreview.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/modeling/SpurGear.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QObject>
#include <QPushButton>
#include <QString>
#include <QVariant>

void OpenSpurGear(V2MainWindow& window, std::function<void(double)> refresh)
{
    using namespace kachakacha::v2;
    if (auto* old = window.findChild<QDialog*>("spurGear")) { old->raise(); return; }
    auto& viewport = window.Viewport();
    auto& doc = window.Session().GetDocument();
    const auto revision = doc.Revision();
    auto* dialog = new QDialog(&window, Qt::Tool);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("spurGear");
    dialog->setWindowTitle(QStringLiteral("外歯平歯車　20°・無転位"));
    auto* form = new QFormLayout(dialog);
    auto* module = new QComboBox(dialog);
    module->setObjectName("gearModule");
    for (double m : modeling::kSpurGearModules) module->addItem(QString::number(m), m);
    module->setCurrentText("0.5");
    form->addRow(QStringLiteral("モジュール mm"), module);
    auto number = [&](const char* name, QString title, double value, bool integer = false) {
        auto* box = new QDoubleSpinBox(dialog);
        box->setObjectName(name);
        box->setDecimals(integer ? 0 : 4);
        box->setRange(0., integer ? 999. : 10000.);
        box->setValue(value);
        form->addRow(title, box);
        return box;
    };
    auto* teeth = number("gearTeeth", QStringLiteral("歯数（18〜100）"), 20., true);
    auto* bore = number("gearBore", QStringLiteral("軸穴径 mm（0で穴なし）"), 2.);
    auto* width = number("gearWidth", QStringLiteral("歯幅 mm"), 2.);
    auto* solid = new QCheckBox(QStringLiteral("作成後に歯幅で押し出しを開く"), dialog);
    solid->setObjectName("gearSolid");
    form->addRow(solid);
    auto* summary = new QLabel(dialog);
    summary->setMinimumWidth(340);
    summary->setWordWrap(true);
    form->addRow(summary);
    form->addRow(new QLabel(QStringLiteral("作業面の原点を中心に配置　単位 mm\n"
        "JIS B 1701-1:2012 基準ラック・B 1701-2:2017 I 系列\n歯車対の干渉・強度・加工等級は評価対象外"), dialog));
    auto* create = new QPushButton(QStringLiteral("歯形を作成"), dialog);
    create->setObjectName("gearCreate");
    form->addRow(create);
    const auto build = [=, &doc, &viewport, &window](bool save) {
        const modeling::SpurGearInput in{module->currentData().toDouble(), int(teeth->value()), bore->value(), width->value()};
        width->setEnabled(solid->isChecked());
        auto p = modeling::MakeSpurGear(in, viewport.WorkPlane());
        if (doc.Revision() != revision) p.error = "図面が変更されました。開き直してください。";
        create->setEnabled(p.error.empty());
        if (!p.error.empty()) { summary->setText(QString::fromStdString(p.error)); viewport.HideToolPreview(); return; }
        summary->setText(QStringLiteral("基準円径 %1　基礎円径 %2\n歯先径 %3　歯底径 %4\n歯厚 %5　歯底から穴まで %6\n"
            "歯形の標本誤差　最大 %7　RMS %8").arg(p.pitch).arg(p.base).arg(p.outside).arg(p.root)
            .arg(p.toothThickness).arg((p.root-in.boreMm)/2).arg(p.maxErrorMm,0,'g',3).arg(p.rmsErrorMm,0,'g',3));
        if (!save) {
            std::vector<std::vector<geometry::Vector3>> lines;
            for (auto* curves : {&p.outline, &p.bore}) if (!curves->empty()) {
                auto& line = lines.emplace_back();
                line.push_back(curves->front().StartPoint());
                const int count = curves->size() == 1 ? 96 : 6;
                for (const auto& curve : *curves)
                    for (int i=1; i<=count; ++i) line.push_back(curve.Evaluate(double(i)/count));
            }
            viewport.ShowToolPreview(std::move(lines));
            return;
        }
        document::Document::Transaction tx(doc, "外歯平歯車");
        app::SelectionSet selected;
        for (auto* curves : {&p.outline, &p.bore}) if (!curves->empty()) {
            const auto id = window.AddPlainWire(std::move(*curves), curves == &p.outline ? "平歯車" : "軸穴", false);
            if (id.IsNil()) { summary->setText(QStringLiteral("歯形を保存できません。")); return; }
            selected.entityIds.push_back(id);
        }
        if (!tx.Commit()) return;
        const bool makeSolid = solid->isChecked();
        dialog->accept();
        refresh(0);
        viewport.SetSelection(selected);
        if (makeSolid) refresh(in.widthMm);
    };
    auto update = [build] { build(false); };
    V2PlanePreview::Watch(viewport, *dialog, update);
    QObject::connect(module, &QComboBox::currentIndexChanged, dialog, update);
    for (auto* spin : {teeth, bore, width}) QObject::connect(spin, &QDoubleSpinBox::valueChanged, dialog, update);
    QObject::connect(solid, &QCheckBox::toggled, dialog, update);
    QObject::connect(create, &QPushButton::clicked, dialog, [build] { build(true); });
    QObject::connect(dialog, &QDialog::finished, &viewport, [&viewport] { viewport.HideToolPreview(); });
    update();
    dialog->show();
}
