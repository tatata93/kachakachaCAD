#include "V2PatternDock.h"
#include "kachakacha/exporters/PatternMarks.h"
#include "kachakacha/app/SubDocument.h"
#include "kachakacha/io/DocumentFile.h"
#include <QCryptographicHash>
#include <QByteArray>

#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/view/PatternView.h"

#include <QColor>
#include <QCheckBox>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QDockWidget>
#include <QHBoxLayout>
#include <QLabel>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QPushButton>
#include <QRectF>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace {

using kachakacha::v2::exporters::PatternLine;
using kachakacha::v2::exporters::PatternPage;
using kachakacha::v2::geometry::Point2;
using kachakacha::v2::view::FitPatternPage;
using kachakacha::v2::view::PatternFit;

//! 線の種類ごとの色と様式。V1 の型紙の出し方に合わせる。
//! 切り取り線は黒の実線、折り線は青の破線、切れ目は赤、開口は緑。
struct LineStyle {
    QColor color;
    Qt::PenStyle style = Qt::SolidLine;
    double widthPx = 1.4;
};

[[nodiscard]] LineStyle StyleFor(PatternLine layer)
{
    switch (layer) {
    case PatternLine::Outline:    return {QColor(0x1a, 0x1a, 0x1a), Qt::SolidLine, 1.6};
    case PatternLine::Fold:       return {QColor(0x1f, 0x6f, 0xb2), Qt::DashLine, 1.2};
    case PatternLine::Cut:        return {QColor(0xc0, 0x39, 0x2b), Qt::SolidLine, 1.4};
    case PatternLine::Opening:    return {QColor(0x2e, 0x8b, 0x57), Qt::SolidLine, 1.2};
    case PatternLine::Annotation: return {QColor(0x31, 0x5b, 0x82), Qt::SolidLine, 1.0};
    }
    return {QColor(0x1a, 0x1a, 0x1a), Qt::SolidLine, 1.4};
}

//! 型紙の曲線を折れ線にする。直線は両端、曲線は 48 分割。
//! 型紙は XY 平面に置いてあるので、z は見ない。
[[nodiscard]] QPolygonF PolylineOf(const kachakacha::v2::geometry::CurveSegment& segment,
    const PatternFit& fit, double pageHeightMm)
{
    const int steps =
        segment.Kind() == kachakacha::v2::geometry::CurveKind::Line ? 1 : 48;
    QPolygonF polygon;
    for (int index = 0; index <= steps; ++index) {
        const auto point = segment.Evaluate(static_cast<double>(index)
            / static_cast<double>(steps));
        // Pattern Y points up from the bottom of the page, as it does in SVG/PDF export.
        const Point2 screen = fit.ToScreen(Point2{point.x, pageHeightMm - point.y});
        polygon << QPointF(screen.u, screen.v);
    }
    return polygon;
}

} // namespace

V2PatternView::V2PatternView(QWidget* parent)
    : QWidget(parent)
{
    setMinimumHeight(220);
}

void V2PatternView::SetPage(const PatternPage& page)
{
    page_ = page;
    hasPage_ = true;
    update();
}

void V2PatternView::Clear()
{
    page_ = PatternPage{};
    hasPage_ = false;
    update();
}

void V2PatternView::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(0x63, 0x6b, 0x70));
    if (!hasPage_) {
        painter.setPen(QPen(QColor(0xe8, 0xe8, 0xe8), 1.0));
        painter.drawText(rect(), Qt::AlignCenter,
            QStringLiteral("型紙はまだありません。\n「型紙を作る」を押してください。"));
        return;
    }
    const PatternFit fit = FitPatternPage(page_.widthMm, page_.heightMm,
        static_cast<double>(width()), static_cast<double>(height()), 14.0);
    // 紙そのものを白で出す。紙の縁が見えないと、収まっているのか分からない。
    const QRectF paper(fit.originPx.u, fit.originPx.v, fit.widthPx, fit.heightPx);
    painter.fillRect(paper, QColor(0xff, 0xff, 0xff));
    painter.setPen(QPen(QColor(0x2a, 0x2f, 0x33), 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(paper);
    for (const auto& curve : page_.curves) {
        const LineStyle style = StyleFor(curve.layer);
        painter.setPen(QPen(style.color, style.widthPx, style.style, Qt::RoundCap,
            Qt::RoundJoin));
        const QPolygonF polygon = PolylineOf(curve.segment, fit, page_.heightMm);
        if (polygon.size() >= 2) {
            painter.drawPolyline(polygon);
        }
    }
}

V2PatternDock::V2PatternDock(QWidget* parent)
    : QDockWidget(QStringLiteral("型紙の下見"), parent)
{
    setObjectName(QStringLiteral("patternDock"));
    auto* body = new QWidget(this);
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    view_ = new V2PatternView(body);
    layout->addWidget(view_, 1);

    auto* row = new QWidget(body);
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    previous_ = new QPushButton(QStringLiteral("前の紙"), row);
    next_ = new QPushButton(QStringLiteral("次の紙"), row);
    view_->setToolTip(QStringLiteral("SVG・DXFは表示中の紙を、PDFは全ページを書き出します。"));
    summary_ = new QLabel(row);
    QObject::connect(previous_, &QPushButton::clicked, this,
        [this] { ShowPage(current_ - 1); });
    QObject::connect(next_, &QPushButton::clicked, this, [this] { ShowPage(current_ + 1); });
    rowLayout->addWidget(previous_);
    rowLayout->addWidget(next_);
    rowLayout->addWidget(summary_, 1);
    layout->addWidget(row);

    printMarks_ = new QCheckBox(QStringLiteral("紙番号・部品番号と縦横の検尺線を印刷"), body);
    printMarks_->setObjectName(QStringLiteral("patternPrintMarks"));
    layout->addWidget(printMarks_);
    auto* settings = new QWidget(body);
    auto* fields = new QHBoxLayout(settings);
    fields->setContentsMargins(0, 0, 0, 0);
    firstSheet_ = new QSpinBox(settings);
    firstSheet_->setObjectName(QStringLiteral("patternFirstSheet"));
    firstSheet_->setRange(1, 9999);
    firstSheet_->setPrefix(QStringLiteral("B"));
    fields->addWidget(new QLabel(QStringLiteral("先頭の紙"), settings));
    fields->addWidget(firstSheet_);
    partNumbers_ = new QLineEdit(settings);
    partNumbers_->setObjectName(QStringLiteral("patternPartNumbers"));
    fields->addWidget(new QLabel(QStringLiteral("部品番号"), settings));
    fields->addWidget(partNumbers_, 1);
    layout->addWidget(settings);
    marksStatus_ = new QLabel(body);
    marksStatus_->setTextFormat(Qt::PlainText);
    marksStatus_->setWordWrap(true);
    marksStatus_->setObjectName(QStringLiteral("patternMarksStatus"));
    layout->addWidget(marksStatus_);
    settings->hide();
    marksStatus_->hide();
    connect(printMarks_, &QCheckBox::toggled, settings, &QWidget::setVisible);
    connect(printMarks_, &QCheckBox::toggled, marksStatus_, &QWidget::setVisible);
    connect(printMarks_, &QCheckBox::toggled, this, [this] { Refresh(); });
    connect(firstSheet_, &QSpinBox::valueChanged, this, [this] { Refresh(); });
    connect(partNumbers_, &QLineEdit::textChanged, this, [this] { Refresh(); });
    setWidget(body);
    Refresh();
}

void V2PatternDock::SetPages(Pages pages, std::vector<int> partNumbers)
{
    pages_ = std::move(pages);
    // Never reuse a previous model's numbering for an unrelated sheet.
    printMarks_->setChecked(false);
    printMarks_->setEnabled(!pages_.empty() && !partNumbers.empty());
    defaultNumbers_ = std::move(partNumbers);
    const QSignalBlocker blockNumbers(partNumbers_), blockPage(firstSheet_);
    firstSheet_->setValue(1);
    partNumbers_->clear();
    QStringList numbers;
    for (const int n : defaultNumbers_) numbers.append(QString::number(n));
    partNumbers_->setPlaceholderText(numbers.join(QStringLiteral(", ")));
    partNumbers_->setToolTip(QStringLiteral("空欄なら自動採番。組立図に合わせる場合は元の部材1から順に、番号をカンマ区切りで入力します。"));
    if (pages_.empty()) sourceKey_.clear();
    current_ = 0;
    Refresh();
}

bool V2PatternDock::MarksEnabled() const
{
    return printMarks_->isChecked();
}

kachakacha::v2::base::Result<V2PatternDock::Pages> V2PatternDock::ForPrint(Pages selected) const
{
    using namespace kachakacha::v2;
    using Out = base::Result<Pages>;
    if (!MarksEnabled()) return Out::Success(std::move(selected));
    auto numbers = defaultNumbers_;
    const auto input = partNumbers_->text().trimmed();
    if (!input.isEmpty()) {
        const auto fields = input.split(QRegularExpression(QStringLiteral("[,、，]")));
        if (static_cast<std::size_t>(fields.size()) != numbers.size())
            return Out::Failure(base::MakeError("EXP-P007",
                QStringLiteral("部品番号を元の部材順に%1件入力してください。").arg(numbers.size()).toStdString(),
                "カンマで区切ります。空欄にすると自動採番です。"));
        for (qsizetype i=0; i<fields.size(); ++i) {
            const auto field=fields[i].trimmed();
            numbers[i] = field.startsWith('+') ? 0 : field.toInt();
        }
    }
    for (auto& target : selected) {
        // Selection can discard entire pages. Locate the original sheet and
        // filter its annotations so the surviving labels stay in place.
        std::set<std::size_t> owners;
        for (const auto& curve : target.curves)
            if (curve.ownerPanelIndex) owners.insert(*curve.ownerPanelIndex);
        const auto page=std::find_if(pages_.begin(),pages_.end(),[&](const auto& candidate) {
            return target.sourceModelId==candidate.sourceModelId &&
                std::any_of(candidate.curves.begin(),candidate.curves.end(),[&](const auto& c) {
                    return c.ownerPanelIndex && owners.contains(*c.ownerPanelIndex);
                });
        });
        if (page==pages_.end())
            return Out::Failure(base::MakeError("EXP-P004","元の紙を確認できません。","型紙を作り直してください。"));
        const int sheet = firstSheet_->value() + static_cast<int>(page-pages_.begin());
        const auto marks=exporters::PatternPrintMarks(*page,sheet,numbers);
        if (!marks.HasValue()) return Out::Failure(marks.Diagnostics());
        for (const auto& c : marks.Value())
            if (!c.ownerPanelIndex || owners.contains(*c.ownerPanelIndex)) target.curves.push_back(c);
    }
    return Out::Success(std::move(selected));
}

void V2PatternDock::ShowPage(int index)
{
    if (pages_.empty() || index < 0 || index >= static_cast<int>(pages_.size())) {
        return;   // 端で止まる。輪にすると、何枚目にいるのか分からなくなる。
    }
    current_ = index;
    Refresh();
}

QString V2PatternDock::SummaryText() const
{
    return summary_ == nullptr ? QString() : summary_->text();
}

void V2PatternDock::Refresh()
{
    if (pages_.empty()) {
        view_->Clear();
        summary_->setText(QStringLiteral("型紙はまだありません。"));
        previous_->setEnabled(false);
        next_->setEnabled(false);
        return;
    }
    current_ = std::clamp(current_, 0, static_cast<int>(pages_.size()) - 1);
    const PatternPage& page = pages_[static_cast<std::size_t>(current_)];
    if (MarksEnabled()) {
        const auto printed=ForPrint({page});
        view_->SetPage(printed.HasValue() ? printed.Value().front() : page);
        std::map<std::size_t, QString> names, codes;
        for (const auto& c : page.curves) {
            if (c.ownerPanelIndex && c.layer == PatternLine::Outline && !c.label.empty())
                names.try_emplace(*c.ownerPanelIndex,QString::fromStdString(c.label));
        }
        if (printed.HasValue()) {
            for (const auto& c : printed.Value().front().curves)
                if (c.ownerPanelIndex && c.layer == PatternLine::Annotation)
                    codes[*c.ownerPanelIndex]=QString::fromStdString(c.label);
        }
        QStringList entries;
        for (const auto& [index,code] : codes) {
            auto name=names[index];
            if (name.isEmpty()) name=QStringLiteral("部材");
            entries.append(QString::number(index+1)+" "+name+" → "+code);
        }
        const auto list=entries.join(QStringLiteral("　"));
        marksStatus_->setToolTip(list);
        if (!printed.HasValue())
            marksStatus_->setText(QStringLiteral("注記の出力不可　") + QString::fromStdString(printed.FirstSummaryJa()));
        else
            marksStatus_->setText((list.size()<=94 ? list : QStringLiteral("%1部材（ここにマウスを置くと対応を表示）").arg(entries.size()))
                + QStringLiteral("\n青は注記です。印刷は100％で、縦横を確認してください。"));
    } else {
        view_->SetPage(page);
    }
    previous_->setEnabled(current_ > 0);
    next_->setEnabled(current_ + 1 < static_cast<int>(pages_.size()));
    // 何枚目か・紙の大きさ・線の数。数を出すのは「空の紙が出ていないか」を見るため。
    summary_->setText(QStringLiteral("%1 / %2 枚   %3 × %4 mm   線 %5 本")
            .arg(current_ + 1)
            .arg(static_cast<int>(pages_.size()))
            .arg(page.widthMm, 0, 'f', 0)
            .arg(page.heightMm, 0, 'f', 0)
            .arg(static_cast<int>(page.curves.size())));
}


std::string V2PatternDock::SourceKey(const kachakacha::v2::document::DocumentSnapshot& snapshot) const
{
    using namespace kachakacha::v2;
    auto subset = app::ExtractSubDocument(snapshot, {sourceModel_});
    if (!subset.HasValue()) return {};
    io::DocumentFile file;
    file.snapshot = std::move(subset.Value().snapshot);
    file.snapshot.revision = 0;
    file.snapshot.groups.clear();
    file.snapshot.referenceDimensions = snapshot.referenceDimensions;
    std::erase_if(file.snapshot.referenceDimensions, [](const auto& dimension) { return !dimension.driving; });
    file.snapshot.settings.activeGroupId.reset();
    for (auto& entity : file.snapshot.entities) {
        entity.revision = 0;
        entity.visibility = domain::Visibility::Visible;
        entity.groupId.reset();
        entity.displayName.clear();
    }
    for (auto& feature : file.snapshot.features) {
        feature.revision = 0;
        feature.displayName.clear();
        if (auto* fabrication = std::get_if<domain::CreateFabricationModelDefinition>(&feature.definition)) {
            // Assembly pose changes do not change the flat cutting pattern.
            fabrication->masterPercent = 100;
            fabrication->bandProgress.clear();
            fabrication->creaseProgress.clear();
        }
    }
    const auto bytes = io::WriteDocumentJson(file);
    return QCryptographicHash::hash(QByteArray::fromStdString(bytes), QCryptographicHash::Sha256).toStdString();
}

void V2PatternDock::RememberSource(const kachakacha::v2::document::DocumentSnapshot& snapshot,
    kachakacha::v2::base::EntityId model)
{
    sourceModel_ = model;
    sourceDocument_ = snapshot.id;
    checkedRevision_ = snapshot.revision;
    sourceKey_ = SourceKey(snapshot);
}

bool V2PatternDock::MatchesSource(const kachakacha::v2::document::DocumentSnapshot& snapshot)
{
    if (sourceKey_.empty() || snapshot.id != sourceDocument_) return false;
    if (snapshot.revision == checkedRevision_) return true;
    if (SourceKey(snapshot) != sourceKey_) return false;
    checkedRevision_ = snapshot.revision;
    return true;
}
